// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file dynamic_library.hpp
 * @brief `dynamic_library`: a shared library opened at run time, after Rust's `libloading`. Empty unless
 * `RELOCO_HAS_POSIX_OS`; `RELOCO_HAS_DYNAMIC_LIBRARY` tells whether it is there.
 *
 * What is found in a library borrows it, so that nothing can call into code that has been unloaded.
 *
 * @code
 * RELOCO_UNSAFE("the plugin is ours, and declares plugin_run as int(int)") {
 *   auto plugin = reloco::posix::dynamic_library::open(path);
 *   auto run = plugin->symbol<int(int)>(name);
 *   const int r = (*run)(42);
 * }
 * @endcode
 *
 * Opening runs the library's initializers, and nothing in a symbol says what type it has: both are unsafe. Calling a
 * symbol once found is not. Older systems need the program linked with `-ldl` (`${CMAKE_DL_LIBS}`).
 */

#include "syscall.hpp"

#if RELOCO_HAS_POSIX_OS && __has_include(<dlfcn.h>)
#define RELOCO_HAS_DYNAMIC_LIBRARY 1

#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../phantom_borrow.hpp"
#include "../string.hpp"
#include "../string_view.hpp"

#include <cstring>
#include <dlfcn.h>
#include <type_traits>
#include <utility>

namespace reloco::posix {

class dynamic_library;

/** @brief How `dynamic_library::open` loads a library. */
struct dynamic_library_options {
  /** Look for each function the library needs when it is first called, not now: a missing one then ends the program. */
  bool lazy = false;
  /** Let libraries opened later use this one's symbols. */
  bool global = false;
};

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

/** @brief An open shared library, closed when this dies. Move-only. */
class RELOCO_OWNER RELOCO_SEND RELOCO_SYNC RELOCO_UNSAFE("any thread may look up symbols in a library, or close it")
    dynamic_library {
public:
  /**
   * @brief Loads the library at @p path, or finds it as `dlopen` does if @p path has no slash. On failure the error is
   * `error::not_found`, whatever went wrong; @p why, if given, gets the system's explanation.
   */
  RELOCO_UNSAFE("callers trust the library: its initializers run now, and its finalizers when it closes")
  [[nodiscard]] static result<dynamic_library> open(const string &path, const dynamic_library_options &options = {},
                                                    optional<string &> why = nullopt) noexcept {
    if (!detail::is_c_text(path.view())) {
      return reloco::unexpected(error::invalid_argument);
    }
    RELOCO_FAULT_FAIL(fault::library_open, error::not_found);
    const int flags = (options.lazy ? RTLD_LAZY : RTLD_NOW) | (options.global ? RTLD_GLOBAL : RTLD_LOCAL);
    RELOCO_UNSAFE(
        "path is a C string (checked above), and the caller trusts the library; dlerror's text is null or a C "
        "string, copied before the next dl call; the new object is the handle's one owner") {
      void *const handle = ::dlopen(path.unsafe_c_str(), flags);
      if (handle == nullptr) {
        const char *const text = ::dlerror();
        if (why && text != nullptr) {
          (void)why->try_assign(string_view(text, std::strlen(text)));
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
    RELOCO_UNSAFE("this function's contract: callers know that name is a function of type Signature, and safe to call "
                  "with any arguments") {
      static_assert(std::is_function_v<Signature>,
                    "dynamic_library::symbol takes a function type: use object for data");
      const auto address = find(name);
      if (!address) {
        return reloco::unexpected(address.error());
      }
      Signature *function = nullptr;
      static_assert(sizeof(function) == sizeof(void *));
      std::memcpy(&function, &*address, sizeof(function)); // POSIX: a function's address fits a void *
      return library_symbol<Signature>(function, *this);
    }
  }
  template <typename Signature> result<library_symbol<Signature>> symbol(const string &name) const && = delete;

  /** @brief The variable called @p name; `error::not_found` if there is none. */
  template <typename T>
  RELOCO_UNSAFE("callers know that name is a T, which nothing changes while the reference is used")
  [[nodiscard]] result<const T &> object(const string &name) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE(
        "this function's contract: callers know that name is a T, which nothing changes while the reference is used") {
      static_assert(std::is_object_v<T>, "dynamic_library::object takes an object type: use symbol for functions");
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
  RELOCO_UNSAFE("adopts handle: callers pass one from dlopen that nothing else closes")
  explicit dynamic_library(void *handle) noexcept : handle_(handle) {}

  [[nodiscard]] result<void *> find(const string &name) const noexcept {
    if (handle_ == nullptr || !detail::is_c_text(name.view())) {
      return reloco::unexpected(error::invalid_argument);
    }
    RELOCO_UNSAFE("handle_ is open, and name is NUL-terminated") {
      void *const address = ::dlsym(handle_, name.unsafe_c_str());
      if (address == nullptr) {
        return reloco::unexpected(error::not_found);
      }
      return address;
    }
  }

  result<void> release() noexcept {
    void *const handle = std::exchange(handle_, nullptr);
    if (handle != nullptr) {
      RELOCO_UNSAFE("handle was open, and this object no longer refers to it") {
        if (::dlclose(handle) != 0) {
          return reloco::unexpected(error::io_error);
        }
      }
    }
    return {};
  }

  void *handle_; // null once moved from or closed
};

} // namespace reloco::posix

#else
#define RELOCO_HAS_DYNAMIC_LIBRARY 0
#endif
