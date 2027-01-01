// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file wasm_wasi.hpp
 * @brief Runs ordinary programs in C, C++, Rust, Go or Zig that were compiled for WASI (preview 1), with `wasm.hpp`:
 * they can print, read what you give them, know the time, sleep, and nothing else.
 *
 * @code
 * // clang --target=wasm32-wasip1 --sysroot=... -Os main.c -o main.wasm       rustc --target wasm32-wasip1 main.rs
 * struct my_host {                                       // what the program may do is what you write here
 *   result<std::size_t> write(unsigned stream, span<const std::byte> bytes) noexcept;   // 1: output, 2: errors
 *   result<std::size_t> read(span<std::byte> out) noexcept;                             // 0: there is no more
 *   result<void> random(span<std::byte> out) noexcept;
 *   std::uint64_t now(wasm::wasi::clock which) noexcept;                                // in nanoseconds
 * };
 *
 * const reloco::array<string_view, 2> arguments{"greet", "world"};
 * const reloco::array<wasm::wasi::file, 1> files{{{"etc/config.txt", bytes}}};          // can be read, not changed
 * wasm::wasi::process p(host, {arguments, {}, files});
 *
 * auto run = wasm::instance::make(*program, {wasm::wasi::functions}, words, memory);
 * const auto start = program->find_function("_start");    // result<function_id>
 * (void)run->begin(*start);
 * switch (p.run(*run, 1'000'000)) {
 * case wasm::wasi::state::done:         // main returned 0
 * case wasm::wasi::state::exited:       // p.exit_code()
 * case wasm::wasi::state::waits:        // sleeps for p.delay(), or your host said try_again: call run again later
 * case wasm::wasi::state::out_of_steps: // call run again
 * case wasm::wasi::state::host_call:    // one of your own functions: run->give(...), and run again
 * case wasm::wasi::state::trap:         // run->why()
 * }
 * @endcode
 *
 * - **Your host may say `try_again`**: the program then waits in the middle of its call, and nothing else does. Any
 * other error is an input/output error for the program.
 * - **Files** are bytes that you have, such as from flash, with names like `etc/config.txt`; they are in the root
 *   directory. All that would change one is refused (`EROFS`), and so are names with `..`. `readdir` is not here.
 * - **Own functions** beside these: `functions_and(mine)` has both. Take numbers below `first_id`.
 * - A library (`-mexec-model=reactor`) has `_initialize` in place of `_start`: call it once, then its functions.
 * - What is not here is there but gives an error, as on a system without it: sockets, changes of files, signals. So a
 *   program does not fail to load because its library could open a socket.
 * - `instance::save` does not have the files that are open, and how far they were read.
 *
 * Nothing is allocated; `process` has room for @p Files open files. A call takes no more time than it takes to go
 * through the memory of the program, but that is not counted in steps.
 */

#include "array.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "wasm.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace reloco::wasm::wasi {

enum class clock : std::uint8_t {
  realtime,  ///< Since 1970.
  monotonic, ///< Since anything, and never back.
};
/** @brief A file that the program can read. */
struct RELOCO_POINTER file {
  string_view name{}; ///< Its directories are there by themselves.
  span<const std::byte> bytes{};
};
/** @brief What the program finds. */
struct RELOCO_POINTER settings {
  span<const string_view> arguments{};   ///< The first is the name of the program.
  span<const string_view> environment{}; ///< Each like "HOME=/".
  span<const file> files{};
  bool terminal{
      true}; ///< It writes line by line. Else its library keeps output until there is enough, or until the end.
};
/** @brief Why `process::run` came back. */
enum class state : std::uint8_t {
  done,         ///< The function has returned.
  exited,       ///< It ended itself: see `exit_code`.
  waits,        ///< It sleeps, or your host said `try_again`. See `delay`, and call `run` again.
  out_of_steps, ///< Call `run` again.
  host_call,    ///< It calls a function of yours, as in `instance::run`. Answer, and call `run` again.
  trap,         ///< It is over: see `instance::why`.
};

namespace detail {

/** @brief The functions of WASI, in the order of `functions`. */
enum class call : std::uint32_t {
  args_get,
  args_sizes_get,
  environ_get,
  environ_sizes_get,
  clock_res_get,
  clock_time_get,
  fd_advise,
  fd_allocate,
  fd_close,
  fd_datasync,
  fd_fdstat_get,
  fd_fdstat_set_flags,
  fd_fdstat_set_rights,
  fd_filestat_get,
  fd_filestat_set_size,
  fd_filestat_set_times,
  fd_pread,
  fd_prestat_get,
  fd_prestat_dir_name,
  fd_pwrite,
  fd_read,
  fd_readdir,
  fd_renumber,
  fd_seek,
  fd_sync,
  fd_tell,
  fd_write,
  path_create_directory,
  path_filestat_get,
  path_filestat_set_times,
  path_link,
  path_open,
  path_readlink,
  path_remove_directory,
  path_rename,
  path_symlink,
  path_unlink_file,
  poll_oneoff,
  proc_exit,
  proc_raise,
  random_get,
  sched_yield,
  sock_accept,
  sock_recv,
  sock_send,
  sock_shutdown,
  count,
};

/** @brief What a function gives: 0, or what went wrong, by the numbers of WASI. */
enum class code : std::uint32_t {
  success = 0,
  bad_descriptor = 8,
  fault = 21,
  invalid = 28,
  input_output = 29,
  is_directory = 31,
  too_many_files = 33,
  no_entry = 44,
  not_directory = 54,
  not_socket = 57,
  not_supported = 58,
  overflow = 61,
  read_only = 69,
  no_seek = 70,
  not_capable = 76,
};
enum class file_type : std::uint8_t { unknown = 0, terminal = 2, directory = 3, regular = 4 };

/** @brief The parts of a name one after the other, without what is empty or ".". */
class RELOCO_POINTER name_parts {
public:
  explicit name_parts(string_view name RELOCO_LIFETIMEBOUND) noexcept : rest_(name) {}
  /** @brief The next one; empty at the end. */
  [[nodiscard]] string_view next() noexcept {
    while (!rest_.empty()) {
      const std::size_t end = std::min(rest_.find('/'), rest_.size());
      const string_view part = rest_.substr(0, end);
      rest_ = rest_.substr(std::min(end + 1U, rest_.size()));
      if (!part.empty() && part != string_view(".")) {
        return part;
      }
    }
    return {};
  }

private:
  string_view rest_;
};

} // namespace detail

/** @brief The `host_function::id` of the first of these functions; the others follow. */
inline constexpr std::uint32_t first_id = 0x5741'5300;

/** @brief What to give to `instance::make`. */
inline constexpr array<host_function, static_cast<std::size_t>(detail::call::count)> functions = [] {
  constexpr string_view module("wasi_snapshot_preview1");
  array<host_function, static_cast<std::size_t>(detail::call::count)> all{{
      {module, "args_get", "ii>i"},
      {module, "args_sizes_get", "ii>i"},
      {module, "environ_get", "ii>i"},
      {module, "environ_sizes_get", "ii>i"},
      {module, "clock_res_get", "ii>i"},
      {module, "clock_time_get", "iIi>i"},
      {module, "fd_advise", "iIIi>i"},
      {module, "fd_allocate", "iII>i"},
      {module, "fd_close", "i>i"},
      {module, "fd_datasync", "i>i"},
      {module, "fd_fdstat_get", "ii>i"},
      {module, "fd_fdstat_set_flags", "ii>i"},
      {module, "fd_fdstat_set_rights", "iII>i"},
      {module, "fd_filestat_get", "ii>i"},
      {module, "fd_filestat_set_size", "iI>i"},
      {module, "fd_filestat_set_times", "iIIi>i"},
      {module, "fd_pread", "iiiIi>i"},
      {module, "fd_prestat_get", "ii>i"},
      {module, "fd_prestat_dir_name", "iii>i"},
      {module, "fd_pwrite", "iiiIi>i"},
      {module, "fd_read", "iiii>i"},
      {module, "fd_readdir", "iiiIi>i"},
      {module, "fd_renumber", "ii>i"},
      {module, "fd_seek", "iIii>i"},
      {module, "fd_sync", "i>i"},
      {module, "fd_tell", "ii>i"},
      {module, "fd_write", "iiii>i"},
      {module, "path_create_directory", "iii>i"},
      {module, "path_filestat_get", "iiiii>i"},
      {module, "path_filestat_set_times", "iiiiIIi>i"},
      {module, "path_link", "iiiiiii>i"},
      {module, "path_open", "iiiiiIIii>i"},
      {module, "path_readlink", "iiiiii>i"},
      {module, "path_remove_directory", "iii>i"},
      {module, "path_rename", "iiiiii>i"},
      {module, "path_symlink", "iiiii>i"},
      {module, "path_unlink_file", "iii>i"},
      {module, "poll_oneoff", "iiii>i"},
      {module, "proc_exit", "i>"},
      {module, "proc_raise", "i>i"},
      {module, "random_get", "ii>i"},
      {module, "sched_yield", ">i"},
      {module, "sock_accept", "iii>i"},
      {module, "sock_recv", "iiiiii>i"},
      {module, "sock_send", "iiiii>i"},
      {module, "sock_shutdown", "ii>i"},
  }};
  std::uint32_t id = first_id;
  for (host_function &f : all) {
    f.id = id++;
  }
  return all;
}();
/** @brief These and @p mine, for `host::functions`. */
template <std::size_t N>
[[nodiscard]] constexpr array<host_function, N + functions.size()>
functions_and(const array<host_function, N> &mine) noexcept {
  array<host_function, N + functions.size()> all{};
  for (std::size_t i = 0; i < all.size(); ++i) {
    all[i] = i < N ? mine[i] : functions[i - N];
  }
  return all;
}

/** @brief A program as WASI sees it: its files, and what it waits for. See the file comment. */
template <typename Host, std::size_t Files = 8> class RELOCO_POINTER process {
public:
  explicit process(Host &host RELOCO_LIFETIMEBOUND, const settings &given = {}) noexcept : host_(host), given_(given) {}

  /** @brief Goes on for at most @p steps, and answers all calls of WASI. */
  [[nodiscard]] state run(instance &i, std::uint64_t steps) noexcept {
    const std::uint64_t before = i.steps_taken();
    for (;;) {
      const std::uint64_t taken = i.steps_taken() - before;
      switch (i.run(steps > taken ? steps - taken : 0U)) {
      case stop::done:
        return state::done;
      case stop::out_of_steps:
        return state::out_of_steps;
      case stop::trap:
        return state::trap;
      case stop::host_call:
        break;
      }
      const state s = answer(i);
      if (s != state::done) {
        return s;
      }
    }
  }
  /** @brief Answers one call, if you run the instance yourself: `done`, it is answered; `exited`; `waits`, ask again
   * later; or `host_call`, it is not of WASI. */
  [[nodiscard]] state answer(instance &i) noexcept {
    const std::uint32_t id = i.host_id();
    if (id < first_id || id - first_id >= functions.size()) {
      return state::host_call;
    }
    const auto which = static_cast<detail::call>(id - first_id);
    delay_ = nullopt;
    if (which == detail::call::proc_exit) {
      exit_code_ = i.argument<std::uint32_t>(0);
      i.abandon();
      return state::exited;
    }
    const optional<detail::code> c = call(which, i);
    if (!c) {
      return state::waits;
    }
    sleeps_since_ = nullopt;
    return i.give(static_cast<std::uint32_t>(*c)) ? state::done : state::trap;
  }

  /** @brief With what it ended itself, after `exited`: 0 is good. `main` of C does so with what it returns, but for 0.
   */
  [[nodiscard]] optional<std::uint32_t> exit_code() const noexcept { return exit_code_; }
  /** @brief After `waits`: how long it sleeps yet. Nothing if it waits for your host, which then knows when. */
  [[nodiscard]] optional<duration> delay() const noexcept { return delay_; }

private:
  using call_id = detail::call;
  using code = detail::code;

  static constexpr std::uint32_t root = 3; // the descriptor of the directory; files follow
  static constexpr std::uint32_t first_file = 4;
  static constexpr std::uint32_t most_parts = 1024;        // of memory in one call, as IOV_MAX
  static constexpr std::uint32_t most_subscriptions = 256; // in one poll
  static constexpr std::uint64_t may_read = (1U << 1U) | (1U << 2U) | (1U << 5U) | (1U << 21U) | (1U << 27U);
  static constexpr std::uint64_t may_write = 1U << 6U;
  static constexpr std::uint64_t may_open = (1U << 13U) | (1U << 18U) | (1U << 21U);

  struct open_file {
    std::size_t file{0}; // of given_.files
    std::uint64_t at{0};
  };
  /** @brief Where a name leads. */
  struct place {
    enum class kind : std::uint8_t { nowhere, outside, file, directory };
    kind is{kind::nowhere};
    std::size_t file{0};
  };

  // ---- The memory of the program. Nothing that it says is trusted.

  template <typename T> [[nodiscard]] static bool put(instance &i, std::uint32_t address, T value) noexcept {
    const auto to = i.bytes(address, sizeof(T));
    if (!to) {
      return false;
    }
    std::uint64_t rest = value;
    for (std::byte &b : *to) {
      b = static_cast<std::byte>(rest);
      rest >>= 8U;
    }
    return true;
  }
  template <typename T> [[nodiscard]] static optional<T> get(instance &i, std::uint32_t address) noexcept {
    const auto from = i.bytes(address, sizeof(T));
    if (!from) {
      return nullopt;
    }
    std::uint64_t value = 0;
    for (std::size_t n = sizeof(T); n-- != 0;) {
      value = value << 8U | std::to_integer<std::uint64_t>((*from)[n]);
    }
    return static_cast<T>(value);
  }
  /** @brief An argument, which is an i32. */
  [[nodiscard]] static std::uint32_t number(const instance &i, std::size_t n) noexcept {
    return i.argument<std::uint32_t>(n);
  }
  [[nodiscard]] static code stored(bool good) noexcept { return good ? code::success : code::fault; }
  /** @brief Fills a structure with zeros, so that the program sees nothing old between its fields. */
  [[nodiscard]] static bool clear(instance &i, std::uint32_t address, std::uint32_t size) noexcept {
    const auto to = i.bytes(address, size);
    if (to) {
      to->fill(std::byte{0});
    }
    return to.has_value();
  }

  // ---- The calls. Nothing: it waits, and the call comes again.

  [[nodiscard]] optional<code> call(call_id which, instance &i) noexcept {
    switch (which) {
    case call_id::args_get:
      return put_texts(i, given_.arguments);
    case call_id::args_sizes_get:
      return put_sizes(i, given_.arguments);
    case call_id::environ_get:
      return put_texts(i, given_.environment);
    case call_id::environ_sizes_get:
      return put_sizes(i, given_.environment);
    case call_id::clock_res_get:
      return number(i, 0) > 1 ? code::invalid : stored(put<std::uint64_t>(i, number(i, 1), 1000));
    case call_id::clock_time_get:
      return number(i, 0) > 1
                 ? code::invalid
                 : stored(put<std::uint64_t>(i, number(i, 2), host_.now(static_cast<clock>(number(i, 0)))));
    case call_id::random_get:
      return random(i);
    case call_id::sched_yield:
      return code::success;
    case call_id::poll_oneoff:
      return poll(i);
    case call_id::fd_write:
      return number(i, 0) == 1 || number(i, 0) == 2 ? write(i) : code::bad_descriptor;
    case call_id::fd_read:
      return number(i, 0) == 0 ? read_stream(i) : read_file(i, nullopt);
    case call_id::fd_pread:
      return number(i, 0) < first_file ? code::no_seek : read_file(i, i.argument<std::uint64_t>(3));
    case call_id::fd_seek:
      return seek(i);
    case call_id::fd_tell:
      return tell(i);
    case call_id::fd_close:
      return close(number(i, 0));
    case call_id::fd_fdstat_get:
      return describe(i);
    case call_id::fd_filestat_get:
      return stat_open(i);
    case call_id::fd_prestat_get: // its name is "/"
      return number(i, 0) != root ? code::bad_descriptor
                                  : stored(put<std::uint32_t>(i, number(i, 1), 0) &&
                                           number(i, 1) <= std::numeric_limits<std::uint32_t>::max() - 4U &&
                                           put<std::uint32_t>(i, number(i, 1) + 4U, 1));
    case call_id::fd_prestat_dir_name:
      return number(i, 0) != root ? code::bad_descriptor
             : number(i, 2) < 1   ? code::invalid
                                  : stored(put<std::uint8_t>(i, number(i, 1), '/'));
    case call_id::path_open:
      return open(i);
    case call_id::path_filestat_get:
      return stat_name(i);
    case call_id::fd_advise:
    case call_id::fd_datasync:
    case call_id::fd_sync:
      return is_open(number(i, 0)) ? code::success : code::bad_descriptor;
    case call_id::fd_allocate:
    case call_id::fd_filestat_set_size:
    case call_id::fd_filestat_set_times:
    case call_id::fd_pwrite:
      return is_open(number(i, 0)) ? code::read_only : code::bad_descriptor;
    case call_id::path_create_directory:
    case call_id::path_filestat_set_times:
    case call_id::path_link:
    case call_id::path_remove_directory:
    case call_id::path_rename:
    case call_id::path_symlink:
    case call_id::path_unlink_file:
      return code::read_only;
    case call_id::path_readlink: // there are no links
      return code::invalid;
    case call_id::sock_accept:
    case call_id::sock_recv:
    case call_id::sock_send:
    case call_id::sock_shutdown:
      return is_open(number(i, 0)) ? code::not_socket : code::bad_descriptor;
    case call_id::fd_fdstat_set_flags:
    case call_id::fd_fdstat_set_rights:
    case call_id::fd_readdir:
    case call_id::fd_renumber:
    case call_id::proc_raise:
    case call_id::proc_exit:
    case call_id::count:
      break;
    }
    return code::not_supported;
  }

  [[nodiscard]] static code put_sizes(instance &i, span<const string_view> all) noexcept {
    std::uint64_t size = 0;
    for (const string_view &t : all) {
      size += std::uint64_t{t.size()} + 1U;
    }
    if (size > std::numeric_limits<std::uint32_t>::max()) {
      return code::overflow;
    }
    return stored(put<std::uint32_t>(i, i.argument<std::uint32_t>(0), static_cast<std::uint32_t>(all.size())) &&
                  put<std::uint32_t>(i, i.argument<std::uint32_t>(1), static_cast<std::uint32_t>(size)));
  }
  /** @brief Writes each text with a zero after it, and where each is. */
  [[nodiscard]] static code put_texts(instance &i, span<const string_view> all) noexcept {
    std::uint64_t entry = i.argument<std::uint32_t>(0);
    std::uint64_t to = i.argument<std::uint32_t>(1);
    for (const string_view &t : all) {
      const std::uint64_t size = std::uint64_t{t.size()} + 1U;
      if (entry > std::numeric_limits<std::uint32_t>::max() || to > std::numeric_limits<std::uint32_t>::max() ||
          size > std::numeric_limits<std::uint32_t>::max()) {
        return code::fault;
      }
      const auto room = i.bytes(static_cast<std::uint32_t>(to), static_cast<std::uint32_t>(size));
      if (!room) {
        return code::fault;
      }
      room->first(t.size()).copy_from(t.as_bytes());
      (*room)[t.size()] = std::byte{0};
      if (!put<std::uint32_t>(i, static_cast<std::uint32_t>(entry), static_cast<std::uint32_t>(to))) {
        return code::fault;
      }
      entry += 4U;
      to += size;
    }
    return code::success;
  }

  [[nodiscard]] optional<code> random(instance &i) noexcept {
    const auto to = i.bytes(i.argument<std::uint32_t>(0), i.argument<std::uint32_t>(1));
    if (!to) {
      return code::fault;
    }
    return after(host_.random(*to));
  }
  /** @brief What an answer of the host is for the program. */
  [[nodiscard]] static optional<code> after(const result<void> &r) noexcept {
    if (r) {
      return code::success;
    }
    return r.error() == error::try_again ? optional<code>() : optional<code>(code::input_output);
  }

  /**
   * @brief Goes through the parts of memory that arguments 1 and 2 name, and calls @p move for each, which gives how
   * many bytes it has moved; with fewer than there are, that is all for now. The sum is for the address in argument @p
   * sum_at.
   */
  template <typename F>
  [[nodiscard]] static optional<code> each_part(instance &i, std::size_t sum_at, F &&move) noexcept {
    const std::uint32_t list = i.argument<std::uint32_t>(1);
    const std::uint32_t count = i.argument<std::uint32_t>(2);
    if (count > most_parts) {
      return code::invalid;
    }
    if (!i.bytes(list, count * 8U)) {
      return code::fault;
    }
    std::uint32_t sum = 0;
    for (std::uint32_t n = 0; n < count; ++n) {
      const auto address = get<std::uint32_t>(i, list + n * 8U);
      const auto size = get<std::uint32_t>(i, list + n * 8U + 4U);
      const auto part = i.bytes(address.value_or(0), size.value_or(0));
      if (!address || !size || !part) {
        return code::fault;
      }
      if (part->empty()) {
        continue;
      }
      if (*size > std::numeric_limits<std::uint32_t>::max() - sum) {
        return code::invalid;
      }
      const result<std::size_t> moved = move(*part);
      if (!moved && sum == 0) {
        return after(reloco::unexpected(moved.error()));
      }
      const std::size_t good = moved ? std::min(*moved, part->size()) : 0U;
      sum += static_cast<std::uint32_t>(good);
      if (good < part->size()) {
        break;
      }
    }
    return stored(put<std::uint32_t>(i, i.argument<std::uint32_t>(sum_at), sum));
  }
  [[nodiscard]] optional<code> write(instance &i) noexcept {
    const unsigned stream = i.argument<std::uint32_t>(0);
    Host &host = host_;
    return each_part(i, 3, [&host, stream](span<std::byte> part) noexcept -> result<std::size_t> {
      return host.write(stream, span<const std::byte>(part));
    });
  }
  [[nodiscard]] optional<code> read_stream(instance &i) noexcept {
    Host &host = host_;
    return each_part(i, 3, [&host](span<std::byte> part) noexcept -> result<std::size_t> { return host.read(part); });
  }
  /** @brief From @p where, or from where the file is, which then moves. */
  [[nodiscard]] optional<code> read_file(instance &i, optional<std::uint64_t> where) noexcept {
    const auto slot = slot_of(files_, i.argument<std::uint32_t>(0));
    if (!slot) {
      return i.argument<std::uint32_t>(0) == root ? code::is_directory : code::bad_descriptor;
    }
    const span<const std::byte> all = given_.files[slot->file].bytes;
    std::uint64_t at = where.value_or(slot->at);
    const auto c = each_part(i, where ? 4 : 3, [all, &at](span<std::byte> part) noexcept -> result<std::size_t> {
      const std::size_t from = at < all.size() ? static_cast<std::size_t>(at) : all.size();
      const std::size_t n = std::min(part.size(), all.size() - from);
      part.first(n).copy_from(all.subspan(from, n));
      at += n;
      return n;
    });
    if (!where && c == code::success) {
      slot->at = at;
    }
    return c;
  }

  [[nodiscard]] code seek(instance &i) noexcept {
    const auto slot = slot_of(files_, i.argument<std::uint32_t>(0));
    if (!slot) {
      return i.argument<std::uint32_t>(0) < root ? code::no_seek : code::bad_descriptor;
    }
    const std::uint64_t by = i.argument<std::uint64_t>(1);
    const std::uint32_t from = i.argument<std::uint32_t>(2);
    if (from > 2) {
      return code::invalid;
    }
    const std::uint64_t base = from == 0 ? 0U : from == 1 ? slot->at : given_.files[slot->file].bytes.size();
    const std::uint64_t to = base + by; // as signed numbers, which base is not negative as
    const bool back = by >> 63U != 0;
    if (to >> 63U != 0 || (back ? to > base : to < base)) {
      return code::invalid;
    }
    if (!put<std::uint64_t>(i, i.argument<std::uint32_t>(3), to)) {
      return code::fault;
    }
    slot->at = to;
    return code::success;
  }
  [[nodiscard]] code tell(instance &i) noexcept {
    const auto slot = slot_of(files_, i.argument<std::uint32_t>(0));
    if (!slot) {
      return i.argument<std::uint32_t>(0) < root ? code::no_seek : code::bad_descriptor;
    }
    return stored(put<std::uint64_t>(i, i.argument<std::uint32_t>(1), slot->at));
  }

  // ---- Files

  using open_files = array<optional<open_file>, Files>;
  [[nodiscard]] static optional<open_file &> slot_of(open_files &all RELOCO_LIFETIMEBOUND,
                                                     std::uint32_t descriptor) noexcept {
    if (descriptor < first_file || descriptor - first_file >= Files || !all[descriptor - first_file]) {
      return nullopt;
    }
    return *all[descriptor - first_file];
  }
  [[nodiscard]] bool is_open(std::uint32_t descriptor) const noexcept {
    return descriptor <= root || (descriptor - first_file < Files && files_[descriptor - first_file].has_value());
  }
  /** @brief The streams stay open, and so does the directory: nothing would be gained. */
  [[nodiscard]] code close(std::uint32_t descriptor) noexcept {
    if (!is_open(descriptor)) {
      return code::bad_descriptor;
    }
    if (descriptor >= first_file) {
      files_[descriptor - first_file] = nullopt;
    }
    return code::success;
  }
  [[nodiscard]] place find(string_view name) const noexcept {
    detail::name_parts parts(name);
    for (string_view part = parts.next(); !part.empty(); part = parts.next()) {
      if (part == string_view("..")) {
        return {place::kind::outside};
      }
    }
    place found;
    for (std::size_t f = 0; f < given_.files.size(); ++f) {
      detail::name_parts wanted(name);
      detail::name_parts has(given_.files[f].name);
      string_view w = wanted.next();
      string_view h = has.next();
      while (!w.empty() && w == h) {
        w = wanted.next();
        h = has.next();
      }
      if (w.empty() && h.empty()) {
        return {place::kind::file, f};
      }
      if (w.empty()) {
        found.is = place::kind::directory;
      }
    }
    detail::name_parts all(name);
    if (all.next().empty()) { // the root, also if there are no files
      found.is = place::kind::directory;
    }
    return found;
  }
  /** @brief What the name at argument @p at leads to, for a call whose first argument is the directory. */
  [[nodiscard]] expected<place, code> named(instance &i, std::size_t at) const noexcept {
    if (i.argument<std::uint32_t>(0) != root) {
      return reloco::unexpected(is_open(i.argument<std::uint32_t>(0)) ? code::not_directory : code::bad_descriptor);
    }
    const auto name = i.bytes(i.argument<std::uint32_t>(at), i.argument<std::uint32_t>(at + 1U));
    if (!name) {
      return reloco::unexpected(code::fault);
    }
    const place p = find(span<const std::byte>(*name).as_chars());
    if (p.is == place::kind::outside) {
      return reloco::unexpected(code::not_capable);
    }
    if (p.is == place::kind::nowhere) {
      return reloco::unexpected(code::no_entry);
    }
    return p;
  }

  [[nodiscard]] code open(instance &i) noexcept {
    enum : std::uint32_t { create = 1, directory = 2, truncate = 8 };
    const std::uint32_t how = i.argument<std::uint32_t>(4);
    const auto p = named(i, 2);
    if (!p) {
      return p.error() == code::no_entry && (how & create) != 0 ? code::read_only : p.error();
    }
    if (p->is == place::kind::directory) {
      return code::not_supported;
    }
    if ((how & directory) != 0) {
      return code::not_directory;
    }
    if ((how & truncate) != 0 || (i.argument<std::uint64_t>(5) & may_write) != 0) {
      return code::read_only;
    }
    for (std::uint32_t n = 0; n < Files; ++n) {
      if (!files_[n]) {
        if (!put<std::uint32_t>(i, i.argument<std::uint32_t>(8), first_file + n)) {
          return code::fault;
        }
        files_[n] = open_file{p->file, 0};
        return code::success;
      }
    }
    return code::too_many_files;
  }
  /** @brief `fd_fdstat_get`: what a descriptor is, and what it is good for. */
  [[nodiscard]] code describe(instance &i) noexcept {
    const std::uint32_t descriptor = i.argument<std::uint32_t>(0);
    const std::uint32_t to = i.argument<std::uint32_t>(1);
    if (!is_open(descriptor)) {
      return code::bad_descriptor;
    }
    if (!clear(i, to, 24)) {
      return code::fault;
    }
    const detail::file_type type = descriptor >= first_file ? detail::file_type::regular
                                   : descriptor == root     ? detail::file_type::directory
                                                            : stream_type();
    const std::uint64_t rights = descriptor == 0      ? may_read & ~std::uint64_t{(1U << 2U) | (1U << 5U)}
                                 : descriptor < root  ? may_write
                                 : descriptor == root ? may_open
                                                      : may_read;
    return stored(put<std::uint8_t>(i, to, static_cast<std::uint8_t>(type)) && put<std::uint64_t>(i, to + 8U, rights) &&
                  put<std::uint64_t>(i, to + 16U, descriptor == root ? may_read : 0U));
  }
  [[nodiscard]] detail::file_type stream_type() const noexcept {
    return given_.terminal ? detail::file_type::terminal : detail::file_type::unknown;
  }
  [[nodiscard]] static code put_stat(instance &i, std::uint32_t to, detail::file_type type, std::uint64_t number,
                                     std::uint64_t size) noexcept {
    return stored(clear(i, to, 64) && put<std::uint64_t>(i, to + 8U, number) &&
                  put<std::uint8_t>(i, to + 16U, static_cast<std::uint8_t>(type)) &&
                  put<std::uint64_t>(i, to + 24U, 1) && put<std::uint64_t>(i, to + 32U, size));
  }
  [[nodiscard]] code stat_file(instance &i, std::uint32_t to, std::size_t file) const noexcept {
    return put_stat(i, to, detail::file_type::regular, std::uint64_t{first_file} + file,
                    given_.files[file].bytes.size());
  }
  [[nodiscard]] code stat_open(instance &i) noexcept {
    const std::uint32_t descriptor = i.argument<std::uint32_t>(0);
    const std::uint32_t to = i.argument<std::uint32_t>(1);
    if (!is_open(descriptor)) {
      return code::bad_descriptor;
    }
    if (const auto slot = slot_of(files_, descriptor)) {
      return stat_file(i, to, slot->file);
    }
    return put_stat(i, to, descriptor == root ? detail::file_type::directory : stream_type(), descriptor, 0);
  }
  [[nodiscard]] code stat_name(instance &i) noexcept {
    const auto p = named(i, 2);
    if (!p) {
      return p.error();
    }
    const std::uint32_t to = i.argument<std::uint32_t>(4);
    return p->is == place::kind::file ? stat_file(i, to, p->file)
                                      : put_stat(i, to, detail::file_type::directory, root, 0);
  }

  // ---- Sleeping

  struct subscription {
    enum : std::uint8_t { clock = 0, read = 1, write = 2 };
    std::uint64_t user{0};
    std::uint8_t what{0};
    std::uint32_t id{0}; // of the clock, or the descriptor
    std::uint64_t timeout{0};
    bool absolute{false};
  };
  [[nodiscard]] static optional<subscription> read_subscription(instance &i, std::uint32_t at) noexcept {
    if (!i.bytes(at, 48)) {
      return nullopt;
    }
    subscription s;
    s.user = get<std::uint64_t>(i, at).value_or(0);
    s.what = get<std::uint8_t>(i, at + 8U).value_or(0);
    s.id = get<std::uint32_t>(i, at + 16U).value_or(0);
    s.timeout = get<std::uint64_t>(i, at + 24U).value_or(0);
    s.absolute = (get<std::uint16_t>(i, at + 40U).value_or(0) & 1U) != 0;
    return s;
  }
  /** @brief How many nanoseconds until @p s is over, and so 0 for a stream or a file: to read may wait yet. */
  [[nodiscard]] std::uint64_t left(const subscription &s, std::uint64_t slept) noexcept {
    if (s.what != subscription::clock) {
      return 0;
    }
    const std::uint64_t since = s.absolute ? host_.now(static_cast<clock>(s.id)) : slept;
    return s.timeout > since ? s.timeout - since : 0U;
  }
  /** @brief Waits until one of several things happens. */
  [[nodiscard]] optional<code> poll(instance &i) noexcept {
    const std::uint32_t in = i.argument<std::uint32_t>(0);
    const std::uint32_t out = i.argument<std::uint32_t>(1);
    const std::uint32_t count = i.argument<std::uint32_t>(2);
    if (count == 0 || count > most_subscriptions) {
      return code::invalid;
    }
    if (!i.bytes(in, count * 48U) || !i.bytes(out, count * 32U)) {
      return code::fault;
    }
    const std::uint64_t now = host_.now(clock::monotonic);
    if (!sleeps_since_) {
      sleeps_since_ = now;
    }
    const std::uint64_t slept = now > *sleeps_since_ ? now - *sleeps_since_ : 0U;
    std::uint64_t least = std::numeric_limits<std::uint64_t>::max();
    for (std::uint32_t n = 0; n < count; ++n) {
      const auto s = read_subscription(i, in + n * 48U);
      if (!s || s->what > subscription::write || (s->what == subscription::clock && s->id > 1)) {
        return code::invalid;
      }
      least = std::min(least, left(*s, slept));
    }
    if (least != 0) {
      delay_ = duration::from_nanos(least);
      return nullopt;
    }
    std::uint32_t events = 0;
    for (std::uint32_t n = 0; n < count; ++n) {
      const auto s = read_subscription(i, in + n * 48U); // events may lie over what was read, which is its own fault
      if (!s || (s->what == subscription::clock && s->id > 1) || left(*s, slept) != 0) {
        continue;
      }
      const std::uint32_t to = out + events * 32U;
      const code wrong = s->what == subscription::clock || is_open(s->id) ? code::success : code::bad_descriptor;
      if (!clear(i, to, 32) || !put<std::uint64_t>(i, to, s->user) ||
          !put<std::uint16_t>(i, to + 8U, static_cast<std::uint16_t>(wrong)) ||
          !put<std::uint8_t>(i, to + 10U, s->what) ||
          !put<std::uint64_t>(i, to + 16U, s->what == subscription::clock ? 0U : 1U)) {
        return code::fault;
      }
      ++events;
    }
    return stored(put<std::uint32_t>(i, i.argument<std::uint32_t>(3), events));
  }

  Host &host_;
  settings given_;
  open_files files_{};
  optional<std::uint64_t> sleeps_since_{}; // on the monotonic clock
  optional<duration> delay_{};
  optional<std::uint32_t> exit_code_{};
};

} // namespace reloco::wasm::wasi
