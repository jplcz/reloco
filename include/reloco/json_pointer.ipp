// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file json_pointer.ipp
 * @brief Out-of-line bodies for `json_pointer.hpp`. Included from there inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail::json_patching {

/** @brief The first part of a pointer that is not empty, still escaped, and the rest. */
struct RELOCO_POINTER split_pointer {
  string_view token{};
  string_view rest{};
};
[[nodiscard]] inline split_pointer split(string_view pointer RELOCO_LIFETIMEBOUND) noexcept {
  const string_view tail = pointer.substr(1);
  const std::size_t end = std::min(tail.find('/'), tail.size());
  return {tail.substr(0, end), tail.substr(end)};
}
[[nodiscard]] inline bool is_pointer(string_view pointer) noexcept {
  if (!pointer.empty() && pointer[0] != '/') {
    return false;
  }
  for (std::size_t i = 0; i < pointer.size(); ++i) {
    if (pointer[i] == '~' && (i + 1 == pointer.size() || (pointer[i + 1] != '0' && pointer[i + 1] != '1'))) {
      return false;
    }
  }
  return true;
}
/** @brief Whether @p token stands for @p key. */
[[nodiscard]] inline bool names(string_view token, string_view key) noexcept {
  std::size_t at = 0;
  for (std::size_t i = 0; i < token.size(); ++i, ++at) {
    char c = token[i];
    if (c == '~') {
      ++i;
      c = token[i] == '0' ? '~' : '/';
    }
    if (at >= key.size() || key[at] != c) {
      return false;
    }
  }
  return at == key.size();
}
[[nodiscard]] inline result<string> key_of(string_view token, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
  string key(alloc);
  for (std::size_t i = 0; i < token.size(); ++i) {
    char c = token[i];
    if (c == '~') {
      ++i;
      c = token[i] == '0' ? '~' : '/';
    }
    RELOCO_RETURN_IF_ERROR(key.try_push_back(c));
  }
  return key;
}
/** @brief Digits, without zeros in front of others. */
[[nodiscard]] inline optional<std::size_t> index_of(string_view token) noexcept {
  std::size_t v = 0;
  if (token.empty() || (token[0] == '0' && token.size() > 1)) {
    return nullopt;
  }
  for (const char c : token) {
    if (c < '0' || c > '9' || v > (SIZE_MAX - 9) / 10) {
      return nullopt;
    }
    v = v * 10 + static_cast<std::size_t>(c - '0');
  }
  return v;
}

template <typename Json>
[[nodiscard]] result<Json &> step(Json &from RELOCO_LIFETIMEBOUND, string_view token) noexcept {
  if (from.is_array()) {
    const auto i = index_of(token);
    return i && *i < from.size() ? from.try_at(*i) : result<Json &>(reloco::unexpected(error::not_found));
  }
  if (!from.is_object()) {
    return reloco::unexpected(error::not_found);
  }
  if (token.find('~') == string_view::npos) {
    return from.try_at(token);
  }
  optional<Json &> found;
  for (auto &&entry : from.items()) {
    if (names(token, entry.key())) {
      found = entry.value();
    }
  }
  return found ? result<Json &>(*found) : reloco::unexpected(error::not_found);
}
template <typename Json>
[[nodiscard]] result<Json &> find(Json &document RELOCO_LIFETIMEBOUND, string_view pointer) noexcept {
  if (!is_pointer(pointer)) {
    return reloco::unexpected(error::invalid_argument);
  }
  result<Json &> at(document);
  while (at && !pointer.empty()) {
    const split_pointer s = split(pointer);
    pointer = s.rest;
    at = step(*at, s.token);
  }
  return at;
}

/** @brief Where in a container a pointer leads. */
struct RELOCO_POINTER place {
  json &container;
  string_view token;
};
[[nodiscard]] inline result<place> container_of(json &document RELOCO_LIFETIMEBOUND,
                                                string_view pointer RELOCO_LIFETIMEBOUND) noexcept {
  const std::size_t last = pointer.rfind('/');
  auto at = find(document, pointer.substr(0, last));
  if (!at) {
    return reloco::unexpected(at.error());
  }
  return place{*at, pointer.substr(last).substr(1)};
}
[[nodiscard]] RELOCO_NOINLINE inline result<void> add(json &document, string_view pointer,
                                                      json value RELOCO_LIFETIME_CAPTURE_BY(document)) noexcept {
  if (pointer.empty()) {
    document = std::move(value);
    return {};
  }
  auto to = container_of(document, pointer);
  if (!to) {
    return reloco::unexpected(to.error());
  }
  json &container = to->container;
  if (container.is_object()) {
    const auto key = key_of(to->token, container.get_allocator());
    if (!key) {
      return reloco::unexpected(key.error());
    }
    RELOCO_RETURN_IF_ERROR(container.try_set(key->view(), std::move(value)));
    return {};
  }
  if (!container.is_array()) {
    return reloco::unexpected(error::not_found);
  }
  const auto i = to->token == "-" ? optional<std::size_t>(container.size()) : index_of(to->token);
  if (!i) {
    return reloco::unexpected(error::not_found);
  }
  RELOCO_RETURN_IF_ERROR(container.try_insert(*i, std::move(value)));
  return {};
}
/** @brief Removes every entry @p key: without the last one, the one before would be found. */
inline void erase_all(json &object, string_view key) noexcept {
  while (object.erase(key)) {
  }
}
/** @brief Takes out what is at @p pointer. */
[[nodiscard]] RELOCO_NOINLINE inline result<json> take(json &document, string_view pointer) noexcept {
  const allocator_ref alloc = document.get_allocator();
  json value(alloc);
  {
    auto at = find(document, pointer);
    if (!at) {
      return reloco::unexpected(at.error());
    }
    value = std::exchange(*at, json(alloc));
  }
  if (pointer.empty()) {
    document = json(alloc);
    return value;
  }
  auto from = container_of(document, pointer);
  if (!from) {
    return reloco::unexpected(from.error());
  }
  if (from->container.is_array()) {
    from->container.erase(index_of(from->token).value_or(0));
  } else {
    const auto key = key_of(from->token, alloc);
    if (!key) {
      return reloco::unexpected(key.error());
    }
    erase_all(from->container, key->view());
  }
  return value;
}
/** @brief A member of an operation that has to be a pointer. */
[[nodiscard]] inline result<string_view> pointer_in(const json &operation RELOCO_LIFETIMEBOUND,
                                                    string_view member) noexcept {
  const auto at = operation.try_at(member);
  if (!at || !at->is_string()) {
    return reloco::unexpected(error::bad_message);
  }
  const auto text = at->template get<string_view>();
  return text && is_pointer(*text) ? text : result<string_view>(reloco::unexpected(error::bad_message));
}
[[nodiscard]] RELOCO_NOINLINE inline result<void> add_copy(json &document, string_view pointer,
                                                           const json &value) noexcept {
  RELOCO_ASSIGN_OR_RETURN(json copy, value.try_clone(document.get_allocator()));
  return add(document, pointer, std::move(copy));
}
[[nodiscard]] RELOCO_NOINLINE inline result<void> copy(json &document, string_view from, string_view to) noexcept {
  json value(document.get_allocator());
  {
    const auto source = find<const json>(document, from);
    if (!source) {
      return reloco::unexpected(source.error());
    }
    RELOCO_ASSIGN_OR_RETURN(value, source->try_clone(document.get_allocator()));
  }
  return add(document, to, std::move(value));
}
[[nodiscard]] RELOCO_NOINLINE inline result<void> move(json &document, string_view from, string_view to) noexcept {
  if (from == to) {
    const auto there = find<const json>(document, from);
    return there ? result<void>() : reloco::unexpected(there.error());
  }
  if (to.starts_with(from) && to[from.size()] == '/') {
    return reloco::unexpected(error::bad_message); // into itself
  }
  RELOCO_ASSIGN_OR_RETURN(json value, take(document, from));
  return add(document, to, std::move(value));
}
[[nodiscard]] RELOCO_NOINLINE inline result<void> test(const json &document, string_view pointer,
                                                       const json &value) noexcept {
  const auto there = find<const json>(document, pointer);
  if (!there) {
    return reloco::unexpected(there.error());
  }
  return json_equivalent(*there, value) ? result<void>() : reloco::unexpected(error::invalid_state);
}
[[nodiscard]] RELOCO_NOINLINE inline result<void> replace(json &document, string_view pointer,
                                                          const json &value) noexcept {
  const allocator_ref alloc = document.get_allocator();
  auto there = find(document, pointer);
  if (!there) {
    return reloco::unexpected(there.error());
  }
  RELOCO_ASSIGN_OR_RETURN(*there, value.try_clone(alloc));
  return {};
}
/** @brief Sets the member @p key of @p object to a copy of @p value. */
[[nodiscard]] RELOCO_NOINLINE inline result<void> set_copy(json &object, string_view key, const json &value) noexcept {
  RELOCO_ASSIGN_OR_RETURN(json copy, value.try_clone(object.get_allocator()));
  RELOCO_RETURN_IF_ERROR(object.try_set(key, std::move(copy)));
  return {};
}
/** @brief The member @p key of @p object, made an object if it is not one. */
[[nodiscard]] RELOCO_NOINLINE inline result<json &> object_in(json &object RELOCO_LIFETIMEBOUND,
                                                              string_view key) noexcept {
  const allocator_ref alloc = object.get_allocator();
  const bool good = [&]() noexcept {
    const auto there = std::as_const(object).try_at(key);
    return there && there->is_object();
  }();
  return good ? object.try_at(key) : object.try_set(key, json::object(alloc));
}
[[nodiscard]] inline result<void> apply(json &document, const json &operation) noexcept {
  if (!operation.is_object()) {
    return reloco::unexpected(error::bad_message);
  }
  const string_view op = operation.value("op", string_view());
  const auto path = pointer_in(operation, "path");
  if (!path) {
    return reloco::unexpected(path.error());
  }
  if (op == "remove") {
    const auto gone = take(document, *path);
    return gone ? result<void>() : reloco::unexpected(gone.error());
  }
  if (op == "move" || op == "copy") {
    const auto from = pointer_in(operation, "from");
    if (!from) {
      return reloco::unexpected(from.error());
    }
    return op == "copy" ? copy(document, *from, *path) : move(document, *from, *path);
  }
  const auto value = operation.try_at("value");
  if (!value) {
    return reloco::unexpected(error::bad_message);
  }
  if (op == "test") {
    return test(document, *path, *value);
  }
  if (op == "add") {
    return add_copy(document, *path, *value);
  }
  return op == "replace" ? replace(document, *path, *value) : reloco::unexpected(error::bad_message);
}

/** @brief Makes the @p changes, an object, in the object @p document. */
[[nodiscard]] RELOCO_NOINLINE inline result<void> merge(json &document, const json &changes) noexcept {
  using impl = detail::json_impl;
  optional<json &> in(document);
  optional<const json &> at = impl::first_in(changes); // what is to be set in there
  while (at) {
    const string_view key = impl::key_of(*at);
    if (at->is_null()) {
      erase_all(*in, key);
    } else if (at->is_object()) {
      auto there = object_in(*in, key);
      if (!there) {
        return reloco::unexpected(there.error());
      }
      if (const auto inner = impl::first_in(*at)) {
        in = *there;
        at = inner;
        continue;
      }
    } else {
      RELOCO_RETURN_IF_ERROR(set_copy(*in, key, *at));
    }
    for (;;) {
      if (const auto after = impl::next_after(*at)) {
        at = after;
        break;
      }
      RELOCO_UNSAFE("at is an entry of changes, or of an object in it, and in is the object that belongs to it") {
        at = *impl::container_of(*at);
        if (&*at == &changes) {
          at = nullopt;
          break;
        }
        in = *impl::container_of(*in);
      }
    }
  }
  return {};
}

} // namespace detail::json_patching

RELOCO_API result<const json &> json_at(const json &document, string_view pointer) noexcept {
  return detail::json_patching::find(document, pointer);
}
RELOCO_API result<json &> json_at(json &document, string_view pointer) noexcept {
  return detail::json_patching::find(document, pointer);
}

RELOCO_API bool json_equivalent(const json &a, const json &b) noexcept {
  using impl = detail::json_impl;
  // The entry of `in` that belongs to the entry `next` of the other one; for arrays it is known already.
  const auto partner = [](const json &in, const json &next, optional<const json &> in_array) noexcept {
    if (in.is_array()) {
      return in_array;
    }
    const auto same = in.try_at(impl::key_of(next));
    return same ? optional<const json &>(*same) : optional<const json &>();
  };
  // The first of `at` and what follows that counts: of entries with the same key, that is only the last one.
  const auto that_counts = [](const json &in, optional<const json &> at) noexcept {
    while (at && in.is_object()) {
      const auto found = in.try_at(impl::key_of(*at));
      if (found && &*found == &*at) {
        break;
      }
      at = impl::next_after(*at);
    }
    return at;
  };
  // Objects are compared entry by entry; here, only whether `y` has a key that `x` does not have.
  const auto alike = [](const json &x, const json &y) noexcept {
    const auto number = detail::json_number::of(x);
    if (const auto other = detail::json_number::of(y); number && other) {
      return number->compare(*other) == 0;
    }
    if (!x.is_object() || !y.is_object()) {
      return impl::shallow_equal(x, y);
    }
    for (auto entry = impl::first_in(y); entry; entry = impl::next_after(*entry)) {
      if (!x.try_at(impl::key_of(*entry))) {
        return false;
      }
    }
    return true;
  };
  optional<const json &> left(a);
  optional<const json &> right(b);
  for (;;) {
    if (!alike(*left, *right)) {
      return false;
    }
    if (const auto next = that_counts(*left, impl::first_in(*left))) {
      right = partner(*right, *next, impl::first_in(*right));
      left = next;
    } else {
      for (;;) {
        if (&*left == &a) {
          return true;
        }
        RELOCO_UNSAFE("neither is the whole that was given, so both are entries of a container") {
          const json &up = *impl::container_of(*right);
          const json &left_up = *impl::container_of(*left);
          if (const auto after = that_counts(left_up, impl::next_after(*left))) {
            right = partner(up, *after, impl::next_after(*right));
            left = after;
            break;
          }
          left = left_up;
          right = up;
        }
      }
    }
    if (!right) {
      return false;
    }
  }
}

RELOCO_API result<void> json_patch(json &document, const json &patch) noexcept {
  if (!patch.is_array()) {
    return reloco::unexpected(error::bad_message);
  }
  RELOCO_ASSIGN_OR_RETURN(json changed, document.try_clone());
  for (const json &operation : patch) {
    RELOCO_RETURN_IF_ERROR(detail::json_patching::apply(changed, operation));
  }
  document = std::move(changed);
  return {};
}

RELOCO_API result<void> json_merge_patch(json &document, const json &changes) noexcept {
  const allocator_ref alloc = document.get_allocator();
  if (!changes.is_object()) {
    RELOCO_ASSIGN_OR_RETURN(document, changes.try_clone(alloc));
    return {};
  }
  RELOCO_ASSIGN_OR_RETURN(json changed, document.is_object() ? document.try_clone() : json::object(alloc));
  RELOCO_RETURN_IF_ERROR(detail::json_patching::merge(changed, changes));
  document = std::move(changed);
  return {};
}
