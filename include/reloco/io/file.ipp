// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "file.hpp"

#if RELOCO_IO_HAS_IOCP
#include "../mem.hpp"
#include "../utf.hpp"
#include "../windows/error.hpp"
#endif

#include <algorithm>

namespace reloco::io {

#if RELOCO_IO_HAS_IOCP

namespace detail::windows {

[[nodiscard]] inline error last_file_error() noexcept { return reloco::windows::from_code(::GetLastError()); }

/** @brief Waits for a read or write of a file opened for overlapped use, on an event of its own. Its low bit keeps the
 * outcome from going to a completion port the file belongs to. */
template <typename Call>
[[nodiscard]] result<std::size_t> run_overlapped(HANDLE h, std::uint64_t offset, Call call) noexcept {
  RELOCO_UNSAFE("block and event outlive the request, which has ended when GetOverlappedResult returns") {
    const HANDLE event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (event == nullptr) {
      return reloco::unexpected(last_file_error());
    }
    OVERLAPPED block{};
    block.Offset = static_cast<DWORD>(offset & 0xFFFFFFFFU);
    block.OffsetHigh = static_cast<DWORD>(offset >> 32U);
    block.hEvent = reinterpret_cast<HANDLE>(reinterpret_cast<ULONG_PTR>(event) | 1U);
    DWORD moved = 0;
    DWORD code = 0;
    if (call(&block) == FALSE) {
      code = ::GetLastError();
    }
    if (code == 0 || code == ERROR_IO_PENDING) {
      code = ::GetOverlappedResult(h, &block, &moved, TRUE) != FALSE ? 0 : ::GetLastError();
    }
    (void)::CloseHandle(event);
    if (code == ERROR_HANDLE_EOF) {
      return std::size_t{0};
    }
    if (code != 0) {
      return reloco::unexpected(reloco::windows::from_code(code));
    }
    return static_cast<std::size_t>(moved);
  }
}
[[nodiscard]] inline DWORD part_of(std::size_t size) noexcept {
  return static_cast<DWORD>(std::min(size, std::size_t{1} << 30U));
}

} // namespace detail::windows

RELOCO_API result<file> file::open(const string &path, const fd_open_options &options) noexcept {
  const string_view text = path.view();
  if (!options.valid() || options.append || text.empty()) {
    return reloco::unexpected(error::invalid_argument);
  }
  for (const char c : text) {
    if (c == '\0') {
      return reloco::unexpected(error::invalid_argument);
    }
  }
  const auto units = utf8_to_utf16_length(text);
  if (!units) {
    return reloco::unexpected(units.error());
  }
  vector<wchar_t> wide(path.get_allocator());
  if (auto r = wide.try_resize(*units + 1U); !r) { // zeroed: the end of the string
    return reloco::unexpected(r.error());
  }
  if (auto r = utf8_to_utf16(text, span<wchar_t>(wide)); !r) {
    return reloco::unexpected(r.error());
  }
  const DWORD access = (options.read ? GENERIC_READ : 0U) | (options.write ? GENERIC_WRITE : 0U);
  const DWORD how = options.create_new ? CREATE_NEW
                    : options.create   ? (options.truncate ? CREATE_ALWAYS : OPEN_ALWAYS)
                                       : (options.truncate ? TRUNCATE_EXISTING : OPEN_EXISTING);
  RELOCO_UNSAFE("wide ends in a zero and outlives the call, and the handle it gives is owned once here") {
    const HANDLE h =
        unsafe_unbound(::CreateFileW(wide.data(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     nullptr, how, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr));
    if (h == INVALID_HANDLE_VALUE) {
      return reloco::unexpected(detail::windows::last_file_error());
    }
    return file(h);
  }
}

RELOCO_API void file::close() noexcept {
  if (handle_ != INVALID_HANDLE_VALUE) {
    RELOCO_UNSAFE("handle_ is owned by this file, and closed once") { (void)::CloseHandle(handle_); }
    handle_ = INVALID_HANDLE_VALUE;
  }
}

RELOCO_API result<std::size_t> file::read_at(std::uint64_t offset, span<std::byte> out) const noexcept {
  return detail::windows::run_overlapped(handle_, offset, [&](OVERLAPPED *block) noexcept {
    RELOCO_UNSAFE("ReadFile writes at most the bytes of out it is told, and is over before run_overlapped returns") {
      return ::ReadFile(handle_, out.data(), detail::windows::part_of(out.size()), nullptr, block);
    }
  });
}
RELOCO_API result<std::size_t> file::write_at(std::uint64_t offset, span<const std::byte> bytes) const noexcept {
  return detail::windows::run_overlapped(handle_, offset, [&](OVERLAPPED *block) noexcept {
    RELOCO_UNSAFE("WriteFile reads the bytes it is told, and is over before run_overlapped returns") {
      return ::WriteFile(handle_, bytes.data(), detail::windows::part_of(bytes.size()), nullptr, block);
    }
  });
}
RELOCO_API result<std::uint64_t> file::size() const noexcept {
  LARGE_INTEGER size{};
  RELOCO_UNSAFE("size is a live local the call fills") {
    if (::GetFileSizeEx(handle_, &size) == FALSE) {
      return reloco::unexpected(detail::windows::last_file_error());
    }
  }
  return static_cast<std::uint64_t>(size.QuadPart);
}
RELOCO_API result<void> file::set_size(std::uint64_t size) const noexcept {
  if (size > static_cast<std::uint64_t>(INT64_MAX)) {
    return reloco::unexpected(error::invalid_argument);
  }
  FILE_END_OF_FILE_INFO end{};
  end.EndOfFile.QuadPart = static_cast<LONGLONG>(size);
  RELOCO_UNSAFE("end is a live local of the size the call is told") {
    if (::SetFileInformationByHandle(handle_, FileEndOfFileInfo, &end, sizeof(end)) == FALSE) {
      return reloco::unexpected(detail::windows::last_file_error());
    }
  }
  return {};
}
RELOCO_API result<void> file::sync_all() const noexcept {
  if (::FlushFileBuffers(handle_) == FALSE) {
    return reloco::unexpected(detail::windows::last_file_error());
  }
  return {};
}
RELOCO_API result<void> file::sync_data() const noexcept { return sync_all(); }

#else

RELOCO_API result<file> file::open(const string &path, const fd_open_options &options) noexcept {
  if (options.append) {
    return reloco::unexpected(error::invalid_argument);
  }
  auto fd = owned_c_fd::open(path, options);
  if (!fd) {
    return reloco::unexpected(fd.error());
  }
  return file(std::move(*fd));
}
RELOCO_API result<std::size_t> file::read_at(std::uint64_t offset, span<std::byte> out) const noexcept {
  return borrow().read_at(offset, out);
}
RELOCO_API result<std::size_t> file::write_at(std::uint64_t offset, span<const std::byte> bytes) const noexcept {
  return borrow().write_at(offset, bytes);
}
RELOCO_API result<std::uint64_t> file::size() const noexcept {
  const auto info = borrow().metadata();
  if (!info) {
    return reloco::unexpected(info.error());
  }
  return info->size;
}
RELOCO_API result<void> file::set_size(std::uint64_t size) const noexcept { return borrow().set_size(size); }
RELOCO_API result<void> file::sync_all() const noexcept { return borrow().sync_all(); }
RELOCO_API result<void> file::sync_data() const noexcept { return borrow().sync_data(); }

#endif

namespace detail::files {

RELOCO_API result<vector<std::byte>> read_file_op::operator()() const noexcept {
  const result<file> f = file::open(path_, fd_open_options::read_only());
  if (!f) {
    return reloco::unexpected(f.error());
  }
  const auto size = f->size();
  if (!size) {
    return reloco::unexpected(size.error());
  }
  if (*size > most_) {
    return reloco::unexpected(error::file_too_large);
  }
  // The size is a hint: the file may change meanwhile, and some, as those of /proc, say 0. One byte more finds the end.
  constexpr std::size_t least = 4096;
  const std::size_t limit = most_ == ~std::size_t{0} ? most_ : most_ + 1U;
  std::size_t room = std::min(limit, *size < least ? least : static_cast<std::size_t>(*size) + 1U);
  vector<std::byte> bytes(alloc_);
  std::size_t done = 0;
  for (;;) {
    if (auto r = bytes.try_resize(room); !r) {
      return reloco::unexpected(r.error());
    }
    while (done < room) {
      const auto n = f->read_at(done, span<std::byte>(bytes).subspan(done));
      if (!n) {
        return reloco::unexpected(n.error());
      }
      if (*n == 0) {
        if (auto r = bytes.try_resize(done); !r) {
          return reloco::unexpected(r.error());
        }
        return bytes;
      }
      done += *n;
    }
    if (done > most_) {
      return reloco::unexpected(error::file_too_large);
    }
    room = room > limit / 2U ? limit : room * 2U;
  }
}

} // namespace detail::files

} // namespace reloco::io
