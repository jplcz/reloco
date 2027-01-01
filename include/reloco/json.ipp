// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file json.ipp
 * @brief Out-of-line bodies for `json.hpp`. Included from `json.hpp` inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 *
 * Every walk over a tree (destroy, clone, compare, write, build) is a loop that climbs with parent links: a node's
 * `parent` block, the block's `owner` value, and the owner's `home_` node.
 */

#if RELOCO_HAS_ATTRIBUTE(noinline)
#define RELOCO_JSON_NOINLINE __attribute__((noinline))
#else
#define RELOCO_JSON_NOINLINE
#endif

namespace detail {

struct json_impl {

  [[nodiscard]] static result<json_node *> new_node(allocator_ref a, json_block *parent RELOCO_LIFETIMEBOUND,
                                                    string_view key, json &&v) noexcept {
    RELOCO_UNSAFE(
        "Allocates a node and constructs it, with its key right after it, inside the block it was sized for.") {
      auto mem = a.allocate(sizeof(json_node) + key.size(), alignof(json_node));
      if (!mem) {
        return reloco::unexpected(mem.error());
      }
      auto *n = ::new (mem->ptr) json_node(parent, key, std::move(v));
      auto *k = reinterpret_cast<char *>(n + 1);
      if (!key.empty()) {
        std::memcpy(k, key.data(), key.size());
      }
      return n;
    }
  }

  /** @brief Frees @p n, whose value must have no entries (so this does not recurse). */
  static void free_node(json_node *n) noexcept {
    RELOCO_UNSAFE("Ends and frees a node with no entries, once, after it is unlinked.") {
      const allocator_ref a = n->parent->owner->alloc_;
      const std::size_t bytes = sizeof(json_node) + n->key_size;
      n->~json_node();
      a.deallocate(n, bytes);
    }
  }

  [[nodiscard]] static bool has_entries(const json &j) noexcept {
    RELOCO_UNSAFE(
        "block_ is null or the block this value owns (an array or object owns its block_ (null when empty-born), and "
        "every node linked from it, each holding a live value; a value's home_ is the node that holds it)") {
      return j.block_ != nullptr && j.block_->first != nullptr;
    }
  }

  /** @brief Frees the block @p root and everything under it, deepest first. */
  static void destroy_block(json_block *root) noexcept {
    RELOCO_UNSAFE(
        "Frees a block and everything under it, deepest first; each node is freed once, after it is unlinked.") {
      json_block *b = root;
      json_node *n = root->first;
      for (;;) {
        if (n == nullptr) {
          if (b == root) {
            break;
          }
          json *owner = b->owner;
          json_node *up = owner->home_;
          owner->alloc_.deallocate(b, sizeof(json_block));
          owner->block_ = nullptr;
          b = up->parent;
          n = up->next;
          free_node(up);
          continue;
        }
        if (has_entries(n->value)) {
          b = n->value.block_;
          n = b->first;
          continue;
        }
        json_node *next = n->next;
        free_node(n);
        n = next;
      }
      root->owner->alloc_.deallocate(root, sizeof(json_block));
    }
  }

  /** @brief The array or object value that holds the entry @p j. */
  [[nodiscard]] static json *container_of(const json &j) noexcept {
    RELOCO_UNSAFE("callers pass an entry (a value held by a node), whose home_ is that node and whose block's owner is "
                  "the containing value, kept current when it moves") {
      return j.home_->parent->owner;
    }
  }

  /** @brief The first entry of the array or object @p j, if any. */
  [[nodiscard]] static optional<const json &> first_in(const json &j RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("block_ is null or the block this value owns, whose first is null or a live node") {
      return has_entries(j) ? optional<const json &>(j.block_->first->value) : nullopt;
    }
  }
  /** @brief The entry after @p j, an entry itself, if any. */
  [[nodiscard]] static optional<const json &> next_after(const json &j RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("callers pass an entry, whose home_ is the node that holds it") {
      return j.home_->next != nullptr ? optional<const json &>(j.home_->next->value) : nullopt;
    }
  }
  /** @brief The key of @p j, an entry of an object. */
  [[nodiscard]] static string_view key_of(const json &j RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("callers pass an entry, whose home_ is the node that holds it") { return j.home_->key(); }
  }

  RELOCO_UNSAFE("callers pass a node linked into c") static void unlink(json &c, json_node *n) noexcept { RELOCO_UNSAFE("callers pass a node linked into c") {
    (n->prev != nullptr ? n->prev->next : c.block_->first) = n->next;
    (n->next != nullptr ? n->next->prev : c.block_->last) = n->prev;
    --c.block_->size;
    free_node(n);
  }
}

  /**
   * @brief Prepares @p v to be stored in @p parent: a value owning no memory takes the parent's allocator, and one
   * owning memory from another allocator is copied into the parent's, so a document uses one allocator.
   */
  [[nodiscard]] static result<void> adopt(const json &parent, json &v) noexcept {
    if (!v.owns_memory()) {
      v.alloc_ = parent.alloc_;
      return {};
    }
    if (v.alloc_ == parent.alloc_) {
      return {};
    }
    auto copy = v.try_clone(parent.alloc_);
    if (!copy) {
      return reloco::unexpected(copy.error());
    }
    v = std::move(*copy);
    return {};
  }

  /** @brief A copy of @p s without its entries. */
  [[nodiscard]] static result<json> shallow_copy(const json &s, allocator_ref a RELOCO_LIFETIMEBOUND) noexcept {
    switch (s.type_) {
    case json_type::text:
      return json::try_string(s.text(), a);
    case json_type::binary:
      RELOCO_UNSAFE("a binary value refers to size_ bytes") {
        return json::try_binary(span<const std::byte>(s.data_, s.size_), a);
      }
    case json_type::array:
      return json::array(a);
    case json_type::object:
      return json::object(a);
    default: {
      json j(a);
      j.type_ = s.type_;
      j.word_ = s.word_;
      return j;
    }
    }
  }

  [[nodiscard]] static bool float_equal(std::uint64_t x, std::uint64_t y) noexcept {
    const std::uint64_t magnitude = ~(std::uint64_t{1} << 63U);
    const std::uint64_t inf = 0x7FF0000000000000ULL;
    if ((x & magnitude) > inf || (y & magnitude) > inf) {
      return false; // NaN
    }
    if ((x & magnitude) == 0 && (y & magnitude) == 0) {
      return true; // -0 == +0
    }
    return x == y;
  }

  /** @brief Equality ignoring entries (containers compare type and size). */
  [[nodiscard]] static bool shallow_equal(const json &a, const json &b) noexcept {
    if (a.is_number_integer() && b.is_number_integer()) {
      if (a.type_ == b.type_) {
        return a.word_ == b.word_;
      }
      const json &i = a.type_ == json_type::number_integer ? a : b;
      const json &u = a.type_ == json_type::number_integer ? b : a;
      return static_cast<std::int64_t>(i.word_) >= 0 && i.word_ == u.word_;
    }
    if (a.type_ != b.type_) {
      return false;
    }
    switch (a.type_) {
    case json_type::null:
      return true;
    case json_type::boolean:
      return a.word_ == b.word_;
    case json_type::number_float:
      return float_equal(a.word_, b.word_);
    case json_type::text:
    case json_type::binary:
      if (a.size_ != b.size_) {
        return false;
      }
      for (std::size_t i = 0; i < a.size_; ++i) {
        RELOCO_UNSAFE("i stays below the size both values were checked to share") {
          if (a.data_[i] != b.data_[i]) {
            return false;
          }
        }
      }
      return true;
    default:
      return a.size() == b.size();
    }
  }

  template <typename W> static void begin(W &w, const json &v) noexcept {
    switch (v.type_) {
    case json_type::null:
      w.null();
      break;
    case json_type::boolean:
      w.boolean(v.word_ != 0);
      break;
    case json_type::number_integer:
      w.integer(static_cast<std::int64_t>(v.word_));
      break;
    case json_type::number_unsigned:
      w.unsigned_integer(v.word_);
      break;
    case json_type::number_float:
      w.float_bits(v.word_);
      break;
    case json_type::text:
      w.string(v.text());
      break;
    case json_type::binary:
      RELOCO_UNSAFE("a binary value refers to size_ bytes") { w.bytes(span<const std::byte>(v.data_, v.size_)); }
      break;
    case json_type::array:
      w.begin_array(v.size());
      break;
    case json_type::object:
      w.begin_object(v.size());
      break;
    }
  }

  template <typename W> static void end(W &w, const json &v) noexcept {
    if (v.type_ == json_type::array) {
      w.end_array();
    } else if (v.type_ == json_type::object) {
      w.end_object();
    }
  }

  template <typename W> static result<void> write(const json &root, W &w) noexcept {
    begin(w, root);
    if (!has_entries(root)) {
      end(w, root);
      return w.status();
    }
    const json_block *b = root.block_;
    RELOCO_UNSAFE("an array or object owns its block_ (null when empty-born), and every node linked from it, each "
                  "holding a live value; a value's home_ is the node that holds it; root has entries (checked above), "
                  "and the walk only follows links of nodes it reached") {
      const json_node *n = b->first;
      while (w.status()) {
        if (n == nullptr) {
          end(w, *b->owner);
          if (b == root.block_) {
            break;
          }

          const json_node *up = b->owner->home_;
          b = up->parent;
          n = up->next;

          continue;
        }

        if (b->owner->type_ == json_type::object) {
          w.key(n->key());
        }
        begin(w, n->value);
        if (has_entries(n->value)) {

          b = n->value.block_;
          n = b->first;

          continue;
        }
        end(w, n->value);
        n = n->next;
      }
      return w.status();
    }
  }

  /** @brief Frees a temporary buffer on scope exit. */
  struct RELOCO_OWNER scratch_buffer {
    allocator_ref alloc;
    char *data = nullptr;
    std::size_t size = 0;
    explicit scratch_buffer(allocator_ref a RELOCO_LIFETIMEBOUND) noexcept : alloc(a) {}
    scratch_buffer(const scratch_buffer &) = delete;
    scratch_buffer &operator=(const scratch_buffer &) = delete;
    ~scratch_buffer() { reset(); }

    void reset() noexcept {
      RELOCO_UNSAFE("Frees the scratch buffer this guard owns, once.") {
        if (data != nullptr) {
          alloc.deallocate(data, size);
          data = nullptr;
        }
      }
    }

    [[nodiscard]] result<span<char>> try_allocate(std::size_t n) noexcept RELOCO_LIFETIMEBOUND {
      RELOCO_UNSAFE("Allocates the scratch buffer this guard will own and free.") {
        reset();
        auto mem = alloc.allocate(n, 1);
        if (!mem) {
          return reloco::unexpected(mem.error());
        }
        data = static_cast<char *>(mem->ptr);
        size = n;
        return span<char>(data, n);
      }
    }
  };

  /**
   * @brief Converts a JSON number that is not a 64-bit integer, with a NUL-terminated copy for `strtod`: on the
   * stack when short, else allocated. Kept out of line so `build`'s frame stays small.
   */
  RELOCO_JSON_NOINLINE static result<std::uint64_t> parse_number(string_view t, allocator_ref a,
                                                                 json_float_parser parse_float) noexcept {
    if (parse_float == nullptr) {
      return reloco::unexpected(error::unsupported_operation);
    }
    array<char, 64> little{};
    scratch_buffer big(a);
    span<char> scratch = little.as_span();
    if (t.size() >= little.size()) {
      auto buf = big.try_allocate(t.size() + 1);
      if (!buf) {
        return reloco::unexpected(buf.error());
      }
      scratch = *buf;
    }
    return parse_float(t, scratch);
  }

  /**
   * @brief Builds one value from @p r's events, starting with @p first when given (an event already read), and
   * returns as soon as that value is complete. @p decode copies a string event's bytes into a span of `e.value`
   * bytes.
   */
  template <typename Reader, typename Decode>
  static result<json> build(Reader &r, allocator_ref a RELOCO_LIFETIMEBOUND, json_float_parser parse_float,
                            json_cbor_tags tags, Decode &decode, const data_event *first) noexcept {
    RELOCO_UNSAFE(
        "Allocates the text and byte buffers of the values it builds, each owned by its value from then on.") {
      json root(a);
      bool have_root = false;
      json *cur = nullptr;
      bool expect_key = false;
      string_view key;
      scratch_buffer key_storage(a);
      for (;;) {
        result<data_event> e = first != nullptr ? result<data_event>(*first) : r.next();
        first = nullptr;
        if (!e) {
          return reloco::unexpected(e.error());
        }
        switch (e->kind) {
        case data_kind::end:
          return reloco::unexpected(error::bad_message); // no value
        case data_kind::tag:
          if (tags == json_cbor_tags::error) {
            return reloco::unexpected(error::unsupported_operation);
          }
          continue;
        case data_kind::simple:
          return reloco::unexpected(error::unsupported_operation);
        case data_kind::end_array:
        case data_kind::end_object:
          if (cur == nullptr) {
            return reloco::unexpected(error::bad_message); // an end with nothing open
          }
          if (cur == &root) {
            return root;
          }
          cur = container_of(*cur);
          expect_key = cur != nullptr && cur->is_object();
          continue;
        default:
          break;
        }
        if (expect_key) {
          if (e->kind != data_kind::text) {
            return reloco::unexpected(error::unsupported_operation); // CBOR map keys must be text
          }
          if (e->encoded && e->value != 0) {
            auto buf = key_storage.try_allocate(static_cast<std::size_t>(e->value));
            if (!buf) {
              return reloco::unexpected(buf.error());
            }
            if (auto d = decode(*e, buf->as_writable_bytes()); !d) {
              return reloco::unexpected(d.error());
            }
            key = string_view(buf->data(), buf->size());
          } else {
            key = e->encoded ? string_view() : e->text();
          }
          expect_key = false;
          continue;
        }
        json v(a);
        switch (e->kind) {
        case data_kind::null:
        case data_kind::undefined:
          break;
        case data_kind::boolean:
          v.type_ = json_type::boolean;
          v.word_ = e->boolean ? 1 : 0;
          break;
        case data_kind::integer:
          v.type_ = json_type::number_integer;
          v.word_ = e->value;
          break;
        case data_kind::unsigned_integer:
          v.type_ = json_type::number_unsigned;
          v.word_ = e->value;
          break;
        case data_kind::float_bits:
          v.type_ = json_type::number_float;
          v.word_ = e->value;
          break;
        case data_kind::number_text: {
          auto bits = parse_number(e->text(), a, parse_float);
          if (!bits) {
            return reloco::unexpected(bits.error());
          }
          v.type_ = json_type::number_float;
          v.word_ = *bits;
          break;
        }
        case data_kind::text:
        case data_kind::bytes: {
          v.type_ = e->kind == data_kind::text ? json_type::text : json_type::binary;
          const auto len = static_cast<std::size_t>(e->value);
          if (len != 0) {
            auto mem = a.allocate(len, 1);
            if (!mem) {
              return reloco::unexpected(mem.error());
            }
            v.data_ = static_cast<std::byte *>(mem->ptr);
            v.size_ = len;
            if (auto d = decode(*e, span<std::byte>(v.data_, len)); !d) {
              return reloco::unexpected(d.error());
            }
          }
          break;
        }
        case data_kind::begin_array:
          v.type_ = json_type::array;
          break;
        case data_kind::begin_object:
          v.type_ = json_type::object;
          break;
        default:
          return reloco::unexpected(error::bad_message);
        }
        json *target = nullptr;
        if (!have_root) {
          root = std::move(v);
          have_root = true;
          target = &root;
        } else {
          auto n = cur->append(cur->is_object() ? key : string_view(), std::move(v)); // array entries have no key
          if (!n) {
            return reloco::unexpected(n.error());
          }
          target = &(*n)->value;
          expect_key = cur->is_object();
        }
        if (target->is_structured()) {
          cur = target;
          expect_key = target->is_object();
        } else if (target == &root) {
          return root;
        }
      }
    }
  }
};

} // namespace detail

RELOCO_API result<json> json::try_string(string_view s, allocator_ref alloc) noexcept {
  if (!s.is_valid_utf8()) {
    return reloco::unexpected(error::invalid_argument);
  }
  auto j = try_binary(s.as_bytes(), alloc);
  if (j) {
    j->type_ = json_type::text;
  }
  return j;
}

RELOCO_API result<json> json::try_binary(span<const std::byte> b, allocator_ref alloc) noexcept {
  RELOCO_UNSAFE("Allocates the byte buffer the new value owns and fills it before returning the value.") {
    json j(alloc);
    j.type_ = json_type::binary;
    if (!b.empty()) {
      auto mem = alloc.allocate(b.size(), 1);
      if (!mem) {
        return reloco::unexpected(mem.error());
      }
      j.data_ = static_cast<std::byte *>(mem->ptr);
      j.size_ = b.size();
      if (!b.empty()) {
        std::memcpy(j.data_, b.data(), b.size());
      }
    }
    return j;
  }
}

RELOCO_API void json::release() noexcept {
  RELOCO_UNSAFE("Frees what this value owns, once; the value is left empty.") {
    switch (type_) {
    case json_type::text:
    case json_type::binary:
      if (data_ != nullptr) {
        alloc_.deallocate(data_, size_);
      }
      break;
    case json_type::array:
    case json_type::object:
      if (block_ != nullptr) {
        detail::json_impl::destroy_block(block_);
      }
      break;
    default:
      break;
    }
    type_ = json_type::null;
    word_ = 0;
    data_ = nullptr;
    size_ = 0;
    block_ = nullptr;
  }
}

RELOCO_API result<json> json::try_clone(allocator_ref alloc) const noexcept {
  using impl = detail::json_impl;
  auto out = impl::shallow_copy(*this, alloc);
  if (!out || !impl::has_entries(*this)) {
    return out;
  }
  const detail::json_block *b = block_;
  RELOCO_UNSAFE("an array or object owns its block_ (null when empty-born), and every node linked from it, each "
                "holding a live value; a value's home_ is the node that holds it; this value has entries (checked "
                "above), and the copy mirrors each node it reaches") {
    const detail::json_node *n = b->first;
    json *dst = &*out;
    for (;;) {
      if (n == nullptr) {
        if (b == block_) {
          break;
        }

        const detail::json_node *up = b->owner->home_;
        b = up->parent;
        n = up->next;
        dst = impl::container_of(*dst);

        continue;
      }

      auto copy = impl::shallow_copy(n->value, alloc);
      if (!copy) {
        return reloco::unexpected(copy.error());
      }
      auto added = dst->append_own(n->key(), std::move(*copy));
      if (!added) {
        return reloco::unexpected(added.error());
      }
      if (impl::has_entries(n->value)) {

        b = n->value.block_;
        n = b->first;
        dst = &(*added)->value;

        continue;
      }
      n = n->next;
    }
    return out;
  }
}

RELOCO_API string_view json::type_name() const noexcept {
  switch (type_) {
  case json_type::null:
    return "null";
  case json_type::boolean:
    return "boolean";
  case json_type::number_integer:
  case json_type::number_unsigned:
  case json_type::number_float:
    return "number";
  case json_type::text:
    return "string";
  case json_type::binary:
    return "binary";
  case json_type::array:
    return "array";
  case json_type::object:
    return "object";
  }
  return "null";
}

RELOCO_API std::size_t json::size() const noexcept {
  switch (type_) {
  case json_type::null:
    return 0;
    RELOCO_UNSAFE("an array or object owns its block_ (null when empty-born), and every node linked from it, each "
                  "holding a live value; a value's home_ is the node that holds it; for an array or object block_ is "
                  "null or the block it owns") {
    case json_type::array:
    case json_type::object:
      return block_ != nullptr ? block_->size : 0;
    }
  default:
    return 1;
  }
}

RELOCO_API detail::json_node *json::find(string_view key) const noexcept {
  if (type_ != json_type::object || block_ == nullptr) {
    return nullptr;
  }
  RELOCO_UNSAFE(
      "an array or object owns its block_ (null when empty-born), and every node linked from it, each holding a live "
      "value; a value's home_ is the node that holds it; this is an object with a block (checked above)") {
    for (detail::json_node *n = block_->last; n != nullptr; n = n->prev) {

      if (n->key() == key) {
        return n;
      }
    }
  }
  return nullptr;
}

RELOCO_API detail::json_node *json::node_at(std::size_t index) const noexcept {
  RELOCO_UNSAFE("an array or object owns its block_ (null when empty-born), and every node linked from it, each "
                "holding a live value; a value's home_ is the node that holds it; block_ is read only after the type "
                "and null checks short-circuit") {
    if (type_ != json_type::array || block_ == nullptr || index >= block_->size) {
      return nullptr;
    }
  }
  detail::json_node *n = nullptr;
  RELOCO_UNSAFE("an array or object owns its block_ (null when empty-born), and every node linked from it, each "
                "holding a live value; a value's home_ is the node that holds it; index < block_->size (checked "
                "above), so the walk from either end stays on linked nodes") {
    if (index < block_->size / 2) {
      n = block_->first;
      for (std::size_t i = 0; i < index; ++i) {
        n = n->next;
      }
    } else {

      n = block_->last;
      for (std::size_t i = block_->size - 1; i > index; --i) {
        n = n->prev;
      }
    }
  }
  return n;
}

RELOCO_API result<detail::json_node *> json::append(string_view key, json &&v) noexcept {
  if (auto r = detail::json_impl::adopt(*this, v); !r) {
    return reloco::unexpected(r.error());
  }
  return append_own(key, std::move(v));
}

RELOCO_API result<detail::json_node *> json::append_own(string_view key, json &&v) noexcept {
  RELOCO_UNSAFE("Allocates this value's entry block on first use; the block is owned by the value from then on.") {
    if (block_ == nullptr) {
      auto mem = alloc_.allocate(sizeof(detail::json_block), alignof(detail::json_block));
      if (!mem) {
        return reloco::unexpected(mem.error());
      }
      block_ = ::new (mem->ptr) detail::json_block{};
      block_->owner = this;
    }
    auto n = detail::json_impl::new_node(alloc_, block_, key, std::move(v));
    if (!n) {
      return n;
    }
    (*n)->prev = block_->last;
    (block_->last != nullptr ? block_->last->next : block_->first) = *n;
    block_->last = *n;
    ++block_->size;
    return n;
  }
}

RELOCO_API bool json::contains(string_view key) const noexcept { return find(key) != nullptr; }

RELOCO_API result<json &> json::try_at(string_view key) & noexcept {
  if (type_ != json_type::object) {
    return reloco::unexpected(error::invalid_argument);
  }
  detail::json_node *n = find(key);
  if (n == nullptr) {
    return reloco::unexpected(error::not_found);
  }
  RELOCO_UNSAFE("n is not null (checked above) and is a node of this value (an array or object owns its block_ (null "
                "when empty-born), and every node linked from it, each holding a live value; a value's home_ is the "
                "node that holds it)") {
    return n->value;
  }
}

RELOCO_API result<const json &> json::try_at(string_view key) const & noexcept {
  if (type_ != json_type::object) {
    return reloco::unexpected(error::invalid_argument);
  }
  detail::json_node *n = find(key);
  if (n == nullptr) {
    return reloco::unexpected(error::not_found);
  }
  RELOCO_UNSAFE("n is not null (checked above) and is a node of this value (an array or object owns its block_ (null "
                "when empty-born), and every node linked from it, each holding a live value; a value's home_ is the "
                "node that holds it)") {
    return n->value;
  }
}

RELOCO_API result<json &> json::try_at(std::size_t index) & noexcept {
  if (type_ != json_type::array) {
    return reloco::unexpected(error::invalid_argument);
  }
  detail::json_node *n = node_at(index);
  if (n == nullptr) {
    return reloco::unexpected(error::out_of_bounds);
  }
  RELOCO_UNSAFE("n is not null (checked above) and is a node of this value (an array or object owns its block_ (null "
                "when empty-born), and every node linked from it, each holding a live value; a value's home_ is the "
                "node that holds it)") {
    return n->value;
  }
}

RELOCO_API result<const json &> json::try_at(std::size_t index) const & noexcept {
  if (type_ != json_type::array) {
    return reloco::unexpected(error::invalid_argument);
  }
  detail::json_node *n = node_at(index);
  if (n == nullptr) {
    return reloco::unexpected(error::out_of_bounds);
  }
  RELOCO_UNSAFE("n is not null (checked above) and is a node of this value (an array or object owns its block_ (null "
                "when empty-born), and every node linked from it, each holding a live value; a value's home_ is the "
                "node that holds it)") {
    return n->value;
  }
}

RELOCO_API result<json &> json::try_set(string_view key, json v) & noexcept {
  if (type_ == json_type::null) {
    type_ = json_type::object;
  }
  if (type_ != json_type::object) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (detail::json_node *n = find(key)) {
    if (auto r = detail::json_impl::adopt(*this, v); !r) {
      return reloco::unexpected(r.error());
    }
    RELOCO_UNSAFE("n is a node of this object found by key (an array or object owns its block_ (null when empty-born), "
                  "and every node linked from it, each holding a live value; a value's home_ is the node that holds "
                  "it); adopt() succeeded, so v may replace its value") {
      n->value = std::move(v);
      return n->value;
    }
  }
  auto n = append(key, std::move(v));
  if (!n) {
    return reloco::unexpected(n.error());
  }
  RELOCO_UNSAFE(
      "n holds the node just appended to this value (an array or object owns its block_ (null when empty-born), and "
      "every node linked from it, each holding a live value; a value's home_ is the node that holds it)") {
    return (*n)->value;
  }
}

RELOCO_API result<json &> json::try_set(string_view key, string_view s) & noexcept {
  if (type_ != json_type::null && type_ != json_type::object) {
    return reloco::unexpected(error::invalid_argument);
  }
  auto v = try_string(s, alloc_);
  if (!v) {
    return reloco::unexpected(v.error());
  }
  return try_set(key, std::move(*v));
}

RELOCO_API result<json &> json::try_append(string_view key, json v) & noexcept {
  if (type_ == json_type::null) {
    type_ = json_type::object;
  }
  if (type_ != json_type::object) {
    return reloco::unexpected(error::invalid_argument);
  }
  auto n = append(key, std::move(v));
  if (!n) {
    return reloco::unexpected(n.error());
  }
  RELOCO_UNSAFE(
      "n holds the node just appended to this value (an array or object owns its block_ (null when empty-born), and "
      "every node linked from it, each holding a live value; a value's home_ is the node that holds it)") {
    return (*n)->value;
  }
}

RELOCO_API result<json &> json::try_push_back(json v) & noexcept {
  if (type_ == json_type::null) {
    type_ = json_type::array;
  }
  if (type_ != json_type::array) {
    return reloco::unexpected(error::invalid_argument);
  }
  auto n = append(string_view(), std::move(v));
  if (!n) {
    return reloco::unexpected(n.error());
  }
  RELOCO_UNSAFE(
      "n holds the node just appended to this value (an array or object owns its block_ (null when empty-born), and "
      "every node linked from it, each holding a live value; a value's home_ is the node that holds it)") {
    return (*n)->value;
  }
}

RELOCO_API result<json &> json::try_push_back(string_view s) & noexcept {
  if (type_ != json_type::null && type_ != json_type::array) {
    return reloco::unexpected(error::invalid_argument);
  }
  auto v = try_string(s, alloc_);
  if (!v) {
    return reloco::unexpected(v.error());
  }
  return try_push_back(std::move(*v));
}

RELOCO_API result<json &> json::try_insert(std::size_t index, json v) & noexcept {
  if (type_ != json_type::array) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (index > size()) {
    return reloco::unexpected(error::out_of_bounds);
  }
  auto added = append(string_view(), std::move(v));
  if (!added) {
    return reloco::unexpected(added.error());
  }
  RELOCO_UNSAFE("the node just appended is the last of this value, and before is it or one that was there already") {
    detail::json_node *n = *added;
    detail::json_node *before = node_at(index);
    detail::json_node *last = n->prev;
    if (last != nullptr && before != nullptr && before != n) {
      block_->last = last;
      last->next = nullptr;
      n->prev = before->prev;
      n->next = before;
      (n->prev != nullptr ? n->prev->next : block_->first) = n;
      before->prev = n;
    }
    return n->value;
  }
}
RELOCO_API bool json::erase(string_view key) noexcept {
  detail::json_node *n = find(key);
  if (n == nullptr) {
    return false;
  }
  RELOCO_UNSAFE("n is not null (checked above) and is a node of this value, which unlink requires") {
    detail::json_impl::unlink(*this, n);
  }
  return true;
}

RELOCO_API bool json::erase(std::size_t index) noexcept {
  detail::json_node *n = node_at(index);
  if (n == nullptr) {
    return false;
  }
  RELOCO_UNSAFE("n is not null (checked above) and is a node of this value, which unlink requires") {
    detail::json_impl::unlink(*this, n);
  }
  return true;
}

RELOCO_API void json::clear() noexcept {
  const json_type t = type_;
  release();
  type_ = t;
}

RELOCO_API result<void> json::write(json_writer &w) const noexcept { return detail::json_impl::write(*this, w); }

RELOCO_API result<void> json::write(cbor_writer &w) const noexcept { return detail::json_impl::write(*this, w); }

RELOCO_API result<void> json::write(msgpack_writer &w) const noexcept { return detail::json_impl::write(*this, w); }

RELOCO_API result<json> json::parse_with(string_view text, allocator_ref alloc,
                                         detail::json_float_parser parse_float) noexcept {
  json_reader r(text);
  auto decode = [](const data_event &e, span<std::byte> out) noexcept {
    RELOCO_UNSAFE(
        "out is a byte span the builder allocated for the string; viewing its bytes as chars changes no object") {
      return json_reader::decode_string(e, span<char>(reinterpret_cast<char *>(out.data()), out.size()));
    }
  };
  auto j = detail::json_impl::build(r, alloc, parse_float, json_cbor_tags::error, decode, nullptr);
  if (j) {
    if (auto tail = r.next(); !tail) { // only whitespace may follow
      return reloco::unexpected(tail.error());
    }
  }
  return j;
}

RELOCO_API result<json> json::read_from_with(json_reader &r, const data_event &first, allocator_ref alloc,
                                             detail::json_float_parser parse_float) noexcept {
  auto decode = [](const data_event &e, span<std::byte> out) noexcept {
    RELOCO_UNSAFE(
        "out is a byte span the builder allocated for the string; viewing its bytes as chars changes no object") {
      return json_reader::decode_string(e, span<char>(reinterpret_cast<char *>(out.data()), out.size()));
    }
  };
  return detail::json_impl::build(r, alloc, parse_float, json_cbor_tags::error, decode, &first);
}

RELOCO_API result<json> json::read_from(cbor_reader &r, const data_event &first, allocator_ref alloc,
                                        json_cbor_tags tags) noexcept {
  auto decode = [](const data_event &e, span<std::byte> out) noexcept { return cbor_reader::decode_string(e, out); };
  return detail::json_impl::build(r, alloc, nullptr, tags, decode, &first);
}

RELOCO_API result<json> json::read_from(msgpack_reader &r, const data_event &first, allocator_ref alloc,
                                        json_cbor_tags tags) noexcept {
  auto decode = [](const data_event &e, span<std::byte> out) noexcept { return msgpack_reader::decode_string(e, out); };
  return detail::json_impl::build(r, alloc, nullptr, tags, decode, &first);
}

RELOCO_API result<json> json::from_cbor(span<const std::byte> bytes, allocator_ref alloc,
                                        json_cbor_tags tags) noexcept {
  cbor_reader r(bytes);
  auto decode = [](const data_event &e, span<std::byte> out) noexcept { return cbor_reader::decode_string(e, out); };
  auto j = detail::json_impl::build(r, alloc, nullptr, tags, decode, nullptr);
  if (j && r.consumed() != bytes.size()) {
    return reloco::unexpected(error::bad_message);
  }
  return j;
}

RELOCO_API bool operator==(const json &a, const json &b) noexcept {
  using impl = detail::json_impl;
  if (!impl::shallow_equal(a, b)) {
    return false;
  }
  if (!impl::has_entries(a)) {
    return true; // same size, so b has none either
  }
  const detail::json_block *ba = a.block_;
  const detail::json_block *bb = b.block_;
  RELOCO_UNSAFE("an array or object owns its block_ (null when empty-born), and every node linked from it, each "
                "holding a live value; a value's home_ is the node that holds it; both values have entries and equal "
                "sizes (checked above), and the walk follows each tree's own links") {
    const detail::json_node *na = ba->first;
    const detail::json_node *nb = bb->first;
    for (;;) {
      if (na == nullptr) { // nb too: the sizes matched
        if (ba == a.block_) {
          return true;
        }

        const detail::json_node *ua = ba->owner->home_;
        const detail::json_node *ub = bb->owner->home_;
        ba = ua->parent;
        bb = ub->parent;
        na = ua->next;
        nb = ub->next;

        continue;
      }

      if (na->key() != nb->key() || !impl::shallow_equal(na->value, nb->value)) {
        return false;
      }
      if (impl::has_entries(na->value)) {

        ba = na->value.block_;
        bb = nb->value.block_;
        na = ba->first;
        nb = bb->first;

        continue;
      }
      na = na->next;
      nb = nb->next;
    }
  }
}

#undef RELOCO_JSON_NOINLINE
