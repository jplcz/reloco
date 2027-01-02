// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file windows/dynamic_library.hpp
 * @brief `dynamic_library` on Windows: a DLL opened at run time. Used as `posix/dynamic_library.hpp`; see there, and
 * `dynamic_library.hpp` for the one of the system being built for. Empty unless `RELOCO_HAS_WINDOWS_LIBRARY`.
 *
 * Paths are UTF-8. The DLLs that it needs are looked for next to it and in the directories of the system, never in the
 * current directory.
 */

#include "error.hpp"

#if defined(_WIN32) && !defined(RELOCO_KERNEL)
#define RELOCO_HAS_WINDOWS_LIBRARY 1

#include "../array.hpp"
#include "../expected.hpp"
#include "../fault_points.hpp"
#include "../lifetime.hpp"
#include "../markers.hpp"
#include "../optional.hpp"
#include "../phantom_borrow.hpp"
#include "../span.hpp"
#include "../string.hpp"
#include "../string_view.hpp"
#include "../utf.hpp"
#include "../vector.hpp"

#include <cstddef>
#include <cstring>
#include <type_traits>
#include <utility>

namespace reloco::windows {

class dynamic_library;

/** @brief How `dynamic_library::open` loads a library. Windows always looks for all functions at once, and never lets
 * other libraries see them. */
struct dynamic_library_options {
  bool lazy = false;   ///< No effect.
  bool global = false; ///< No effect.
};

namespace detail {

/** @brief UTF-8 as the system wants it, with a terminator. `invalid_argument` if it is empty or holds a NUL. */
[[nodiscard]] inline result<vector<wchar_t>> wide_path(string_view text) noexcept {
  if (text.empty() || text.find('\0') != string_view::npos) {
    return reloco::unexpected(error::invalid_argument);
  }
  vector<wchar_t> wide;
  if (const auto r = wide.try_resize(text.size() + 1); !r) { // never more units than bytes
    return reloco::unexpected(r.error());
  }
  const auto n = utf8_to_utf16(text, span<wchar_t>(wide).first(text.size()));
  if (!n) {
    return reloco::unexpected(n.error());
  }
  wide[*n] = L'\0';
  return wide;
}

/** @brief What the system says about an error, in the language of the user. */
RELOCO_NOINLINE inline void explain(DWORD code, string &why) noexcept {
  array<char, 200> text{};
  DWORD n = 0;
  RELOCO_UNSAFE("the call gets the buffer with its size") {
    n = ::FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, text.data(),
                         static_cast<DWORD>(text.size()), nullptr);
  }
  (void)why.try_assign(string_view(text.as_span().first(n)).trim_ascii());
}

} // namespace detail

template <typename Signature> class library_symbol; // Primary template undefined

/** @brief A function in a `dynamic_library`, which it borrows. Call it like the function; it must not throw. */
template <typename R, typename... Args> class RELOCO_POINTER library_symbol<R(Args...)> {
public:
  R operator()(Args... args) const noexcept { return function_(static_cast<Args &&>(args)...); }

private:
  friend class dynamic_library;
  library_symbol(R (*function)(Args...), const dynamic_library &library RELOCO_LIFETIMEBOUND) noexcept
      : function_(function), library_(library) {}

  R (*function_)(Args...);
  RELOCO_NO_UNIQUE_ADDRESS phantom_borrow<dynamic_library> library_;
};

/** @brief An open DLL, closed when this dies. Move-only. */
class RELOCO_OWNER RELOCO_SEND RELOCO_SYNC RELOCO_UNSAFE("any thread may look up symbols in a library, or close it")
    dynamic_library {
public:
  /**
   * @brief Loads the DLL at @p path, or finds it in the directories of the system and of the program if @p path is
   * only a name. On failure the error is `error::not_found`, whatever went wrong; @p why, if given, gets the system's
   * explanation.
   */
  RELOCO_UNSAFE("callers trust the library: its initializers run now, and its finalizers when it closes")
  [[nodiscard]] static result<dynamic_library> open(const string &path, const dynamic_library_options & = {},
                                                    optional<string &> why = nullopt) noexcept {
    const auto given = detail::wide_path(path.view());
    if (!given) {
      return reloco::unexpected(given.error());
    }
    RELOCO_FAULT_FAIL(fault::library_open, error::not_found);
    const bool has_directory = path.view().find_first_of("/\\") != string_view::npos;
    HMODULE handle = nullptr;
    RELOCO_UNSAFE("the names end with a NUL, and buffers go with their sizes; the caller trusts the library") {
      if (!has_directory) {
        handle = ::LoadLibraryExW(given->data(), nullptr, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
      } else {
        // The search next to the library needs its whole path.
        const DWORD size = ::GetFullPathNameW(given->data(), 0, nullptr, nullptr);
        vector<wchar_t> whole;
        if (const auto r = whole.try_resize(std::size_t{size} + 1); !r) {
          return reloco::unexpected(r.error());
        }
        const DWORD n = ::GetFullPathNameW(given->data(), size, whole.data(), nullptr);
        if (n != 0 && n < size) {
          handle = ::LoadLibraryExW(whole.data(), nullptr,
                                    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        }
      }
      if (handle == nullptr) {
        if (why) {
          detail::explain(::GetLastError(), *why);
        }
        return reloco::unexpected(error::not_found);
      }
      return dynamic_library(handle);
    }
  }

  dynamic_library(dynamic_library &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
  dynamic_library &operator=(dynamic_library &&other) noexcept {
    if (this != &other) {
      (void)release();
      handle_ = std::exchange(other.handle_, nullptr);
    }
    return *this;
  }
  dynamic_library(const dynamic_library &) = delete;
  dynamic_library &operator=(const dynamic_library &) = delete;
  ~dynamic_library() { (void)release(); }

  /** @brief The function called @p name; `error::not_found` if there is none. C++ names are mangled. */
  template <typename Signature>
  RELOCO_UNSAFE("callers know that name is a function of type Signature, and safe to call with any arguments")
  [[nodiscard]] result<library_symbol<Signature>> symbol(const string &name) const & noexcept RELOCO_LIFETIMEBOUND {
    static_assert(std::is_function_v<Signature>, "dynamic_library::symbol takes a function type: use object for data");
    RELOCO_UNSAFE("this function's contract: callers know that name is a function of type Signature, and safe to call "
                  "with any arguments") {
      const auto address = find(name);
      if (!address) {
        return reloco::unexpected(address.error());
      }
      Signature *function = nullptr;
      static_assert(sizeof(function) == sizeof(void *));
      std::memcpy(&function, &*address, sizeof(function));
      return library_symbol<Signature>(function, *this);
    }
  }
  template <typename Signature> result<library_symbol<Signature>> symbol(const string &name) const && = delete;

  /** @brief The variable called @p name; `error::not_found` if there is none. */
  template <typename T>
  RELOCO_UNSAFE("callers know that name is a T, which nothing changes while the reference is used")
  [[nodiscard]] result<const T &> object(const string &name) const & noexcept RELOCO_LIFETIMEBOUND {
    static_assert(std::is_object_v<T>, "dynamic_library::object takes an object type: use symbol for functions");
    RELOCO_UNSAFE(
        "this function's contract: callers know that name is a T, which nothing changes while the reference is used") {
      const auto address = find(name);
      if (!address) {
        return reloco::unexpected(address.error());
      }
      return *static_cast<const T *>(*address);
    }
  }
  template <typename T> result<const T &> object(const string &name) const && = delete;

  /** @brief Closes the library now, to learn whether that failed (`error::io_error`). */
  result<void> close() && noexcept { return release(); }

private:
  RELOCO_UNSAFE("adopts handle: callers pass one from LoadLibrary that nothing else closes")
  explicit dynamic_library(HMODULE handle) noexcept : handle_(handle) {}

  [[nodiscard]] result<void *> find(const string &name) const noexcept {
    if (handle_ == nullptr || name.empty() || name.view().find('\0') != string_view::npos) {
      return reloco::unexpected(error::invalid_argument);
    }
    RELOCO_UNSAFE("handle_ is open, and name is NUL-terminated; on Windows a function's address fits a void *") {
      const FARPROC found = ::GetProcAddress(handle_, name.unsafe_c_str());
      if (found == nullptr) {
        return reloco::unexpected(error::not_found);
      }
      void *address = nullptr;
      static_assert(sizeof(found) == sizeof(address));
      std::memcpy(&address, &found, sizeof(address));
      return address;
    }
  }

  result<void> release() noexcept {
    const HMODULE handle = std::exchange(handle_, nullptr);
    if (handle != nullptr) {
      RELOCO_UNSAFE("handle was open, and this object no longer refers to it") {
        if (::FreeLibrary(handle) == 0) {
          return reloco::unexpected(error::io_error);
        }
      }
    }
    return {};
  }

  HMODULE handle_; // null once moved from or closed
};

} // namespace reloco::windows

#else
#define RELOCO_HAS_WINDOWS_LIBRARY 0
#endif
