// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file atomic_file.hpp
 * @brief `atomic_file`, which replaces a file in one step, and `temporary_file`. Empty unless `RELOCO_HAS_POSIX_OS`.
 *
 * Writing over a file in place loses it if the program or the machine stops halfway. An `atomic_file` writes a new file
 * beside it, and puts that in its place only when it is complete and on the disk:
 *
 * @code
 * auto out = reloco::posix::atomic_file::create(path);
 * RELOCO_TRY(out->file().write_all(text));
 * RELOCO_TRY(std::move(*out).commit());        // others see the old file or the new one, never a part
 *
 * RELOCO_TRY(reloco::posix::replace_file(path, bytes)); // the same in one call
 * @endcode
 *
 * Without `commit` the old file stays and the new one is removed. If the program is killed before that, a file whose
 * name begins with `.tmp-` is left behind.
 *
 * The directory is held open, so this works even if it is renamed meanwhile. If the path names a symbolic link, the
 * link is replaced, not the file it leads to. The new file belongs to this process's user, whoever owned the old one.
 */

#include "../default_allocator.hpp"
#include "../path.hpp"
#include "entropy.hpp"
#include "filesystem.hpp"

#if RELOCO_HAS_POSIX_OS

#include <cstddef>
#include <cstdint>
#include <sys/stat.h>
#include <utility>

namespace reloco::posix {

/** @brief A new file with a name nobody else has, open for reading and writing; removed when this is destroyed. */
class RELOCO_OWNER temporary_file {
public:
  /** @brief Creates one in @p directory (`"."` for the current one), which only this user can open. */
  [[nodiscard]] static result<temporary_file>
  create_in(const string &directory, unsigned permissions = 0600,
            allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    result<owned_c_fd> dir = open_directory(directory);
    if (!dir) {
      return reloco::unexpected(dir.error());
    }
    return create_in(std::move(*dir), permissions, alloc);
  }
  /** @brief Creates one in the open @p directory. */
  [[nodiscard]] static result<temporary_file>
  create_in(owned_c_fd directory, unsigned permissions = 0600,
            allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    fd_open_options options;
    options.read = true;
    options.write = true;
    options.create_new = true;
    options.permissions = permissions;
    for (int tries = 0; tries < 16; ++tries) { // two of 2^64 names being the same is rare; 16 times is an attack
      result<string> name = random_name(alloc);
      if (!name) {
        return reloco::unexpected(name.error());
      }
      result<owned_c_fd> file = open_at(directory.borrow(), *name, options);
      if (file) {
        return temporary_file(std::move(directory), std::move(*name), std::move(*file));
      }
      if (file.error() != error::already_exists) {
        return reloco::unexpected(file.error());
      }
    }
    return reloco::unexpected(error::already_exists);
  }

  temporary_file(temporary_file &&other) noexcept
      : directory_(std::move(other.directory_)), name_(std::move(other.name_)), file_(std::move(other.file_)),
        named_(std::exchange(other.named_, false)) {}
  temporary_file &operator=(temporary_file &&) = delete;
  temporary_file(const temporary_file &) = delete;
  temporary_file &operator=(const temporary_file &) = delete;
  ~temporary_file() {
    if (named_) {
      (void)remove_file_at(directory_.borrow(), name_);
    }
  }

  [[nodiscard]] c_fd file() const & noexcept RELOCO_LIFETIMEBOUND { return file_.borrow(); }
  /** @brief The directory it is in. */
  [[nodiscard]] c_fd directory() const & noexcept RELOCO_LIFETIMEBOUND { return directory_.borrow(); }
  /** @brief Its name in that directory. */
  [[nodiscard]] string_view name() const & noexcept RELOCO_LIFETIMEBOUND { return name_.view(); }

  /**
   * @brief Renames it to @p name in the same directory, replacing a file there, and keeps it. Gives the open file. If
   * that fails, the file is removed.
   */
  [[nodiscard]] result<owned_c_fd> persist(const string &name) && noexcept {
    if (const auto r = rename_at(directory_.borrow(), name_, directory_.borrow(), name); !r) {
      return reloco::unexpected(r.error()); // the destructor removes it
    }
    named_ = false;
    return std::move(file_);
  }

  /** @brief Removes the name now and gives the open file, whose space is free again once it is closed. */
  [[nodiscard]] result<owned_c_fd> unlink() && noexcept {
    if (const auto r = remove_file_at(directory_.borrow(), name_); !r) {
      return reloco::unexpected(r.error());
    }
    named_ = false;
    return std::move(file_);
  }

private:
  temporary_file(owned_c_fd directory, string name, owned_c_fd file) noexcept
      : directory_(std::move(directory)), name_(std::move(name)), file_(std::move(file)) {}

  static result<string> random_name(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    result<std::uint64_t> value = random_value<std::uint64_t>();
    if (!value) {
      return reloco::unexpected(value.error());
    }
    array<char, 16> digits{};
    for (char &digit : digits) {
      digit = string_view("0123456789abcdef")[static_cast<std::size_t>(*value & 15U)];
      *value >>= 4U;
    }
    result<string> name = string::try_allocate(alloc, string_view(".tmp-"));
    if (name) {
      if (const auto r = name->try_append(string_view(span<const char>(digits))); !r) {
        return reloco::unexpected(r.error());
      }
    }
    return name;
  }

  owned_c_fd directory_;
  string name_;
  owned_c_fd file_;
  bool named_{true}; // the name is still there, and is this object's to remove
};

/** @brief A new version of a file, which takes the old one's place with `commit`. See the file comment. */
class RELOCO_OWNER atomic_file {
public:
  /**
   * @brief Begins a new version of the file at @p path, which need not exist, in a directory that must. It gets the old
   * file's permissions, or @p permissions, less the umask, if there is none.
   */
  [[nodiscard]] static result<atomic_file>
  create(const string &path, unsigned permissions = 0666,
         allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    const path_view whole(path);
    const optional<string_view> last = whole.file_name();
    if (!last.has_value() || whole.text().back() == '/' || !detail::is_c_text(whole.text())) {
      return reloco::unexpected(error::invalid_argument);
    }
    const string_view up = whole.parent()->text();
    const result<string> parent = string::try_allocate(alloc, up.empty() ? string_view(".") : up);
    if (!parent) {
      return reloco::unexpected(parent.error());
    }
    result<string> name = string::try_allocate(alloc, *last);
    if (!name) {
      return reloco::unexpected(name.error());
    }
    result<owned_c_fd> dir = open_directory(*parent);
    if (!dir) {
      return reloco::unexpected(dir.error());
    }
    const result<file_metadata> old = symlink_metadata_at(dir->borrow(), *name);
    if (!old && old.error() != error::not_found) {
      return reloco::unexpected(old.error());
    }
    const bool replaces = old && old->kind == file_kind::regular;
    result<temporary_file> next = temporary_file::create_in(std::move(*dir), replaces ? 0600 : permissions, alloc);
    if (!next) {
      return reloco::unexpected(next.error());
    }
    if (replaces) { // set-user-ID and the like are for the old contents only
      if (const auto r = detail::check(::fchmod(next->file().as_raw(), static_cast<mode_t>(old->permissions & 0777U)));
          !r) {
        return reloco::unexpected(r.error());
      }
    }
    return atomic_file(std::move(*next), std::move(*name));
  }

  /** @brief The new version, open for reading and writing. */
  [[nodiscard]] c_fd file() const & noexcept RELOCO_LIFETIMEBOUND { return next_.file(); }

  /**
   * @brief Writes the new version to the disk and puts it in the old one's place. If this fails the old file is still
   * there, except when only the last step did, writing the directory to the disk: then the new one is in place, but may
   * not survive a power failure.
   */
  [[nodiscard]] result<void> commit() && noexcept {
    if (const auto r = next_.file().sync_all(); !r) {
      return r;
    }
    result<owned_c_fd> directory = next_.directory().try_clone();
    if (!directory) {
      return reloco::unexpected(directory.error());
    }
    if (const auto r = std::move(next_).persist(name_); !r) {
      return reloco::unexpected(r.error());
    }
    const auto r = directory->borrow().sync_all();
    if (!r && r.error() == error::invalid_argument) {
      return {}; // a file system that does not sync directories
    }
    return r;
  }

private:
  atomic_file(temporary_file next, string name) noexcept : next_(std::move(next)), name_(std::move(name)) {}

  temporary_file next_;
  string name_;
};

/** @brief Replaces the contents of the file at @p path by @p bytes in one step (see `atomic_file`). */
[[nodiscard]] inline result<void> replace_file(const string &path, span<const std::byte> bytes) noexcept {
  result<atomic_file> next = atomic_file::create(path);
  if (!next) {
    return reloco::unexpected(next.error());
  }
  if (const auto r = next->file().write_all(bytes); !r) {
    return r;
  }
  return std::move(*next).commit();
}
[[nodiscard]] inline result<void> replace_file(const string &path, string_view text) noexcept {
  return replace_file(path, text.as_bytes());
}

} // namespace reloco::posix

#endif // RELOCO_HAS_POSIX_OS
