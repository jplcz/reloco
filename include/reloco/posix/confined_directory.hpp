// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file confined_directory.hpp
 * @brief `confined_directory`: files below one directory, and no others, whatever the path says. After Rust's
 * `cap_std::fs::Dir`. Empty unless `RELOCO_HAS_POSIX_OS`.
 *
 * For paths someone else chose: names in an archive, a request to a file server, a plugin's configuration. Checking
 * such a path for `..` is not enough, because a symbolic link can lead anywhere, and can be put there after the check.
 *
 * @code
 * auto uploads = reloco::posix::confined_directory::open(root);
 * auto file = uploads->open_file(requested, options);    // error::security_violation if that would leave root
 * @endcode
 *
 * Paths are followed one name at a time, by descriptor and never through a symbolic link: a link's text is read and
 * followed by the same rules, and `..` goes back to the directory the walk came from. So links and `..` work, as long
 * as they stay inside, and a file system that someone changes meanwhile cannot lead the walk out. Absolute paths and
 * absolute links are refused. Not covered: what is reachable inside without a path leading out, such as hard links and
 * mounted file systems.
 *
 * If someone replaces a link by a directory just as a path passes through it, that can fail with
 * `error::not_a_directory` or `error::symlink_loop`, although neither the old nor the new path would.
 *
 * A path deeper than the process can have open files fails with `error::resource_exhausted`.
 */

#include "filesystem.hpp"

#if RELOCO_HAS_POSIX_OS

#include "../default_allocator.hpp"
#include "../vector.hpp"

#include <cstddef>
#include <utility>

namespace reloco::posix {

namespace detail {

// A descriptor that is only a place to start from needs no right to list the directory.
inline constexpr int directory_flags = O_DIRECTORY |
#if defined(O_PATH)
                                       O_PATH;
#elif defined(O_SEARCH)
                                       O_SEARCH;
#else
                                       O_RDONLY;
#endif

/** @brief Where a symbolic link leads; `error::invalid_argument` if @p name is not one. */
[[nodiscard]] inline result<string> read_link_from(int dir, const string &name,
                                                   allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
  constexpr std::size_t longest = 64 * 1024; // more than any system allows
  for (std::size_t size = 256; size <= longest; size *= 2) {
    auto buffer = vector<char>::try_allocate_sized(alloc, size);
    if (!buffer) {
      return reloco::unexpected(buffer.error());
    }
    ssize_t length = 0;
    RELOCO_UNSAFE("the name is NUL-terminated, and the buffer has size writable chars") {
      length = ::readlinkat(dir, name.unsafe_c_str(), buffer->data(), buffer->size());
    }
    if (length < 0) {
      return reloco::unexpected(from_errno(errno));
    }
    if (static_cast<std::size_t>(length) < size) { // otherwise it may have been cut short
      return string::try_allocate(alloc,
                                  string_view(span<const char>(*buffer).first(static_cast<std::size_t>(length))));
    }
  }
  return reloco::unexpected(error::name_too_long);
}

/** @brief Follows a path below a directory up to its last name, which is left to the caller. */
class RELOCO_OWNER confined_walk {
public:
  [[nodiscard]] static result<confined_walk> start(c_fd root RELOCO_LIFETIMEBOUND, string_view path,
                                                   allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    if (!is_c_text(path)) {
      return reloco::unexpected(error::invalid_argument);
    }
    confined_walk walk(root, alloc);
    if (const auto r = walk.go_on(path); !r) {
      return reloco::unexpected(r.error());
    }
    return walk;
  }

  /** @brief The directory the last name is in. */
  [[nodiscard]] int dir() const noexcept { return below_.empty() ? root_.as_raw() : below_.back().borrow().as_raw(); }
  /** @brief The last name; "." if the path ended at a directory the walk is in already. */
  [[nodiscard]] const string &name() const noexcept RELOCO_LIFETIMEBOUND { return name_; }
  [[nodiscard]] bool at_directory() const noexcept { return name_.view() == string_view("."); }
  /** @brief Whether the path ended in a slash, so that it can only mean a directory. */
  [[nodiscard]] bool wants_directory() const noexcept { return slash_; }

  /** @brief If the last name is a symbolic link, goes on to where it leads. False if it is not one. */
  [[nodiscard]] result<bool> follow() noexcept {
    const auto target = read_link_from(dir(), name_, alloc_);
    if (!target) {
      return false; // whatever was wrong with the name was the caller's to find
    }
    if (++links_ > most_links) {
      return reloco::unexpected(error::symlink_loop);
    }
    if (target->empty()) {
      return reloco::unexpected(error::not_found);
    }
    if (const auto r = go_on(target->view()); !r) {
      return reloco::unexpected(r.error());
    }
    return true;
  }

private:
  static constexpr int most_links = 40;

  confined_walk(c_fd root RELOCO_LIFETIMEBOUND, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : root_(root), alloc_(alloc), below_(alloc), name_(alloc), rest_(alloc) {}

  // Walks to the last name of path followed by what is left of the current one. The names in between that are links
  // are put in front in the same way, so there is no recursion.
  result<void> go_on(string_view path) noexcept {
    if (const auto r = put_in_front(path); !r) {
      return r;
    }
    for (;;) {
      const auto more = next_name();
      if (!more) {
        return reloco::unexpected(more.error());
      }
      if (!*more) {
        return {};
      }
      auto next = open_from(dir(), name_, directory_flags | O_NOFOLLOW, 0);
      if (next) {
        if (const auto r = below_.try_push_back(std::move(*next)); !r) {
          return reloco::unexpected(r.error());
        }
        continue;
      }
      // Systems report a link in different ways, so just see whether it is one.
      const auto target = read_link_from(dir(), name_, alloc_);
      if (!target) {
        return reloco::unexpected(next.error());
      }
      if (++links_ > most_links) {
        return reloco::unexpected(error::symlink_loop);
      }
      if (const auto r = put_in_front(target->view()); !r) {
        return r;
      }
    }
  }

  result<void> put_in_front(string_view path) noexcept {
    if (!path.empty() && path.front() == '/') {
      return reloco::unexpected(error::security_violation);
    }
    auto joined = string::try_allocate_concat(alloc_, path, rest_.view().substr(at_));
    if (!joined) {
      return reloco::unexpected(joined.error());
    }
    rest_ = std::move(*joined);
    at_ = 0;
    return {};
  }

  // Takes one name off rest_ into name_. False if it is the last one, which is not entered.
  result<bool> next_name() noexcept {
    for (;;) {
      std::size_t from = skip(at_, true);
      if (from == rest_.size()) {
        at_ = from;
        slash_ = false;
        if (const auto r = name_.try_assign(string_view(".")); !r) {
          return reloco::unexpected(r.error());
        }
        return false;
      }
      const std::size_t to = skip(from, false);
      at_ = to;
      const string_view found = rest_.view().substr(from, to - from);
      if (found == string_view(".")) {
        continue;
      }
      if (found == string_view("..")) {
        if (below_.empty()) {
          return reloco::unexpected(error::security_violation);
        }
        below_.pop_back();
        continue;
      }
      if (const auto r = name_.try_assign(found); !r) {
        return reloco::unexpected(r.error());
      }
      slash_ = to != rest_.size();
      return skip(to, true) != rest_.size();
    }
  }

  // The first place from at on where slashes end (or start).
  [[nodiscard]] std::size_t skip(std::size_t at, bool slashes) const noexcept {
    const string_view text = rest_.view();
    while (at < text.size() && (text[at] == '/') == slashes) {
      ++at;
    }
    return at;
  }

  c_fd root_;
  allocator_ref alloc_;
  vector<owned_c_fd> below_; // the directories entered below root_, for `..` to return to
  string name_;
  string rest_; // the path not walked yet is rest_ from at_ on
  std::size_t at_ = 0;
  int links_ = 0;
  bool slash_ = false;
};

} // namespace detail

/** @brief A directory whose files are opened, listed and changed by paths that cannot leave it. Move-only. */
class RELOCO_OWNER confined_directory {
public:
  /** @brief Opens @p path, which is trusted and followed as usual, as the directory to stay in. */
  [[nodiscard]] static result<confined_directory>
  open(const string &path, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    auto fd = detail::open_from(AT_FDCWD, path, detail::directory_flags, 0);
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    return confined_directory(std::move(*fd), alloc);
  }

  /** @brief Stays in the directory @p fd is open on. */
  explicit confined_directory(owned_c_fd fd, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : fd_(std::move(fd)), alloc_(alloc) {}

  /** @brief Opens the file at @p path. `create_new` does not follow a symbolic link at the end; the rest do. */
  [[nodiscard]] result<owned_c_fd> open_file(string_view path, const fd_open_options &options) const noexcept {
    if (!options.valid()) {
      return reloco::unexpected(error::invalid_argument);
    }
    const int flags = posix_fd_system::open_flags(options) | O_NOFOLLOW;
    return at_end(path, !options.create_new, [&](const detail::confined_walk &at) noexcept -> result<owned_c_fd> {
      if (at.at_directory() || at.wants_directory()) {
        return reloco::unexpected(error::is_a_directory);
      }
      return detail::open_from(at.dir(), at.name(), flags, options.permissions);
    });
  }

  /** @brief The directory at @p path, to stay in from now on: its `..` is refused as well. */
  [[nodiscard]] result<confined_directory> open_directory(string_view path) const noexcept {
    auto fd = directory_at(path);
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    return confined_directory(std::move(*fd), alloc_);
  }

  /** @brief Lists the directory at @p path ("." for this one). */
  [[nodiscard]] result<directory> list(string_view path) const noexcept {
    const auto fd = directory_at(path);
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    const auto self = string::try_allocate(alloc_, string_view("."));
    if (!self) {
      return reloco::unexpected(self.error());
    }
    return directory::open_at(fd->borrow(), *self);
  }

  /** @brief What the system knows about the file at @p path, following symbolic links that stay inside. */
  [[nodiscard]] result<file_metadata> metadata(string_view path) const noexcept { return metadata_of(path, true); }
  /** @brief As `metadata`, but about a symbolic link itself if @p path is one. */
  [[nodiscard]] result<file_metadata> symlink_metadata(string_view path) const noexcept {
    return metadata_of(path, false);
  }

  /** @brief Creates one directory; its parent must exist. */
  result<void> create_directory(string_view path, unsigned permissions = 0777) const noexcept {
    return at_name(path, [&](const detail::confined_walk &at) noexcept {
      return detail::create_directory_from(at.dir(), at.name(), permissions);
    });
  }
  /** @brief Removes an empty directory. */
  result<void> remove_directory(string_view path) const noexcept {
    return at_name(path, [](const detail::confined_walk &at) noexcept {
      return detail::remove_from(at.dir(), at.name(), AT_REMOVEDIR);
    });
  }
  /** @brief Removes a file's name, or a symbolic link's own. */
  result<void> remove_file(string_view path) const noexcept {
    return at_name(path, [](const detail::confined_walk &at) noexcept -> result<void> {
      if (at.wants_directory()) {
        return reloco::unexpected(error::is_a_directory);
      }
      return detail::remove_from(at.dir(), at.name(), 0);
    });
  }
  /** @brief Renames @p from to @p to, replacing a file there. Symbolic links at the end are not followed. */
  result<void> rename(string_view from, string_view to) const noexcept {
    return at_name(from, [&](const detail::confined_walk &source) noexcept {
      return at_name(to, [&](const detail::confined_walk &target) noexcept -> result<void> {
        if (source.wants_directory() || target.wants_directory()) {
          const auto found = detail::metadata_from(source.dir(), source.name(), AT_SYMLINK_NOFOLLOW);
          if (!found) {
            return reloco::unexpected(found.error());
          }
          if (found->kind != file_kind::directory) {
            return reloco::unexpected(error::not_a_directory);
          }
        }
        return detail::rename_from(source.dir(), source.name(), target.dir(), target.name());
      });
    });
  }

  /** @brief The descriptor, for calls this class lacks. A path given to those is not confined. */
  [[nodiscard]] c_fd borrow() const & noexcept RELOCO_LIFETIMEBOUND { return fd_.borrow(); }
  c_fd borrow() const && = delete;

private:
  // Calls action with the last name of path, and again with where it leads as long as that fails on a link.
  template <typename Action>
  [[nodiscard]] auto at_end(string_view path, bool follow, Action action) const noexcept
      -> decltype(action(std::declval<const detail::confined_walk &>())) {
    auto walk = detail::confined_walk::start(fd_.borrow(), path, alloc_);
    if (!walk) {
      return reloco::unexpected(walk.error());
    }
    for (;;) {
      auto r = action(*walk);
      if (r || !follow) {
        return r;
      }
      const auto went = walk->follow();
      if (!went) {
        return reloco::unexpected(went.error());
      }
      if (!*went) {
        return r;
      }
    }
  }

  // As at_end for what needs a name of its own, which "." and ".." are not.
  template <typename Action> result<void> at_name(string_view path, Action action) const noexcept {
    return at_end(path, false, [&](const detail::confined_walk &at) noexcept -> result<void> {
      if (at.at_directory()) {
        return reloco::unexpected(error::invalid_argument);
      }
      return action(at);
    });
  }

  [[nodiscard]] result<owned_c_fd> directory_at(string_view path) const noexcept {
    return at_end(path, true, [](const detail::confined_walk &at) noexcept {
      return detail::open_from(at.dir(), at.name(), detail::directory_flags | O_NOFOLLOW, 0);
    });
  }

  [[nodiscard]] result<file_metadata> metadata_of(string_view path, bool follow) const noexcept {
    // A link followed by a slash means the directory it leads to.
    const bool through = follow || (!path.empty() && path.back() == '/');
    return at_end(path, through, [&](const detail::confined_walk &at) noexcept -> result<file_metadata> {
      auto found = detail::metadata_from(at.dir(), at.name(), AT_SYMLINK_NOFOLLOW);
      if (!found) {
        return found;
      }
      if (through && found->kind == file_kind::symlink) {
        return reloco::unexpected(error::symlink_loop); // at_end follows it
      }
      if (at.wants_directory() && found->kind != file_kind::directory) {
        return reloco::unexpected(error::not_a_directory);
      }
      return found;
    });
  }

  owned_c_fd fd_;
  allocator_ref alloc_;
};

} // namespace reloco::posix

#endif // RELOCO_HAS_POSIX_OS
