// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file executable_memory.hpp
 * @brief Memory for machine code that a program makes itself. It is never writable and executable at one address:
 * `writable_code` becomes `executable_code` and back, and `live_code` can be written while other parts of it run,
 * through a second address.
 *
 * @code
 * RELOCO_ASSIGN_OR_RETURN(auto draft, reloco::writable_code::try_create(code.size()));
 * draft.bytes().first(code.size()).copy_from(code.bytes());              // see code_buffer.hpp
 * RELOCO_ASSIGN_OR_RETURN(const auto ready, std::move(draft).try_seal()); // no more writing
 * RELOCO_UNSAFE("the code at 0 is a function of this type, and `ready` outlives the call") {
 *   const int answer = ready.function<int()>(0)();
 * }
 * @endcode
 *
 * Whether the bytes are a function of that type, and right, only the caller can know, so getting one is unsafe. Clang's
 * `-fsanitize=function` looks at the 8 bytes in front of a function: let none begin at 0 if you use it.
 *
 * `System` makes the pages; `posix_code_system` and `windows_code_system` are there, a kernel brings its own:
 *
 * @code
 * struct my_code_system {
 *   static std::size_t page_size() noexcept;                                       // a power of two
 *   // `size` is a number of whole pages, above 0. The memory is zeroed.
 *   static reloco::result<std::byte *> map(std::size_t size) noexcept;             // readable and writable
 *   static reloco::result<void> make_executable(std::byte *at, std::size_t size) noexcept;    // and not writable
 *   static reloco::result<void> make_writable(std::byte *at, std::size_t size) noexcept;      // and not executable
 *   static void unmap(std::byte *at, std::size_t size) noexcept;
 *   // The same pages at two addresses, or `unsupported_operation`.
 *   static reloco::result<reloco::code_views> map_twice(std::size_t size) noexcept;
 *   static void unmap_twice(reloco::code_views at, std::size_t size) noexcept;
 *   // What was written is what runs from here on, on all processors (the caches for data and code may be two).
 *   static void sync(std::byte *at, std::size_t size) noexcept;
 * };
 * @endcode
 */

#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "fault_points.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "send_sync.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>
#include <utility>

#if RELOCO_HAS_POSIX_MMAP
#include "error_errno.hpp"
#include <cerrno>
#include <sys/mman.h>
#include <unistd.h>
#elif defined(_WIN32) && !defined(RELOCO_KERNEL)
#include "windows/error.hpp"
#endif

namespace reloco {

/** @brief Where the same pages are: to be written, and to be run. */
struct code_views {
  std::byte *write;
  std::byte *run;
};

namespace detail {

/** @brief @p size, rounded up to whole pages. */
template <typename System> [[nodiscard]] result<std::size_t> code_pages(std::size_t size) noexcept {
  const std::size_t page = System::page_size();
  const auto most = checked_add(size, page - 1);
  if (size == 0 || !most) {
    return reloco::unexpected(size == 0 ? error::invalid_argument : error::allocation_failed);
  }
  return *most & ~(page - 1);
}

/** @brief Pages at one address, which are given back at the end. */
template <typename System>
class RELOCO_OWNER RELOCO_SEND RELOCO_SYNC
RELOCO_UNSAFE("const members change nothing, and the pages are lent out as the object is borrowed") code_mapping {
public:
  [[nodiscard]] static result<code_mapping> try_create(std::size_t size) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const std::size_t whole, code_pages<System>(size));
    RELOCO_FAULT_FAIL(fault::code_map, error::allocation_failed);
    const result<std::byte *> at = System::map(whole);
    if (!at) {
      return reloco::unexpected(at.error());
    }
    return code_mapping(*at, whole);
  }
  code_mapping(code_mapping &&other) noexcept
      : at_(std::exchange(other.at_, nullptr)), size_(std::exchange(other.size_, 0)) {}
  code_mapping &operator=(code_mapping &&other) noexcept {
    if (this != &other) {
      unmap();
      at_ = std::exchange(other.at_, nullptr);
      size_ = std::exchange(other.size_, 0);
    }
    return *this;
  }
  code_mapping(const code_mapping &) = delete;
  code_mapping &operator=(const code_mapping &) = delete;
  ~code_mapping() { unmap(); }

  [[nodiscard]] std::byte *data() const noexcept RELOCO_LIFETIMEBOUND { return at_; }
  [[nodiscard]] std::size_t size() const noexcept { return size_; }

private:
  code_mapping(std::byte *at, std::size_t size) noexcept : at_(at), size_(size) {}
  void unmap() noexcept {
    if (at_ != nullptr) {
      RELOCO_UNSAFE("these are the pages that this object made, and nothing borrows them any more") {
        System::unmap(at_, size_);
      }
    }
  }
  std::byte *at_;
  std::size_t size_;
};

/** @brief The function that begins at @p offset. */
template <typename Function>
RELOCO_UNSAFE("the caller knows that a function of this type begins there, and keeps the memory while it is used")
[[nodiscard]] Function *function_at(std::byte *base, std::size_t size, std::size_t offset) noexcept {
  static_assert(std::is_function_v<Function>, "executable memory: Function is a type such as int(int)");
  RELOCO_ASSERT(offset < size, "executable memory: there is no such place");
  RELOCO_UNSAFE("offset is inside of the pages; that a function is there is this function's contract") {
    return reinterpret_cast<Function *>(base + offset);
  }
}

} // namespace detail

template <typename System> class basic_executable_code;

/** @brief Whole pages for code that is still being written; see the file comment. Move-only. */
template <typename System> class RELOCO_OWNER basic_writable_code {
public:
  /** @brief At least @p size zeroed bytes. */
  [[nodiscard]] static result<basic_writable_code> try_create(std::size_t size) noexcept {
    RELOCO_ASSIGN_OR_RETURN(auto pages, detail::code_mapping<System>::try_create(size));
    return basic_writable_code(std::move(pages));
  }
  [[nodiscard]] span<std::byte> bytes() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the pages are writable while this object has them, and lent as it is") {
      return span<std::byte>(pages_.data(), pages_.size());
    }
  }
  [[nodiscard]] std::size_t size() const noexcept { return pages_.size(); }
  /** @brief Ends the writing. After an error the memory is gone. */
  [[nodiscard]] result<basic_executable_code<System>> try_seal() && noexcept;

private:
  friend class basic_executable_code<System>;
  explicit basic_writable_code(detail::code_mapping<System> &&pages) noexcept : pages_(std::move(pages)) {}
  detail::code_mapping<System> pages_;
};

/** @brief Whole pages of code that nobody can write; see the file comment. Move-only. */
template <typename System> class RELOCO_OWNER basic_executable_code {
public:
  [[nodiscard]] span<const std::byte> bytes() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the pages are readable while this object has them, and lent as it is") {
      return span<const std::byte>(pages_.data(), pages_.size());
    }
  }
  span<const std::byte> bytes() const && = delete;
  [[nodiscard]] std::size_t size() const noexcept { return pages_.size(); }
  /** @brief The function at @p offset, which asserts only that this is inside of the memory. */
  template <typename Function>
  RELOCO_UNSAFE("the caller knows that a function of this type begins there, and keeps this object while it is used")
  [[nodiscard]] Function *function(std::size_t offset) const noexcept {
    RELOCO_UNSAFE("this function's contract is the same") {
      return detail::function_at<Function>(pages_.data(), pages_.size(), offset);
    }
  }
  /** @brief To write again. After an error the memory is gone. No thread may be running the code. */
  RELOCO_UNSAFE("the caller knows that nothing runs this code, and that no pointer to a function in it is used again")
  [[nodiscard]] result<basic_writable_code<System>> try_unseal() && noexcept {
    detail::code_mapping<System> pages = std::move(pages_);
    RELOCO_UNSAFE("these are whole pages of a mapping of its own, and this function's contract is that none runs") {
      RELOCO_RETURN_IF_ERROR(System::make_writable(pages.data(), pages.size()));
    }
    return basic_writable_code<System>(std::move(pages));
  }

private:
  friend class basic_writable_code<System>;
  explicit basic_executable_code(detail::code_mapping<System> &&pages) noexcept : pages_(std::move(pages)) {}
  detail::code_mapping<System> pages_;
};

template <typename System> result<basic_executable_code<System>> basic_writable_code<System>::try_seal() && noexcept {
  detail::code_mapping<System> pages = std::move(pages_);
  RELOCO_UNSAFE("these are whole pages of a mapping of its own, and this object, which lent them, is used up") {
    RELOCO_RETURN_IF_ERROR(System::make_executable(pages.data(), pages.size()));
    System::sync(pages.data(), pages.size());
  }
  return basic_executable_code<System>(std::move(pages));
}

/**
 * @brief Whole pages that are at two addresses: at one they can be written, at the other they run. For a program that
 * adds code while other threads run what is there. Which part is free is the caller's business. Move-only.
 */
template <typename System>
class RELOCO_OWNER RELOCO_SEND RELOCO_SYNC RELOCO_UNSAFE("const members only read, and writing needs the only access")
    basic_live_code {
public:
  /** @brief At least @p size zeroed bytes. `unsupported_operation` where the system cannot do this. */
  [[nodiscard]] static result<basic_live_code> try_create(std::size_t size) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const std::size_t whole, detail::code_pages<System>(size));
    RELOCO_FAULT_FAIL(fault::code_map, error::allocation_failed);
    const result<code_views> at = System::map_twice(whole);
    if (!at) {
      return reloco::unexpected(at.error());
    }
    return basic_live_code(*at, whole);
  }
  // Copied, then cleared: with /O2, MSVC 19.52 makes both sides null if std::exchange takes the two pointers at once.
  basic_live_code(basic_live_code &&other) noexcept : at_(other.at_), size_(std::exchange(other.size_, 0)) {
    other.at_ = code_views{};
  }
  basic_live_code &operator=(basic_live_code &&other) noexcept {
    if (this != &other) {
      unmap();
      at_ = other.at_;
      other.at_ = code_views{};
      size_ = std::exchange(other.size_, 0);
    }
    return *this;
  }
  basic_live_code(const basic_live_code &) = delete;
  basic_live_code &operator=(const basic_live_code &) = delete;
  ~basic_live_code() { unmap(); }

  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  /** @brief The address at which the byte at @p offset runs, for code that depends on it. */
  [[nodiscard]] std::uintptr_t address(std::size_t offset) const noexcept {
    RELOCO_ASSERT(offset <= size_, "live_code: there is no such place");
    RELOCO_UNSAFE("only the address is taken") { return reinterpret_cast<std::uintptr_t>(at_.run) + offset; }
  }
  /** @brief Puts @p code at @p offset, ready to run. `out_of_bounds` if it does not fit. */
  RELOCO_UNSAFE("the caller knows that nothing runs the bytes that are written over")
  [[nodiscard]] result<void> try_write(std::size_t offset, span<const std::byte> code) noexcept {
    if (offset > size_ || code.size() > size_ - offset) {
      return reloco::unexpected(error::out_of_bounds);
    }
    if (!code.empty()) {
      RELOCO_UNSAFE("the range was checked, for both views; that nothing runs there is this function's contract") {
        std::memcpy(at_.write + offset, code.data(), code.size());
        System::sync(at_.run + offset, code.size());
      }
    }
    return {};
  }
  /** @brief The function at @p offset, which asserts only that this is inside of the memory. */
  template <typename Function>
  RELOCO_UNSAFE("the caller knows that a function of this type begins there, and keeps this object while it is used")
  [[nodiscard]] Function *function(std::size_t offset) const noexcept {
    RELOCO_UNSAFE("this function's contract is the same") {
      return detail::function_at<Function>(at_.run, size_, offset);
    }
  }

private:
  basic_live_code(code_views at, std::size_t size) noexcept : at_(at), size_(size) {}
  void unmap() noexcept {
    if (at_.run != nullptr) {
      RELOCO_UNSAFE("these are the pages that this object made, and nothing borrows them any more") {
        System::unmap_twice(at_, size_);
      }
    }
  }
  code_views at_;
  std::size_t size_;
};

#if RELOCO_HAS_POSIX_MMAP

/** @brief Pages from `mmap`. Two addresses need `memfd_create` (Linux, and FreeBSD from 13 on). */
struct posix_code_system {
  [[nodiscard]] static std::size_t page_size() noexcept {
    const long size = ::sysconf(_SC_PAGESIZE);
    RELOCO_ASSERT(size > 0, "sysconf(_SC_PAGESIZE) failed");
    return static_cast<std::size_t>(size);
  }
  [[nodiscard]] static result<std::byte *> map(std::size_t size) noexcept {
#if defined(MAP_ANONYMOUS)
    return checked_map(size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1);
#else
    return checked_map(size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1);
#endif
  }
  RELOCO_UNSAFE("callers pass a whole live mapping that nobody writes any more")
  [[nodiscard]] static result<void> make_executable(std::byte *at, std::size_t size) noexcept {
    RELOCO_UNSAFE("this function's contract") { return checked(::mprotect(at, size, PROT_READ | PROT_EXEC)); }
  }
  RELOCO_UNSAFE("callers pass a whole live mapping that nobody runs any more")
  [[nodiscard]] static result<void> make_writable(std::byte *at, std::size_t size) noexcept {
    RELOCO_UNSAFE("this function's contract") { return checked(::mprotect(at, size, PROT_READ | PROT_WRITE)); }
  }
  RELOCO_UNSAFE("callers pass a whole live mapping that nobody uses any more")
  static void unmap(std::byte *at, std::size_t size) noexcept {
    RELOCO_UNSAFE("this function's contract") { (void)::munmap(at, size); }
  }
  [[nodiscard]] static result<code_views> map_twice(std::size_t size) noexcept {
#if defined(MFD_CLOEXEC)
    if (size > static_cast<std::size_t>(std::numeric_limits<off_t>::max())) {
      return reloco::unexpected(error::allocation_failed);
    }
    RELOCO_UNSAFE("a descriptor of its own, closed below; the mappings keep the memory") {
      const int fd = ::memfd_create("code", MFD_CLOEXEC);
      if (fd < 0) {
        return reloco::unexpected(from_errno(errno));
      }
      const auto views = map_both(fd, size);
      (void)::close(fd);
      return views;
    }
#else
    (void)size;
    return reloco::unexpected(error::unsupported_operation);
#endif
  }
  RELOCO_UNSAFE("callers pass what map_twice gave, and nobody uses it any more")
  static void unmap_twice(code_views at, std::size_t size) noexcept {
    RELOCO_UNSAFE("this function's contract") {
      unmap(at.write, size);
      unmap(at.run, size);
    }
  }
  RELOCO_UNSAFE("callers pass a part of a live mapping")
  static void sync(std::byte *at, std::size_t size) noexcept {
    RELOCO_UNSAFE("this function's contract") {
      RELOCO_SYNC_CODE(reinterpret_cast<char *>(at), reinterpret_cast<char *>(at + size));
    }
  }

private:
  [[nodiscard]] static result<void> checked(int outcome) noexcept {
    return outcome == 0 ? result<void>() : reloco::unexpected(from_errno(errno));
  }
  [[nodiscard]] static result<std::byte *> checked_map(std::size_t size, int protection, int flags, int fd) noexcept {
    RELOCO_UNSAFE("a new mapping, where the system wants it") {
      void *const at = ::mmap(nullptr, size, protection, flags, fd, 0);
      if (at == MAP_FAILED) {
        return reloco::unexpected(from_errno(errno));
      }
      return static_cast<std::byte *>(at);
    }
  }
#if defined(MFD_CLOEXEC)
  [[nodiscard]] static result<code_views> map_both(int fd, std::size_t size) noexcept {
    RELOCO_RETURN_IF_ERROR(checked(::ftruncate(fd, static_cast<off_t>(size))));
    const result<std::byte *> write = checked_map(size, PROT_READ | PROT_WRITE, MAP_SHARED, fd);
    if (!write) {
      return reloco::unexpected(write.error());
    }
    const result<std::byte *> run = checked_map(size, PROT_READ | PROT_EXEC, MAP_SHARED, fd);
    if (!run) {
      RELOCO_UNSAFE("the first mapping, which nobody has seen") { unmap(*write, size); }
      return reloco::unexpected(run.error());
    }
    RELOCO_UNSAFE("only names where the two mappings are") { return code_views{*write, *run}; }
  }
#endif
};
using default_code_system = posix_code_system;
/** @brief `1` where the system makes pages for code. */
#define RELOCO_HAS_CODE_SYSTEM 1

#elif defined(_WIN32) && !defined(RELOCO_KERNEL)

/** @brief Pages from `VirtualAlloc`, and at two addresses from a file mapping without a file. */
struct windows_code_system {
  [[nodiscard]] static std::size_t page_size() noexcept {
    SYSTEM_INFO info{};
    RELOCO_UNSAFE("the call fills info") { ::GetSystemInfo(&info); }
    return info.dwPageSize;
  }
  [[nodiscard]] static result<std::byte *> map(std::size_t size) noexcept {
    RELOCO_UNSAFE("new pages, where the system wants them") {
      return address(::VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    }
  }
  RELOCO_UNSAFE("callers pass a whole live mapping that nobody writes any more")
  [[nodiscard]] static result<void> make_executable(std::byte *at, std::size_t size) noexcept {
    RELOCO_UNSAFE("this function's contract") { return protect(at, size, PAGE_EXECUTE_READ); }
  }
  RELOCO_UNSAFE("callers pass a whole live mapping that nobody runs any more")
  [[nodiscard]] static result<void> make_writable(std::byte *at, std::size_t size) noexcept {
    RELOCO_UNSAFE("this function's contract") { return protect(at, size, PAGE_READWRITE); }
  }
  RELOCO_UNSAFE("callers pass a whole live mapping that nobody uses any more")
  static void unmap(std::byte *at, std::size_t /*size*/) noexcept {
    RELOCO_UNSAFE("this function's contract") { (void)::VirtualFree(at, 0, MEM_RELEASE); }
  }
  [[nodiscard]] static result<code_views> map_twice(std::size_t size) noexcept {
    RELOCO_UNSAFE("a mapping of its own, whose handle is closed here; the views keep the memory") {
      const std::uint64_t bytes = size;
      const HANDLE pages =
          ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_EXECUTE_READWRITE, static_cast<DWORD>(bytes >> 32U),
                               static_cast<DWORD>(bytes & 0xFFFFFFFFU), nullptr);
      if (pages == nullptr) {
        return reloco::unexpected(windows::from_code(::GetLastError()));
      }
      const result<std::byte *> write = address(::MapViewOfFile(pages, FILE_MAP_WRITE, 0, 0, size));
      const result<std::byte *> run = address(::MapViewOfFile(pages, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, 0, size));
      (void)::CloseHandle(pages);
      if (write.has_value() && run.has_value()) {
        return code_views{*write, *run};
      }
      if (write.has_value()) {
        (void)::UnmapViewOfFile(*write);
      }
      if (run.has_value()) {
        (void)::UnmapViewOfFile(*run);
      }
      return reloco::unexpected(write.has_value() ? run.error() : write.error());
    }
  }
  RELOCO_UNSAFE("callers pass what map_twice gave, and nobody uses it any more")
  static void unmap_twice(code_views at, std::size_t /*size*/) noexcept {
    RELOCO_UNSAFE("this function's contract") {
      (void)::UnmapViewOfFile(at.write);
      (void)::UnmapViewOfFile(at.run);
    }
  }
  RELOCO_UNSAFE("callers pass a part of a live mapping")
  static void sync(std::byte *at, std::size_t size) noexcept {
    RELOCO_UNSAFE("this function's contract") { (void)::FlushInstructionCache(::GetCurrentProcess(), at, size); }
  }

private:
  [[nodiscard]] static result<std::byte *> address(void *at) noexcept {
    if (at == nullptr) {
      return reloco::unexpected(windows::from_code(::GetLastError()));
    }
    return static_cast<std::byte *>(at);
  }
  RELOCO_UNSAFE("callers pass a whole live mapping, and nobody relies on what this takes away")
  [[nodiscard]] static result<void> protect(std::byte *at, std::size_t size, DWORD how) noexcept {
    DWORD before = 0;
    RELOCO_UNSAFE("this function's contract; the call fills before") {
      if (::VirtualProtect(at, size, how, &before) == FALSE) {
        return reloco::unexpected(windows::from_code(::GetLastError()));
      }
    }
    return {};
  }
};
using default_code_system = windows_code_system;
#define RELOCO_HAS_CODE_SYSTEM 1

#else
#define RELOCO_HAS_CODE_SYSTEM 0
#endif

#if RELOCO_HAS_CODE_SYSTEM
using writable_code = basic_writable_code<default_code_system>;
using executable_code = basic_executable_code<default_code_system>;
using live_code = basic_live_code<default_code_system>;
#endif

} // namespace reloco
