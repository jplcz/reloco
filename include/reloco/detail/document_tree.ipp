// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file document_tree.ipp
 * @brief Out-of-line bodies for `document_tree.hpp`. Included from it inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail {

/** @brief What the parsers of TOML and YAML have in common: the text, and the tree they make of it. */
class RELOCO_OWNER document_builder {
public:
  /** @brief Where the text was found wrong. */
  [[nodiscard]] text_location location() const noexcept {
    text_location w{1, 1};
    for (std::size_t i = 0; i < pos_ && i < text_.size(); ++i) {
      if (text_[i] == '\n') {
        ++w.line;
        w.column = 1;
      } else {
        ++w.column;
      }
    }
    return w;
  }

protected:
  using status = result<void>;

  document_builder(string_view text RELOCO_LIFETIMEBOUND, vector<document_node> &nodes RELOCO_LIFETIMEBOUND,
                   string &pool RELOCO_LIFETIMEBOUND, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : text_(text), nodes_(nodes), pool_(pool), index_(alloc) {}

  [[nodiscard]] unexpected<error> fail(error e = error::bad_message) const noexcept { return reloco::unexpected(e); }

  [[nodiscard]] unexpected<error> fail_at(std::size_t pos, error e = error::bad_message) noexcept {
    pos_ = pos;
    return reloco::unexpected(e);
  }

  [[nodiscard]] bool at_end() const noexcept { return pos_ >= text_.size(); }

  /** @brief The character @p ahead of here, 0 past the end (the text itself has none). */
  [[nodiscard]] char peek(std::size_t ahead = 0) const noexcept { return char_at(pos_ + ahead); }

  [[nodiscard]] char char_at(std::size_t i) const noexcept { return i < text_.size() ? text_[i] : '\0'; }

  [[nodiscard]] bool starts(string_view s) const noexcept { return text_.substr(pos_).starts_with(s); }

  [[nodiscard]] static bool digit(char c) noexcept { return c >= '0' && c <= '9'; }

  /** @brief UTF-8, and no control characters but tabs and line ends: true of comments and all strings alike. */
  [[nodiscard]] status check_characters() noexcept {
    for (std::size_t i = 0; i < text_.size();) {
      const auto c = static_cast<unsigned char>(text_[i]);
      if (c >= 0x80) {
        const auto d = decode_utf8(text_, i);
        if (!d.valid) {
          return fail_at(i);
        }
        i += d.length;
      } else if ((c < 0x20 && c != '\t' && c != '\n' && !(c == '\r' && char_at(i + 1) == '\n')) || c == 0x7F) {
        return fail_at(i);
      } else {
        ++i;
      }
    }
    return {};
  }

  [[nodiscard]] string_view view(const document_text &t) const noexcept RELOCO_LIFETIMEBOUND {
    return (t.pooled ? pool_.view() : text_).substr(t.at, t.size);
  }

  [[nodiscard]] static document_text in_source(std::size_t from, std::size_t to) noexcept {
    return {static_cast<std::uint32_t>(from), static_cast<std::uint32_t>(to - from), false};
  }

  /** @brief What was added to the pool since it had @p from characters; never more than the text is long. */
  [[nodiscard]] document_text in_pool(std::size_t from) const noexcept {
    return {static_cast<std::uint32_t>(from), static_cast<std::uint32_t>(pool_.size() - from), true};
  }

  [[nodiscard]] status keep(std::size_t from, std::size_t to) noexcept {
    return pool_.try_append(text_.substr(from, to - from));
  }

  /** @brief The value of a digit in any base up to 16, or 16. */
  [[nodiscard]] static int digit_of(char c) noexcept {
    if (digit(c)) {
      return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
      return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
      return c - 'A' + 10;
    }
    return 16;
  }

  [[nodiscard]] static std::uint32_t hash_of(std::uint32_t table, string_view key) noexcept {
    return xxh32(key.as_bytes(), table);
  }

  /** @brief The entry @p key of @p table, or 0. */
  [[nodiscard]] std::uint32_t find(std::uint32_t table, string_view key, std::uint32_t hash) const noexcept {
    if (index_.empty()) {
      return 0;
    }
    std::uint32_t i = index_[hash & (index_.size() - 1)];
    while (i != 0 && !(nodes_[i].hash == hash && nodes_[i].parent == table && view(nodes_[i].key) == key)) {
      i = nodes_[i].same_slot;
    }
    return i;
  }

  [[nodiscard]] status grow_index() noexcept {
    const std::size_t slots = index_.empty() ? 16 : index_.size() * 2;
    index_.clear();
    if (auto ok = index_.try_resize(slots); !ok) {
      return ok;
    }
    for (std::size_t i = 1; i < nodes_.size(); ++i) {
      if (nodes_[nodes_[i].parent].kind == data_kind::begin_object) {
        enter(static_cast<std::uint32_t>(i));
      }
    }
    return {};
  }

  void enter(std::uint32_t node) noexcept {
    std::uint32_t &slot = index_[nodes_[node].hash & (index_.size() - 1)];
    nodes_[node].same_slot = slot;
    slot = node;
  }

  /** @brief Adds @p n to the end of @p parent; if that is a table, under n.key, which it does not have. */
  [[nodiscard]] result<std::uint32_t> add(std::uint32_t parent, document_node n) noexcept {
    const bool container = n.kind == data_kind::begin_object || n.kind == data_kind::begin_array;
    n.parent = parent;
    n.depth = static_cast<std::uint8_t>(nodes_[parent].depth + (container ? 1 : 0));
    if (n.depth > data_max_depth) {
      return fail(error::capacity_exceeded);
    }
    const auto at = static_cast<std::uint32_t>(nodes_.size()); // each node takes a character of the text at least
    if (auto ok = nodes_.try_push_back(n); !ok) {
      return fail(ok.error());
    }
    if (const std::uint32_t last = std::exchange(nodes_[parent].last, at); last != 0) {
      nodes_[last].next = at;
    } else {
      nodes_[parent].first = at;
    }
    if (nodes_.size() > index_.size()) {
      if (auto ok = grow_index(); !ok) { // enters the new one too
        return fail(ok.error());
      }
    } else if (nodes_[parent].kind == data_kind::begin_object) {
      enter(at);
    }
    return at;
  }

  [[nodiscard]] result<std::uint32_t> add_container(std::uint32_t parent, const document_text &key, std::uint32_t hash,
                                                    data_kind kind, document_origin origin) noexcept {
    document_node n;
    n.kind = kind;
    n.origin = origin;
    n.key = key;
    n.hash = hash;
    return add(parent, n);
  }

  /** @brief The open bracket around @p node, or 0. */
  [[nodiscard]] std::uint32_t enclosing(std::uint32_t node) const noexcept {
    std::uint32_t i = nodes_[node].parent;
    while (i != 0 && !nodes_[i].open) {
      i = nodes_[i].parent;
    }
    return i;
  }

  string_view text_;
  std::size_t pos_{0};
  vector<document_node> &nodes_;
  string &pool_;
  vector<std::uint32_t> index_; // the first node of each slot; a power of two of them
};

} // namespace detail

RELOCO_API data_event document_reader::text_event(data_kind kind, const detail::document_text &t) const noexcept {
  data_event e;
  e.kind = kind;
  e.encoded = t.pooled && kind == data_kind::text; // it is not in the text, and dies with the document
  e.value = t.size;
  e.raw = (t.pooled ? pool_ : source_).substr(t.at, t.size).as_bytes();
  return e;
}

RELOCO_API data_event document_reader::value_event(const detail::document_node &n) const noexcept {
  if (n.kind == data_kind::text || n.kind == data_kind::number_text) {
    return text_event(n.kind, n.text);
  }
  data_event e;
  e.kind = n.kind;
  e.boolean = n.kind == data_kind::boolean && n.value != 0;
  e.value = n.value;
  return e;
}
RELOCO_API result<data_event> document_reader::next() noexcept {
  data_event e;
  if (state_ == state::done) {
    return e;
  }
  if (state_ == state::start) {
    state_ = state::inside;
    const detail::document_node &root = nodes_[0];
    if (root.kind != data_kind::begin_object && root.kind != data_kind::begin_array) {
      state_ = state::done;
      return value_event(root);
    }
    at_ = root.first;
    e.kind = root.kind;
    return e;
  }
  const bool table = nodes_[in_].kind == data_kind::begin_object;
  if (at_ == 0) {
    e.kind = table ? data_kind::end_object : data_kind::end_array;
    if (in_ == 0) {
      state_ = state::done;
    }
    at_ = nodes_[in_].next;
    in_ = nodes_[in_].parent;
    return e;
  }
  const detail::document_node &n = nodes_[at_];
  if (table && !key_given_) {
    key_given_ = true;
    return text_event(data_kind::text, n.key);
  }
  key_given_ = false;
  e = value_event(n);
  if (n.kind == data_kind::begin_object || n.kind == data_kind::begin_array) {
    in_ = at_;
    at_ = n.first;
  } else {
    at_ = n.next;
  }
  return e;
}

RELOCO_API result<void> document_reader::skip() noexcept {
  if (state_ == state::inside) {
    at_ = 0;
    key_given_ = false;
    if (auto e = next(); !e) {
      return reloco::unexpected(e.error());
    }
  }
  return {};
}

RELOCO_API result<std::size_t> document_reader::decode_string(const data_event &e, span<char> out) noexcept {
  if (e.raw.size() > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  out.first(e.raw.size()).as_writable_bytes().copy_from(e.raw);
  return e.raw.size();
}

RELOCO_API result<json> document_reader::read_json_value_with(const data_event &first, allocator_ref alloc,
                                                              detail::json_float_parser parse_float) noexcept {
  auto decode = [](const data_event &e, span<std::byte> out) noexcept -> result<std::size_t> {
    out.first(e.raw.size()).copy_from(e.raw); // the builder allocated what the event asked for
    return e.raw.size();
  };
  return detail::json_impl::build(*this, alloc, parse_float, json_cbor_tags::error, decode, &first);
}

// ---- writer -------------------------------------------------------------------------------------------------------
