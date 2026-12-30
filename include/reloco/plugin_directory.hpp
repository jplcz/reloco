// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file plugin_directory.hpp
 * @brief Plugins from files in a set of directories, for the `plugin_manager` of `plugin.hpp`, on POSIX systems and
 * Windows. Empty unless `RELOCO_HAS_LIBRARIES`.
 *
 * @code
 * reloco::plugin_directories places;                                // the first ones win
 * RELOCO_UNSAFE("only our own packages put files there") {
 *   (void)places.add("/home/me/.local/lib/player");
 *   (void)places.add("/usr/lib/player");
 * }
 * reloco::array<reloco::plugin_slot<reloco::plugin_directory_tag>, 32> memory;
 * reloco::plugin_manager<reloco::plugin_directory_tag> plugins(places, memory.as_span());
 * auto n = plugins.load_all([](const reloco::plugin_failure &f) noexcept { report(f); });
 * @endcode
 *
 * - The plugin `flac` is the file `flac.so` (`.dll` on Windows, `.dylib` on macOS, or what `set_suffix` says), and what
 *   it depends on is looked for in the same places.
 * - If the version in one directory will not do, the next one is tried. To see its version, the module is opened: its
 *   initializers run.
 * - Directories that do not exist are skipped, and files that cannot be the name of a plugin are left alone.
 */

#include "dynamic_library.hpp"

#if RELOCO_HAS_LIBRARIES

#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "plugin.hpp"
#include "string.hpp"
#include "string_view.hpp"
#include "value_ref.hpp"
#include "vector.hpp"
#if RELOCO_HAS_POSIX_OS
#include "posix/filesystem.hpp"
#endif

#include <cstddef>
#include <utility>

namespace reloco {

/** @brief The loader for plugins from files; see the file comment. */
struct plugin_directory_tag {};

/** @brief Where plugins are, in the order in which they are looked for. */
class RELOCO_OWNER plugin_directories {
public:
#if defined(_WIN32)
  static constexpr string_view default_suffix = ".dll";
#elif defined(__APPLE__)
  static constexpr string_view default_suffix = ".dylib";
#else
  static constexpr string_view default_suffix = ".so";
#endif

  plugin_directories() noexcept = default;

  /** @brief Adds a directory after all others. A relative one follows the current directory. */
  RELOCO_UNSAFE("callers trust all plugins that are ever put into this directory: their code runs in this program, and "
                "is believed about its types")
  [[nodiscard]] result<void> add(string_view directory) noexcept {
    if (directory.empty() || directory.find('\0') != string_view::npos) {
      return reloco::unexpected(error::invalid_argument);
    }
    auto own = string::try_create(directory);
    if (!own) {
      return reloco::unexpected(own.error());
    }
    return paths_.try_push_back(std::move(*own));
  }
  /** @brief What the names of files end with, instead of `default_suffix`: such as ".plugin". */
  [[nodiscard]] result<void> set_suffix(string_view suffix) noexcept {
    if (suffix.find_first_of(string_view("/\\\0", 3)) != string_view::npos) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (const auto r = suffix_.try_assign(suffix); !r) {
      return r;
    }
    has_suffix_ = true;
    return {};
  }

  [[nodiscard]] std::size_t size() const noexcept { return paths_.size(); }
  [[nodiscard]] string_view suffix() const noexcept RELOCO_LIFETIMEBOUND {
    return has_suffix_ ? suffix_.view() : default_suffix;
  }
  /** @brief What the system said when it could not open the last module that is there but did not load. */
  [[nodiscard]] string_view explanation() const noexcept RELOCO_LIFETIMEBOUND { return why_.view(); }

private:
  friend struct plugin_loader_traits<plugin_directory_tag>;

  [[nodiscard]] result<string> file(std::size_t directory, string_view name) const noexcept {
    string path;
    if (const auto r = path.try_append_all(paths_[directory].view(), string_view("/"), name, suffix()); !r) {
      return reloco::unexpected(r.error());
    }
    return path;
  }
  /** @brief Calls `visit(name of a file)` for all files of a directory, if there is one. */
  template <typename Visit>
  [[nodiscard]] result<void> for_each_file(std::size_t directory, Visit &&visit) const noexcept;
  [[nodiscard]] static result<bool> exists(const string &path) noexcept;

  vector<string> paths_;
  string suffix_;
  string why_;
  bool has_suffix_{false};
};

#if RELOCO_HAS_POSIX_OS

template <typename Visit>
result<void> plugin_directories::for_each_file(std::size_t directory, Visit &&visit) const noexcept {
  auto files = posix::directory::open(paths_[directory]);
  if (!files) {
    return files.error() == error::not_found ? result<void>() : result<void>(reloco::unexpected(files.error()));
  }
  for (;;) {
    const auto entry = files->next();
    if (!entry) {
      return reloco::unexpected(entry.error());
    }
    if (!*entry) {
      return {};
    }
    visit((*entry)->name());
  }
}
inline result<bool> plugin_directories::exists(const string &path) noexcept {
  const auto found = posix::metadata(path);
  if (!found && found.error() != error::not_found && found.error() != error::not_a_directory) {
    return reloco::unexpected(found.error());
  }
  return found.has_value();
}

#else

template <typename Visit>
result<void> plugin_directories::for_each_file(std::size_t directory, Visit &&visit) const noexcept {
  string pattern;
  if (const auto r = pattern.try_append_all(paths_[directory].view(), string_view("/*")); !r) {
    return r;
  }
  const auto wide = windows::detail::wide_path(pattern.view());
  if (!wide) {
    return reloco::unexpected(wide.error());
  }
  auto found = vector<WIN32_FIND_DATAW>{};
  if (const auto r = found.try_resize(1); !r) { // too large for the stack
    return r;
  }
  RELOCO_UNSAFE("the pattern ends with a NUL, each call fills the one element, whose name ends with a NUL, and the "
                "handle is closed on the only way out") {
    const HANDLE h = ::FindFirstFileW(wide->data(), found.data());
    if (h == INVALID_HANDLE_VALUE) {
      const error e = windows::from_code(::GetLastError());
      return e == error::not_found ? result<void>() : result<void>(reloco::unexpected(e));
    }
    do {
      const wstring_view name(found[0].cFileName);
      inline_string<255> text;
      array<char, 255> bytes{};
      const auto n = utf16_to_utf8(span<const wchar_t>(name.data(), name.size()), bytes.as_span());
      if (n && text.try_assign(string_view(bytes.as_span().first(*n)))) {
        visit(text.view());
      }
    } while (::FindNextFileW(h, found.data()) != 0);
    ::FindClose(h);
  }
  return {};
}
inline result<bool> plugin_directories::exists(const string &path) noexcept {
  const auto wide = windows::detail::wide_path(path.view());
  if (!wide) {
    return reloco::unexpected(wide.error());
  }
  RELOCO_UNSAFE("the path ends with a NUL") { return ::GetFileAttributesW(wide->data()) != INVALID_FILE_ATTRIBUTES; }
}

#endif

template <>
struct RELOCO_UNSAFE("who adds a directory trusts the plugins in it, and a module stays mapped until it is closed")
    plugin_loader_traits<plugin_directory_tag> {
  using context_type = plugin_directories;
  using module_type = dynamic_library;

  [[nodiscard]] static result<module_type> try_load(value_ref<context_type> context, const plugin_request &r) noexcept {
    const auto good = version_requirement::parse(r.version);
    if (!good) {
      return reloco::unexpected(good.error());
    }
    optional<module_type> other; // of a version that will not do: better than none, as it says why
    bool broken = false;
    context->why_.clear();
    for (std::size_t i = 0; i < context->paths_.size(); ++i) {
      const auto path = context->file(i, r.name);
      if (!path) {
        return reloco::unexpected(path.error());
      }
      const auto there = plugin_directories::exists(*path);
      if (!there) {
        return reloco::unexpected(there.error());
      }
      if (!*there) {
        continue;
      }
      RELOCO_UNSAFE("who added the directory trusts the plugins in it") {
        auto module = dynamic_library::open(*path, {}, context->why_);
        if (!module) {
          broken = true;
          continue;
        }
        if (fits(context, *module, *good)) {
          return std::move(*module);
        }
        if (!other) {
          other.emplace(std::move(*module));
        }
      }
    }
    if (other) {
      return std::move(*other);
    }
    return reloco::unexpected(broken ? error::bad_message : error::not_found);
  }
  [[nodiscard]] static result<const reloco_plugin_descriptor &>
  descriptor(value_ref<context_type>, const module_type &module RELOCO_LIFETIMEBOUND) noexcept {
    const auto name = string::try_create("reloco_plugin_entry");
    if (!name) {
      return reloco::unexpected(name.error());
    }
    RELOCO_UNSAFE("a trusted plugin has its descriptor under this name, and never changes it") {
      return module.object<reloco_plugin_descriptor>(*name);
    }
  }
  static void unload(value_ref<context_type>, module_type module) noexcept { (void)std::move(module).close(); }

  [[nodiscard]] static result<bool> next(value_ref<context_type> context, string_view after,
                                         plugin_name &name) noexcept {
    bool any = false;
    const string_view suffix = context->suffix();
    for (std::size_t i = 0; i < context->paths_.size(); ++i) {
      const auto r = context->for_each_file(i, [&](string_view file) noexcept {
        if (file.size() <= suffix.size() || file.substr(file.size() - suffix.size()) != suffix) {
          return;
        }
        const string_view found = file.substr(0, file.size() - suffix.size());
        if (detail::plugin::is_name(found) && after < found && (!any || found < name.view())) {
          any = name.try_assign(found).has_value() || any;
        }
      });
      if (!r) {
        return reloco::unexpected(r.error());
      }
    }
    return any;
  }

private:
  [[nodiscard]] static bool fits(value_ref<context_type> context, const module_type &module,
                                 const version_requirement &good) noexcept {
    const auto d = descriptor(context, module);
    if (!d) {
      return false;
    }
    const auto known = detail::plugin::check(*d);
    return known && good.matches(known->version);
  }
};

} // namespace reloco

#endif // RELOCO_HAS_LIBRARIES
