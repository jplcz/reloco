// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file sftp.hpp
 * @brief SFTP, the files of another machine over SSH: the client's side of its version 3, which is what OpenSSH and
 * nearly all others have. Without I/O or allocation; `io/sftp.hpp` runs it on an SSH connection (`ssh_client.hpp`).
 *
 * @code
 * sftp::client files(in_room, out_room);                        // 34 KiB each for the fastest transfers; 4 KiB will do
 * auto ok = files.start();
 * const sftp::open ask{"/etc/motd", sftp::open_flags::read};
 * auto id = files.send(ask);                                    // any number of requests may be on the way
 * for (;;) {
 *   while (!files.output().empty()) files.sent(send(files.output()));        // by ssh_client::write
 *   auto reply = files.next();                                  // result<optional<sftp::reply>>
 *   if (!reply) return reply.error();
 *   if (!reply->has_value()) { data = receive(); ... files.accept(data) ... continue; }
 *   if ((*reply)->id == *id) { auto file = ask.answer_of(**reply); ... }          // result<sftp::handle>
 * }
 * @endcode
 *
 * Each request is a class with what it needs, and `answer`, what comes of it:
 *
 * | Request | Answer |
 * |---|---|
 * | `open`, `open_directory` | `handle` |
 * | `read` | How many bytes came, 0 at the end of the file |
 * | `read_directory` | `entries`, none at the end |
 * | `stat`, `stat_handle` | `attributes` |
 * | `real_path`, `read_link` | A path, `string_view` |
 * | `write`, `close`, `sync`, `set_attributes`, `remove`, `rename`, `make_directory`, `remove_directory`, `make_link` |
 * |
 *
 * - An answer that is a view, and a `reply`, are good until the next call of `next` or `accept`.
 * - What a request refers to, such as the room of a `read`, has to stay until its answer was read.
 * - Errors of the server are `not_found`, `permission_denied`, `unsupported_operation`, and `io_error` for all that it
 *   does not explain, such as a file that exists already; `reply::message` may have words for it.
 * - `read` gives less than was asked for if `in_room` is smaller, and `write` takes `client::max_write` bytes at most.
 *   One after the other they wait for the way there and back each time: for speed have several on the way.
 * - Paths are bytes in whatever encoding the server has. A relative one begins at the user's home.
 */

#include "array.hpp"
#include "byte_cursor.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::sftp {

enum class open_flags : std::uint32_t {
  read = 1,
  write = 2,
  append = 4,
  create = 8,           ///< If it does not exist.
  truncate = 16,        ///< Forget what is in it; with `create`.
  exclusive = 32,       ///< Fail if it exists; with `create`.
  replace = 2 | 8 | 16, ///< To write a file from its beginning, new or not.
};
[[nodiscard]] constexpr open_flags operator|(open_flags a, open_flags b) noexcept {
  return static_cast<open_flags>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}

/** @brief What the server calls an open file. */
class handle {
public:
  static constexpr std::size_t max_size = 256;
  handle() noexcept = default;
  /** @brief `message_too_large` for more than the protocol allows. */
  [[nodiscard]] static result<handle> from_bytes(span<const std::byte> b) noexcept {
    handle h;
    if (b.size() > max_size) {
      return reloco::unexpected(error::message_too_large);
    }
    h.name_.as_span().first(b.size()).copy_from(b);
    h.size_ = b.size();
    return h;
  }
  [[nodiscard]] span<const std::byte> bytes() const noexcept RELOCO_LIFETIMEBOUND {
    return name_.as_span().first(size_);
  }

private:
  array<std::byte, max_size> name_{};
  std::size_t size_{0};
};

/** @brief What is known of a file; or what to set, of which nothing else is changed. Times are in seconds from 1970. */
struct attributes {
  optional<std::uint64_t> size{};
  optional<std::uint32_t> user{}; ///< Only together with `group`.
  optional<std::uint32_t> group{};
  optional<std::uint32_t> mode{};     ///< As that of POSIX: the kind of file and the permissions.
  optional<std::uint32_t> accessed{}; ///< Only together with `modified`.
  optional<std::uint32_t> modified{};

  [[nodiscard]] bool is_directory() const noexcept { return is(0040000); }
  [[nodiscard]] bool is_file() const noexcept { return is(0100000); }
  [[nodiscard]] bool is_link() const noexcept { return is(0120000); }

private:
  [[nodiscard]] bool is(std::uint32_t kind) const noexcept { return mode.has_value() && (*mode & 0170000U) == kind; }
};

/** @brief What a server can do. */
struct abilities {
  bool replaces{false};      ///< `rename::replace`.
  bool syncs{false};         ///< `sync`.
  std::uint32_t max_read{0}; ///< What fits into the client's room.
};

namespace detail {

enum message : std::uint8_t {
  msg_init = 1,
  msg_version = 2,
  msg_open = 3,
  msg_close = 4,
  msg_read = 5,
  msg_write = 6,
  msg_lstat = 7,
  msg_fstat = 8,
  msg_setstat = 9,
  msg_opendir = 11,
  msg_readdir = 12,
  msg_remove = 13,
  msg_mkdir = 14,
  msg_rmdir = 15,
  msg_realpath = 16,
  msg_stat = 17,
  msg_rename = 18,
  msg_readlink = 19,
  msg_symlink = 20,
  msg_status = 101,
  msg_handle = 102,
  msg_data = 103,
  msg_name = 104,
  msg_attributes = 105,
  msg_extended = 200,
};
inline constexpr string_view rename_name = "posix-rename@openssh.com";
inline constexpr string_view sync_name = "fsync@openssh.com";

/** @brief Writes the parts of a message; remembers whether one had no room. */
class RELOCO_POINTER writer {
public:
  explicit writer(span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept : out_(room) {}
  void byte(std::uint8_t v) noexcept { ok_ = ok_ && out_.try_write_u8(v).has_value(); }
  void number(std::uint32_t v) noexcept { ok_ = ok_ && out_.try_write_be(v).has_value(); }
  void large(std::uint64_t v) noexcept { ok_ = ok_ && out_.try_write_be(v).has_value(); }
  void bytes(span<const std::byte> v) noexcept {
    number(static_cast<std::uint32_t>(v.size()));
    ok_ = ok_ && out_.try_write_bytes(v).has_value();
  }
  void text(string_view v) noexcept { bytes(v.as_bytes()); }
  void all_of(const attributes &a) noexcept {
    const bool owner = a.user.has_value() && a.group.has_value();
    const bool times = a.accessed.has_value() && a.modified.has_value();
    number((a.size.has_value() ? 1U : 0U) | (owner ? 2U : 0U) | (a.mode.has_value() ? 4U : 0U) | (times ? 8U : 0U));
    if (a.size.has_value()) {
      large(*a.size);
    }
    if (owner) {
      number(*a.user);
      number(*a.group);
    }
    if (a.mode.has_value()) {
      number(*a.mode);
    }
    if (times) {
      number(*a.accessed);
      number(*a.modified);
    }
  }
  [[nodiscard]] std::size_t size() const noexcept { return out_.position(); }
  [[nodiscard]] bool ok() const noexcept { return ok_; }

private:
  byte_writer out_;
  bool ok_{true};
};

[[nodiscard]] inline result<span<const std::byte>> read_bytes(byte_reader &in) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const std::uint32_t size, in.try_read_be<std::uint32_t>());
  return in.try_read_bytes(size);
}
[[nodiscard]] inline result<string_view> read_text(byte_reader &in) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const auto bytes, read_bytes(in));
  return string_view::from_bytes(bytes);
}
[[nodiscard]] inline result<void> read_attributes(byte_reader &in, attributes &a) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const std::uint32_t flags, in.try_read_be<std::uint32_t>());
  if ((flags & 1U) != 0) {
    RELOCO_ASSIGN_OR_RETURN(a.size, in.try_read_be<std::uint64_t>());
  }
  if ((flags & 2U) != 0) {
    RELOCO_ASSIGN_OR_RETURN(a.user, in.try_read_be<std::uint32_t>());
    RELOCO_ASSIGN_OR_RETURN(a.group, in.try_read_be<std::uint32_t>());
  }
  if ((flags & 4U) != 0) {
    RELOCO_ASSIGN_OR_RETURN(a.mode, in.try_read_be<std::uint32_t>());
  }
  if ((flags & 8U) != 0) {
    RELOCO_ASSIGN_OR_RETURN(a.accessed, in.try_read_be<std::uint32_t>());
    RELOCO_ASSIGN_OR_RETURN(a.modified, in.try_read_be<std::uint32_t>());
  }
  if ((flags & 0x80000000U) != 0) {
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t pairs, in.try_read_be<std::uint32_t>());
    for (std::uint32_t i = 0; i < pairs; ++i) { // ends with the message, if not before
      RELOCO_RETURN_IF_ERROR(read_bytes(in));
      RELOCO_RETURN_IF_ERROR(read_bytes(in));
    }
  }
  return {};
}

} // namespace detail

/** @brief An answer of the server, whichever it is: the request's `answer_of` knows what is in it. */
struct RELOCO_POINTER reply {
  std::uint32_t id{0};
  std::uint8_t type{0};
  span<const std::byte> body{};

  /** @brief How it went, for a request that has no other answer. `out_of_range`: that was the end of the file. */
  [[nodiscard]] result<void> status() const noexcept {
    byte_reader in(body);
    const auto code = in.try_read_be<std::uint32_t>();
    if (type != detail::msg_status || !code) {
      return reloco::unexpected(error::bad_message);
    }
    switch (*code) {
    case 0:
      return {};
    case 1:
      return reloco::unexpected(error::out_of_range);
    case 2:
      return reloco::unexpected(error::not_found);
    case 3:
      return reloco::unexpected(error::permission_denied);
    case 5:
      return reloco::unexpected(error::bad_message);
    case 8:
      return reloco::unexpected(error::unsupported_operation);
    default:
      return reloco::unexpected(error::io_error);
    }
  }
  /** @brief What the server says about that, if it does. */
  [[nodiscard]] string_view message() const noexcept {
    byte_reader in(body);
    if (type != detail::msg_status || !in.try_skip(4)) {
      return {};
    }
    const auto text = detail::read_text(in);
    return text ? *text : string_view();
  }
  /** @brief What to read an answer of the kind @p wanted from. */
  [[nodiscard]] result<byte_reader> as(std::uint8_t wanted) const noexcept {
    if (type == wanted) {
      return byte_reader(body);
    }
    const auto s = status();
    return reloco::unexpected(s ? error::bad_message : s.error());
  }
};

struct RELOCO_POINTER entry {
  string_view name{}; ///< In its directory; "." and ".." are there too.
  string_view line{}; ///< As `ls -l` shows it.
  attributes what{};
};
/** @brief Some of what is in a directory: `next` until there is nothing. */
class RELOCO_POINTER entries {
public:
  entries() noexcept = default;
  entries(byte_reader in RELOCO_LIFETIMEBOUND, std::uint32_t count) noexcept : in_(in), left_(count) {}
  /** @brief Whether this is the end of the directory. */
  [[nodiscard]] bool empty() const noexcept { return left_ == 0; }
  /** @brief The next one, or nothing. */
  [[nodiscard]] result<optional<entry>> next() noexcept {
    result<optional<entry>> next{optional<entry>()};
    if (left_ != 0) {
      --left_;
      if (const auto ok = read(next->emplace()); !ok) {
        next = reloco::unexpected(ok.error());
      }
    }
    return next;
  }

private:
  [[nodiscard]] result<void> read(entry &e) noexcept {
    RELOCO_ASSIGN_OR_RETURN(e.name, detail::read_text(in_));
    RELOCO_ASSIGN_OR_RETURN(e.line, detail::read_text(in_));
    return detail::read_attributes(in_, e.what);
  }

  byte_reader in_{span<const std::byte>()};
  std::uint32_t left_{0};
};

namespace detail {

/** @brief For requests whose answer is only how it went. */
struct no_answer {
  using answer = void;
  [[nodiscard]] static result<void> answer_of(const reply &r) noexcept { return r.status(); }
};
struct handle_answer {
  using answer = handle;
  [[nodiscard]] static result<handle> answer_of(const reply &r) noexcept {
    RELOCO_ASSIGN_OR_RETURN(byte_reader in, r.as(msg_handle));
    RELOCO_ASSIGN_OR_RETURN(const auto name, read_bytes(in));
    return handle::from_bytes(name);
  }
};
struct attributes_answer {
  using answer = attributes;
  [[nodiscard]] static result<attributes> answer_of(const reply &r) noexcept {
    RELOCO_ASSIGN_OR_RETURN(byte_reader in, r.as(msg_attributes));
    attributes a;
    RELOCO_RETURN_IF_ERROR(read_attributes(in, a));
    return a;
  }
};
struct path_answer {
  using answer = string_view;
  [[nodiscard]] static result<string_view> answer_of(const reply &r) noexcept {
    RELOCO_ASSIGN_OR_RETURN(byte_reader in, r.as(msg_name));
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t count, in.try_read_be<std::uint32_t>());
    if (count != 1) {
      return reloco::unexpected(error::bad_message);
    }
    return read_text(in);
  }
};

} // namespace detail

// The requests. `put` gives their kind and writes what follows the number; `answer_of` reads the answer.

struct RELOCO_POINTER open : detail::handle_answer {
  explicit open(string_view which RELOCO_LIFETIMEBOUND, open_flags f = open_flags::read,
                std::uint32_t mode_of_new = 0644) noexcept
      : path(which), flags(f), mode(mode_of_new) {}
  string_view path;
  open_flags flags;
  std::uint32_t mode;
  [[nodiscard]] result<std::uint8_t> put(detail::writer &w, const abilities &) const noexcept {
    attributes a;
    a.mode = mode;
    w.text(path);
    w.number(static_cast<std::uint32_t>(flags));
    w.all_of(a);
    return std::uint8_t{detail::msg_open};
  }
};
struct RELOCO_POINTER open_directory : detail::handle_answer {
  explicit open_directory(string_view which RELOCO_LIFETIMEBOUND) noexcept : path(which) {}
  string_view path;
  [[nodiscard]] result<std::uint8_t> put(detail::writer &w, const abilities &) const noexcept {
    w.text(path);
    return std::uint8_t{detail::msg_opendir};
  }
};
struct RELOCO_POINTER close : detail::no_answer {
  explicit close(const handle &h RELOCO_LIFETIMEBOUND) noexcept : file(h.bytes()) {}
  span<const std::byte> file;
  [[nodiscard]] result<std::uint8_t> put(detail::writer &w, const abilities &) const noexcept {
    w.bytes(file);
    return std::uint8_t{detail::msg_close};
  }
};
/** @brief Has the server write to its disk what it was sent. Not all can: `unsupported_operation`. */
struct RELOCO_POINTER sync : detail::no_answer {
  explicit sync(const handle &h RELOCO_LIFETIMEBOUND) noexcept : file(h.bytes()) {}
  span<const std::byte> file;
  [[nodiscard]] result<std::uint8_t> put(detail::writer &w, const abilities &can) const noexcept {
    if (!can.syncs) {
      return reloco::unexpected(error::unsupported_operation);
    }
    w.text(detail::sync_name);
    w.bytes(file);
    return std::uint8_t{detail::msg_extended};
  }
};
/** @brief Reads what is at @p offset into @p to. */
struct RELOCO_POINTER read {
  using answer = std::size_t;
  read(const handle &h RELOCO_LIFETIMEBOUND, std::uint64_t offset, span<std::byte> to RELOCO_LIFETIMEBOUND) noexcept
      : file(h.bytes()), at(offset), room(to) {}
  span<const std::byte> file;
  std::uint64_t at;
  span<std::byte> room;
  [[nodiscard]] result<std::uint8_t> put(detail::writer &w, const abilities &can) const noexcept {
    w.bytes(file);
    w.large(at);
    w.number(static_cast<std::uint32_t>(std::min<std::size_t>(room.size(), can.max_read)));
    return std::uint8_t{detail::msg_read};
  }
  [[nodiscard]] result<std::size_t> answer_of(const reply &r) const noexcept {
    auto in = r.as(detail::msg_data);
    if (!in) {
      return in.error() == error::out_of_range ? result<std::size_t>(std::size_t{0}) : reloco::unexpected(in.error());
    }
    RELOCO_ASSIGN_OR_RETURN(const auto data, detail::read_bytes(*in));
    if (data.empty() != room.empty() || data.size() > room.size()) {
      return reloco::unexpected(error::bad_message);
    }
    room.first(data.size()).copy_from(data);
    return data.size();
  }
};
/** @brief Writes @p data at @p offset. */
struct RELOCO_POINTER write : detail::no_answer {
  write(const handle &h RELOCO_LIFETIMEBOUND, std::uint64_t offset,
        span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept
      : file(h.bytes()), at(offset), data(bytes) {}
  span<const std::byte> file;
  std::uint64_t at;
  span<const std::byte> data;
  [[nodiscard]] result<std::uint8_t> put(detail::writer &w, const abilities &) const noexcept {
    w.bytes(file);
    w.large(at);
    w.bytes(data);
    return std::uint8_t{detail::msg_write};
  }
};
struct RELOCO_POINTER read_directory {
  using answer = entries;
  explicit read_directory(const handle &h RELOCO_LIFETIMEBOUND) noexcept : file(h.bytes()) {}
  span<const std::byte> file;
  [[nodiscard]] result<std::uint8_t> put(detail::writer &w, const abilities &) const noexcept {
    w.bytes(file);
    return std::uint8_t{detail::msg_readdir};
  }
  [[nodiscard]] static result<entries> answer_of(const reply &r) noexcept {
    auto in = r.as(detail::msg_name);
    if (!in) {
      return in.error() == error::out_of_range ? result<entries>(entries()) : reloco::unexpected(in.error());
    }
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t count, in->try_read_be<std::uint32_t>());
    return entries(*in, count);
  }
};
struct RELOCO_POINTER stat : detail::attributes_answer {
  /** @brief Of a link itself with @p follow false, or else of what it leads to. */
  explicit stat(string_view which RELOCO_LIFETIMEBOUND, bool follow = true) noexcept : path(which), follows(follow) {}
  string_view path;
  bool follows;
  [[nodiscard]] result<std::uint8_t> put(detail::writer &w, const abilities &) const noexcept {
    w.text(path);
    return static_cast<std::uint8_t>(follows ? detail::msg_stat : detail::msg_lstat);
  }
};
struct RELOCO_POINTER stat_handle : detail::attributes_answer {
  explicit stat_handle(const handle &h RELOCO_LIFETIMEBOUND) noexcept : file(h.bytes()) {}
  span<const std::byte> file;
  [[nodiscard]] result<std::uint8_t> put(detail::writer &w, const abilities &) const noexcept {
    w.bytes(file);
    return std::uint8_t{detail::msg_fstat};
  }
};
struct RELOCO_POINTER set_attributes : detail::no_answer {
  set_attributes(string_view which RELOCO_LIFETIMEBOUND, const attributes &to) noexcept : path(which), what(to) {}
  string_view path;
  attributes what;
  [[nodiscard]] result<std::uint8_t> put(detail::writer &w, const abilities &) const noexcept {
    w.text(path);
    w.all_of(what);
    return std::uint8_t{detail::msg_setstat};
  }
};
/** @brief Removes a file. */
struct RELOCO_POINTER remove : detail::no_answer {
  explicit remove(string_view which RELOCO_LIFETIMEBOUND) noexcept : path(which) {}
  string_view path;
  [[nodiscard]] result<std::uint8_t> put(detail::writer &w, const abilities &) const noexcept {
    w.text(path);
    return std::uint8_t{detail::msg_remove};
  }
};
/** @brief Gives a file another name. A file that has it already is only replaced if @p over says so, which not all
 * servers can do: `unsupported_operation`. */
struct RELOCO_POINTER rename : detail::no_answer {
  rename(string_view which RELOCO_LIFETIMEBOUND, string_view name RELOCO_LIFETIMEBOUND, bool over = false) noexcept
      : from(which), to(name), replace(over) {}
  string_view from;
  string_view to;
  bool replace;
  [[nodiscard]] result<std::uint8_t> put(detail::writer &w, const abilities &can) const noexcept {
    if (replace && !can.replaces) {
      return reloco::unexpected(error::unsupported_operation);
    }
    if (replace) {
      w.text(detail::rename_name);
    }
    w.text(from);
    w.text(to);
    return static_cast<std::uint8_t>(replace ? detail::msg_extended : detail::msg_rename);
  }
};
struct RELOCO_POINTER make_directory : detail::no_answer {
  explicit make_directory(string_view which RELOCO_LIFETIMEBOUND, std::uint32_t mode_of_new = 0755) noexcept
      : path(which), mode(mode_of_new) {}
  string_view path;
  std::uint32_t mode;
  [[nodiscard]] result<std::uint8_t> put(detail::writer &w, const abilities &) const noexcept {
    attributes a;
    a.mode = mode;
    w.text(path);
    w.all_of(a);
    return std::uint8_t{detail::msg_mkdir};
  }
};
/** @brief Removes a directory, which has to be empty. */
struct RELOCO_POINTER remove_directory : detail::no_answer {
  explicit remove_directory(string_view which RELOCO_LIFETIMEBOUND) noexcept : path(which) {}
  string_view path;
  [[nodiscard]] result<std::uint8_t> put(detail::writer &w, const abilities &) const noexcept {
    w.text(path);
    return std::uint8_t{detail::msg_rmdir};
  }
};
/** @brief The whole path, without links and "..": that of "." is the user's home. */
struct RELOCO_POINTER real_path : detail::path_answer {
  explicit real_path(string_view which RELOCO_LIFETIMEBOUND) noexcept : path(which) {}
  string_view path;
  [[nodiscard]] result<std::uint8_t> put(detail::writer &w, const abilities &) const noexcept {
    w.text(path);
    return std::uint8_t{detail::msg_realpath};
  }
};
/** @brief Where a link leads. */
struct RELOCO_POINTER read_link : detail::path_answer {
  explicit read_link(string_view which RELOCO_LIFETIMEBOUND) noexcept : path(which) {}
  string_view path;
  [[nodiscard]] result<std::uint8_t> put(detail::writer &w, const abilities &) const noexcept {
    w.text(path);
    return std::uint8_t{detail::msg_readlink};
  }
};
/** @brief Makes the link @p path, which leads to @p target. */
struct RELOCO_POINTER make_link : detail::no_answer {
  make_link(string_view which RELOCO_LIFETIMEBOUND, string_view leads_to RELOCO_LIFETIMEBOUND) noexcept
      : path(which), target(leads_to) {}
  string_view path;
  string_view target;
  [[nodiscard]] result<std::uint8_t> put(detail::writer &w, const abilities &) const noexcept {
    w.text(target); // OpenSSH has them the other way round than the standard, and all others follow it
    w.text(path);
    return std::uint8_t{detail::msg_symlink};
  }
};

/** @brief One session; see the file comment. */
class RELOCO_POINTER client {
public:
  static constexpr std::size_t min_room = 1024; /**< Of each room. */

  /** @brief A message of the server that is larger than @p in cannot be received. */
  client(span<std::byte> in RELOCO_LIFETIMEBOUND, span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept
      : in_(in), out_(out) {
    RELOCO_ASSERT(in.size() >= min_room && out.size() >= min_room, "sftp::client: too little room");
    can_.max_read = static_cast<std::uint32_t>(std::min(in.size() - around, max_data));
  }
  client(const client &) = delete;
  client &operator=(const client &) = delete;
  ~client() = default;

  /** @brief Begins, once; requests may follow after `is_ready`. */
  [[nodiscard]] result<void> start() noexcept {
    if (started_) {
      return reloco::unexpected(error::invalid_state);
    }
    started_ = true;
    detail::writer w(out_);
    w.number(5);
    w.byte(detail::msg_init);
    w.number(3);
    end_out_ = w.size();
    return {};
  }
  /** @brief Whether the server has answered that, and requests can be sent. */
  [[nodiscard]] bool is_ready() const noexcept { return ready_; }
  /** @brief What the server can do, once that is so. */
  [[nodiscard]] const abilities &can() const noexcept RELOCO_LIFETIMEBOUND { return can_; }
  /** @brief How much one `write` takes. */
  [[nodiscard]] std::size_t max_write() const noexcept { return std::min(out_.size() - around, max_data); }

  /** @brief Takes what came from the server; how much of it. Give the rest after the next `next`. */
  [[nodiscard]] std::size_t accept(span<const std::byte> data) noexcept {
    if (used_ != 0) {
      move(in_, used_, end_in_);
      end_in_ -= used_;
      used_ = 0;
    }
    const std::size_t n = std::min(data.size(), in_.size() - end_in_);
    in_.subspan(end_in_).first(n).copy_from(data.first(n));
    end_in_ += n;
    return n;
  }
  /** @brief The next answer, or nothing if more has to come. After an error nothing goes on: `bad_message`,
   * `message_too_large`, or `protocol_not_supported` for another version. */
  [[nodiscard]] result<optional<reply>> next() & noexcept RELOCO_LIFETIMEBOUND {
    for (;;) {
      const span<const std::byte> all = span<const std::byte>(in_).first(end_in_).subspan(used_);
      byte_reader head(all);
      const auto size = head.try_read_be<std::uint32_t>();
      if (!size) {
        return optional<reply>();
      }
      if (in_.size() < 4U || *size > in_.size() - 4U) {
        return reloco::unexpected(error::message_too_large);
      }
      if (*size < 5) {
        return reloco::unexpected(error::bad_message);
      }
      if (head.remaining() < *size) {
        return optional<reply>();
      }
      used_ += std::size_t{4} + *size;
      byte_reader in(all.subspan(4).first(*size));
      reply r;
      RELOCO_ASSIGN_OR_RETURN(r.type, in.try_read_u8());
      RELOCO_ASSIGN_OR_RETURN(r.id, in.try_read_be<std::uint32_t>());
      r.body = all.subspan(9).first(*size - 5U);
      if (ready_) {
        return optional<reply>(r);
      }
      if (r.type != detail::msg_version) {
        return reloco::unexpected(error::bad_message);
      }
      if (r.id != 3) {
        return reloco::unexpected(error::protocol_not_supported);
      }
      RELOCO_RETURN_IF_ERROR(read_abilities(can_, r.body));
      ready_ = true;
    }
  }

  /** @brief Sends a request: its number, which the answer has. `busy` if there is no room until more is sent, and
   * `message_too_large` if there never is. `invalid_state` before `is_ready`. */
  template <typename Request> [[nodiscard]] result<std::uint32_t> send(const Request &request) noexcept {
    if (!ready_) {
      return reloco::unexpected(error::invalid_state);
    }
    if (begin_out_ != 0) {
      move(out_, begin_out_, end_out_);
      end_out_ -= begin_out_;
      begin_out_ = 0;
    }
    const span<std::byte> room = out_.subspan(end_out_);
    if (room.size() < 9) {
      return reloco::unexpected(error::busy);
    }
    detail::writer w(room.subspan(9));
    RELOCO_ASSIGN_OR_RETURN(const std::uint8_t type, request.put(w, can_));
    if (!w.ok()) {
      return reloco::unexpected(end_out_ != 0 ? error::busy : error::message_too_large);
    }
    ++id_;
    detail::writer head(room.first(9));
    head.number(static_cast<std::uint32_t>(w.size() + 5U));
    head.byte(type);
    head.number(id_);
    end_out_ += w.size() + 9U;
    return id_;
  }
  /** @brief What is to be sent; tell `sent`. */
  [[nodiscard]] span<const std::byte> output() const noexcept RELOCO_LIFETIMEBOUND {
    return out_.subspan(begin_out_, end_out_ - begin_out_);
  }
  void sent(std::size_t count) noexcept {
    RELOCO_ASSERT(count <= end_out_ - begin_out_, "sftp::client: sent more than there was");
    begin_out_ += count;
    if (begin_out_ == end_out_) {
      begin_out_ = 0;
      end_out_ = 0;
    }
  }

private:
  static constexpr std::size_t max_data = 32768;                       // servers have to take that
  static constexpr std::size_t around = 9 + 4 + handle::max_size + 12; // of a write; a read has less

  static void move(span<std::byte> room, std::size_t from, std::size_t end) noexcept {
    const span<std::byte> rest = room.subspan(from).first(end - from);
    for (std::size_t i = 0; i < rest.size(); ++i) {
      room[i] = rest[i];
    }
  }
  [[nodiscard]] static result<void> read_abilities(abilities &can, span<const std::byte> pairs) noexcept {
    byte_reader in(pairs);
    while (!in.at_end()) {
      RELOCO_ASSIGN_OR_RETURN(const string_view name, detail::read_text(in));
      RELOCO_ASSIGN_OR_RETURN(const string_view version, detail::read_text(in));
      can.replaces = can.replaces || (name == detail::rename_name && version == "1");
      can.syncs = can.syncs || (name == detail::sync_name && version == "1");
    }
    return {};
  }

  span<std::byte> in_;
  span<std::byte> out_;
  std::size_t used_{0};
  std::size_t end_in_{0};
  std::size_t begin_out_{0};
  std::size_t end_out_{0};
  std::uint32_t id_{0};
  abilities can_{};
  bool started_{false};
  bool ready_{false};
};

} // namespace reloco::sftp
