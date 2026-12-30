// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file path.hpp
 * @brief `path_view` and `path_buf`, after Rust's `Path` and `PathBuf`: takes paths apart and puts them together,
 * without looking at the file system.
 *
 * @code
 * const reloco::path_view p("/var/log/app/today.log");
 * p.file_name();                                // "today.log"
 * p.extension();                                // "log"
 * p.parent();                                   // "/var/log/app"
 * auto other = p.with_extension("old");         // result<path_buf>: "/var/log/app/today.old"
 * auto conf = reloco::path_view("etc").join("app.conf");
 * auto file = reloco::posix::open_directory(conf->as_string());
 * @endcode
 *
 * The separator is `/`, on every system; on Windows, whose calls take `/` as well, drive letters and `\` have no
 * meaning here. Paths are any bytes, as on POSIX, not necessarily UTF-8.
 *
 * As in Rust, repeated separators, a `/` at the end, and `.` anywhere but at the beginning do not count: `a//b/./` has
 * the same components as `a/b`, and equals it. `..` stays, because `a/link/..` is not `a` if `link` is a symbolic link.
 * `try_normalize` removes it all the same, by the text alone.
 */

#include "default_allocator.hpp"
#include "detail/text_arg.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "string.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <utility>

namespace reloco {

class path_buf;

/** @brief What a component of a path is. */
enum class path_component_kind : unsigned char {
  root,    ///< The `/` an absolute path begins with.
  current, ///< A `.` the path begins with.
  parent,  ///< `..`
  normal,  ///< A name.
};

/** @brief One component of a path, borrowed from it. */
struct RELOCO_POINTER path_component {
  path_component_kind kind;
  string_view text; ///< The component itself: `/`, `.`, `..` or the name.

  [[nodiscard]] friend constexpr bool operator==(const path_component &a, const path_component &b) noexcept {
    return a.kind == b.kind && a.text == b.text;
  }
  [[nodiscard]] friend constexpr bool operator!=(const path_component &a, const path_component &b) noexcept {
    return !(a == b);
  }
};

namespace detail {

/** @brief @p text without separators and `.` components at its end, except for a root or a `.` it begins with. */
[[nodiscard]] constexpr string_view trim_path_end(string_view text RELOCO_LIFETIMEBOUND) noexcept {
  for (;;) {
    std::size_t end = text.size();
    while (end != 0 && text[end - 1] == '/') {
      --end;
    }
    if (end == 0) {
      return text.substr(0, text.empty() ? 0 : 1);
    }
    if (end < 2 || text[end - 1] != '.' || text[end - 2] != '/') {
      return text.substr(0, end);
    }
    text = text.substr(0, end - 1);
  }
}

/** @brief @p text, which follows a component, from the next component on. */
[[nodiscard]] constexpr string_view trim_path_start(string_view text RELOCO_LIFETIMEBOUND) noexcept {
  std::size_t at = 0;
  // Not an endless loop with the return inside, which MSVC takes to reach the end of the function.
  while (at < text.size() && (text[at] == '/' || (text[at] == '.' && (at + 1 == text.size() || text[at + 1] == '/')))) {
    ++at;
  }
  return text.substr(at);
}

} // namespace detail

/** @brief The components of a path, from either end. A range, and an iterator that `next` and `next_back` advance. */
class RELOCO_POINTER path_components {
public:
  explicit constexpr path_components(string_view text RELOCO_LIFETIMEBOUND) noexcept : rest_(text) {}

  /** @brief The next component from the front, or nothing when all are taken. */
  constexpr optional<path_component> next() noexcept {
    // What is left after the first component never begins with "." or "/", so a "." seen here began the path.
    if (rest_.empty()) {
      return nullopt;
    }
    if (rest_[0] == '/') {
      const string_view root = rest_.substr(0, 1);
      rest_ = detail::trim_path_start(rest_);
      return path_component{path_component_kind::root, root};
    }
    const std::size_t slash = rest_.find('/');
    const string_view name = rest_.substr(0, slash);
    rest_ = slash == string_view::npos ? string_view() : detail::trim_path_start(rest_.substr(slash));
    return path_component{kind_of(name), name};
  }

  /** @brief The next component from the back, or nothing when all are taken. */
  constexpr optional<path_component> next_back() noexcept {
    const string_view all = detail::trim_path_end(rest_);
    if (all.empty()) {
      rest_ = string_view();
      return nullopt;
    }
    if (all.size() == 1 && all[0] == '/') {
      rest_ = string_view();
      return path_component{path_component_kind::root, all};
    }
    std::size_t begin = all.size();
    while (begin != 0 && all[begin - 1] != '/') {
      --begin;
    }
    const string_view name = all.substr(begin);
    rest_ = detail::trim_path_end(all.substr(0, begin));
    return path_component{kind_of(name), name};
  }

  /** @brief The path the components not yet taken make. */
  [[nodiscard]] constexpr string_view rest() const noexcept { return detail::trim_path_end(rest_); }

  class iterator;
  [[nodiscard]] constexpr iterator begin() const noexcept;
  [[nodiscard]] constexpr std::nullptr_t end() const noexcept { return nullptr; }

private:
  [[nodiscard]] static constexpr path_component_kind kind_of(string_view name) noexcept {
    if (!name.empty() && name[0] == '.') {
      if (name.size() == 1) {
        return path_component_kind::current;
      }
      if (name.size() == 2 && name[1] == '.') {
        return path_component_kind::parent;
      }
    }
    return path_component_kind::normal;
  }

  string_view rest_;
};

class RELOCO_POINTER path_components::iterator {
public:
  explicit constexpr iterator(path_components from RELOCO_LIFETIMEBOUND) noexcept : from_(from), at_(from_.next()) {}
  [[nodiscard]] constexpr path_component operator*() const noexcept { return *at_; }
  constexpr iterator &operator++() noexcept {
    at_ = from_.next();
    return *this;
  }
  [[nodiscard]] constexpr bool operator!=(std::nullptr_t) const noexcept { return at_.has_value(); }
  [[nodiscard]] constexpr bool operator==(std::nullptr_t) const noexcept { return !at_.has_value(); }

private:
  path_components from_;
  optional<path_component> at_;
};

constexpr path_components::iterator path_components::begin() const noexcept { return iterator(*this); }

/** @brief A path someone else owns (Rust's `&Path`). */
class RELOCO_POINTER path_view {
public:
  constexpr path_view() noexcept = default;
  constexpr path_view(string_view text RELOCO_LIFETIMEBOUND) noexcept : text_(text) {}
  constexpr path_view(const char *text RELOCO_LIFETIMEBOUND) noexcept : text_(detail::text_arg(text)) {}
  path_view(const string &text RELOCO_LIFETIMEBOUND) noexcept : text_(text.view()) {}
  path_view(const path_buf &path RELOCO_LIFETIMEBOUND) noexcept;

  /** @brief The path as it was given. */
  [[nodiscard]] constexpr string_view text() const noexcept { return text_; }
  [[nodiscard]] constexpr bool empty() const noexcept { return text_.empty(); }
  [[nodiscard]] constexpr path_components components() const noexcept { return path_components(text_); }

  [[nodiscard]] constexpr bool is_absolute() const noexcept { return !text_.empty() && text_[0] == '/'; }
  [[nodiscard]] constexpr bool is_relative() const noexcept { return !is_absolute(); }

  /** @brief The path without its last component: empty for a single name, nothing for `/` and the empty path. */
  [[nodiscard]] constexpr optional<path_view> parent() const noexcept {
    path_components all = components();
    const optional<path_component> last = all.next_back();
    if (!last.has_value() || last->kind == path_component_kind::root) {
      return nullopt;
    }
    return path_view(all.rest());
  }

  /** @brief The last component, if it is a name: nothing for `/`, and for a path that ends with `..`. */
  [[nodiscard]] constexpr optional<string_view> file_name() const noexcept {
    path_components all = components();
    const optional<path_component> last = all.next_back();
    if (!last.has_value() || last->kind != path_component_kind::normal) {
      return nullopt;
    }
    return last->text;
  }
  /** @brief The file name up to its last `.`; all of it if there is none, or only at the beginning. */
  [[nodiscard]] constexpr optional<string_view> file_stem() const noexcept {
    const optional<string_view> name = file_name();
    if (!name.has_value()) {
      return nullopt;
    }
    return name->substr(0, dot_in(*name));
  }
  /** @brief The file name after its last `.`; nothing if there is none, or only at the beginning (`.profile`). */
  [[nodiscard]] constexpr optional<string_view> extension() const noexcept {
    const optional<string_view> name = file_name();
    const std::size_t dot = name.has_value() ? dot_in(*name) : string_view::npos;
    if (dot == string_view::npos) {
      return nullopt;
    }
    return name->substr(dot).substr(1);
  }

  /** @brief Whether the first components are those of @p base: `/etc/passwd` starts with `/etc`, not with `/et`. */
  [[nodiscard]] constexpr bool starts_with(path_view base) const noexcept { return strip_prefix(base).has_value(); }
  /** @brief Whether the last components are those of @p tail. An absolute one must be the whole path. */
  [[nodiscard]] constexpr bool ends_with(path_view tail) const noexcept {
    path_components mine = components();
    path_components wanted = tail.components();
    for (;;) {
      const optional<path_component> w = wanted.next_back();
      if (!w.has_value()) {
        return true;
      }
      const optional<path_component> m = mine.next_back();
      if (!m.has_value() || *m != *w) {
        return false;
      }
    }
  }
  /** @brief The path as seen from @p base; nothing if it does not start with it. */
  [[nodiscard]] constexpr optional<path_view> strip_prefix(path_view base) const noexcept {
    path_components mine = components();
    path_components wanted = base.components();
    for (;;) {
      const optional<path_component> w = wanted.next();
      if (!w.has_value()) {
        return path_view(mine.rest());
      }
      const optional<path_component> m = mine.next();
      if (!m.has_value() || *m != *w) {
        return nullopt;
      }
    }
  }

  /** @brief An owned copy. */
  [[nodiscard]] result<path_buf>
  try_to_path_buf(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) const noexcept;
  /** @brief This path followed by @p other, or @p other alone if that is absolute. */
  [[nodiscard]] result<path_buf> join(path_view other,
                                      allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) const noexcept;
  /** @brief The path with another last component (see `path_buf::set_file_name`). */
  [[nodiscard]] result<path_buf>
  with_file_name(string_view name, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) const noexcept;
  /** @brief The path with another extension (see `path_buf::set_extension`). */
  [[nodiscard]] result<path_buf>
  with_extension(string_view extension, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) const noexcept;
  /**
   * @brief The path without `.`, `..` and extra separators, by the text alone: wrong where the name before a `..` is a
   * symbolic link. `error::invalid_argument` if a `..` leads above the beginning, so the result never leaves the
   * directory it starts from, unless a symbolic link does; see `posix::confined_directory` for that.
   */
  [[nodiscard]] result<path_buf>
  try_normalize(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) const noexcept;

  /** @brief Whether both have the same components. */
  [[nodiscard]] friend constexpr bool operator==(path_view a, path_view b) noexcept {
    path_components left = a.components();
    path_components right = b.components();
    for (;;) {
      const optional<path_component> l = left.next();
      const optional<path_component> r = right.next();
      if (!l.has_value() || !r.has_value()) {
        return l.has_value() == r.has_value();
      }
      if (*l != *r) {
        return false;
      }
    }
  }
  [[nodiscard]] friend constexpr bool operator!=(path_view a, path_view b) noexcept { return !(a == b); }

private:
  /** @brief Where the extension's `.` is; `npos` if there is no extension. */
  [[nodiscard]] static constexpr std::size_t dot_in(string_view name) noexcept {
    for (std::size_t i = name.size(); i > 1; --i) {
      if (name[i - 1] == '.') {
        return i - 1;
      }
    }
    return string_view::npos;
  }

  string_view text_{};
};

/** @brief A path that owns its text (Rust's `PathBuf`). Move-only; `path_view::try_to_path_buf` copies. */
class RELOCO_OWNER path_buf {
public:
  path_buf() noexcept = default;
  explicit path_buf(string text) noexcept : text_(std::move(text)) {}

  [[nodiscard]] static result<path_buf>
  try_create(string_view text, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    result<string> copy = string::try_allocate(alloc, text);
    if (!copy) {
      return reloco::unexpected(copy.error());
    }
    return path_buf(std::move(*copy));
  }

  [[nodiscard]] path_view view() const & noexcept RELOCO_LIFETIMEBOUND { return path_view(text_.view()); }
  path_view view() const && = delete;
  /** @brief For the calls that take a path, such as those in `posix/filesystem.hpp`. */
  [[nodiscard]] const string &as_string() const & noexcept RELOCO_LIFETIMEBOUND { return text_; }
  const string &as_string() const && = delete;
  [[nodiscard]] string into_string() && noexcept { return std::move(text_); }

  /** @brief Appends @p other, or replaces the path by it if it is absolute. An empty @p other adds a `/` at the end. */
  [[nodiscard]] result<void> try_push(path_view other) & noexcept {
    if (other.is_absolute()) {
      return text_.try_assign(other.text());
    }
    const bool separate = !text_.empty() && text_.view().back() != '/';
    return text_.try_append_all(string_view(separate ? "/" : ""), other.text());
  }

  /** @brief Removes the last component; false, changing nothing, if `parent()` is nothing. */
  bool pop() & noexcept {
    const optional<path_view> up = view().parent();
    if (!up.has_value()) {
      return false;
    }
    const std::size_t left = up->text().size();
    text_.truncate(left);
    return true;
  }

  /** @brief Replaces the last component if it is a name, or else appends one. */
  [[nodiscard]] result<void> try_set_file_name(string_view name) & noexcept {
    if (view().file_name().has_value()) {
      (void)pop();
    }
    return try_push(path_view(name));
  }

  /**
   * @brief Replaces the extension, or adds one; an empty @p extension removes it. False, changing nothing, if there is
   * no file name. `error::invalid_argument` if @p extension contains a `/`.
   */
  [[nodiscard]] result<bool> try_set_extension(string_view extension) & noexcept {
    if (extension.find('/') != string_view::npos) {
      return reloco::unexpected(error::invalid_argument);
    }
    const optional<string_view> stem = view().file_stem();
    if (!stem.has_value()) {
      return false;
    }
    const std::size_t stem_size = stem->size();
    const std::size_t name_size = view().file_name()->size();
    text_.truncate(detail::trim_path_end(text_.view()).size() - name_size + stem_size);
    if (!extension.empty()) {
      if (const auto r = text_.try_append_all(string_view("."), extension); !r) {
        return reloco::unexpected(r.error());
      }
    }
    return true;
  }

private:
  string text_{};
};

inline path_view::path_view(const path_buf &path RELOCO_LIFETIMEBOUND) noexcept : text_(path.as_string().view()) {}

inline result<path_buf> path_view::try_to_path_buf(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
  return path_buf::try_create(text_, alloc);
}

inline result<path_buf> path_view::join(path_view other, allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
  result<path_buf> out = try_to_path_buf(alloc);
  if (out) {
    if (const auto r = out->try_push(other); !r) {
      return reloco::unexpected(r.error());
    }
  }
  return out;
}

inline result<path_buf> path_view::with_file_name(string_view name,
                                                  allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
  result<path_buf> out = try_to_path_buf(alloc);
  if (out) {
    if (const auto r = out->try_set_file_name(name); !r) {
      return reloco::unexpected(r.error());
    }
  }
  return out;
}

inline result<path_buf> path_view::with_extension(string_view extension,
                                                  allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
  result<path_buf> out = try_to_path_buf(alloc);
  if (out) {
    if (const auto r = out->try_set_extension(extension); !r) {
      return reloco::unexpected(r.error());
    }
  }
  return out;
}

inline result<path_buf> path_view::try_normalize(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
  result<path_buf> out = path_buf::try_create(string_view(), alloc);
  if (!out) {
    return out;
  }
  for (const path_component part : components()) {
    if (part.kind == path_component_kind::current) {
      continue;
    }
    if (part.kind == path_component_kind::parent) {
      if (!out->pop()) { // at the root, or at the beginning of a relative path
        return reloco::unexpected(error::invalid_argument);
      }
      continue;
    }
    if (const auto r = out->try_push(path_view(part.text)); !r) {
      return reloco::unexpected(r.error());
    }
  }
  return out;
}

} // namespace reloco
