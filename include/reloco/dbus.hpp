// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file dbus.hpp
 * @brief D-Bus, by which programs on a Linux desktop or device talk to each other and to systemd, NetworkManager, BlueZ
 * and the like: its messages, and the client's side of a connection to a bus, without I/O, allocation or libdbus.
 * `io/dbus.hpp` puts it on a socket.
 *
 * @code
 * dbus::client bus(in_room, out_room);                          // as large as the largest message; 8 KiB each
 * if (auto ok = bus.start(); !ok) return ok.error();
 * auto asked = bus.send(dbus::call("org.example.Lamp", "/lamp", "org.example.Lamp", "Set", "sb"), "kitchen", true);
 * for (;;) {
 *   while (!bus.output().empty()) bus.sent(send(bus.output()));
 *   auto m = bus.next();                                        // result<optional<dbus::message>>
 *   if (!m) return m.error();
 *   if (!m->has_value()) { bus.received(receive(bus.receive_room())); continue; }
 *   string_view room; bool on = false;
 *   if ((*m)->reply_serial == *asked) { ... }                   // what came of it
 *   else if ((*m)->is_signal("org.example.Lamp", "Changed") && (*m)->read(room, on)) { ... }
 * }
 *
 * dbus::reader all = m.body();                                  // a{sv}, as GetAll gives
 * auto list = all.list();
 * while (list && !list->at_end()) {
 *   auto entry = list->structure();
 *   ...                                                         // entry->text() is the key
 *   auto what = entry->variant();
 *   if (what && what->type() == 'u') { auto v = what->number<std::uint32_t>(); ... }
 * }
 * @endcode
 *
 * - A bus sends no signals before it was asked to: `bus.send(dbus::bus_call("AddMatch", "s"),
 *   "type='signal',interface='org.example.Lamp'")`. To offer something, ask for a name with
 *   `dbus::bus_call("RequestName", "su")` and answer calls with `dbus::reply_to`.
 * - A message is good until the next call of `next`.
 * - What is written has to be what the signature says, or `finish` gives `invalid_argument`. So has what is read:
 *   `bad_message`.
 * - `read_message` checks all of a message, so that nothing in it leads out of its bounds. Text is a view into it.
 * - Lists and variants may be `max_depth` deep, taken together, and so may the structures of a signature. The standard
 * allows 64, and nobody needs more than 6.
 * - Floating point is a number of 64 bits here (`d`): copy it into a `double`. Descriptors (`h`) do not
 *   come along: they are only read as their number.
 * - The bus knows who asks from the socket, so there is no password. Its address: `socket_path`.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "hex.hpp"
#include "inline_string.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco::dbus {

struct message;
namespace detail {
class message_reader;
}

inline constexpr std::size_t max_depth = 10;
inline constexpr std::size_t max_name = 255;

enum class message_type : std::uint8_t { method_call = 1, method_return = 2, error = 3, signal = 4 };
inline constexpr std::uint8_t no_reply_expected = 1; ///< Flags: whoever called does not wait.
inline constexpr std::uint8_t no_auto_start = 2;     ///< Do not start the service for this.

namespace detail {

[[nodiscard]] constexpr std::size_t align_of(char type) noexcept {
  switch (type) {
  case 'y':
  case 'g':
  case 'v':
    return 1;
  case 'n':
  case 'q':
    return 2;
  case 'x':
  case 't':
  case 'd':
  case '(':
  case '{':
    return 8;
  default:
    return 4;
  }
}
/** @brief How many bytes a type always has, or 0. */
[[nodiscard]] constexpr std::size_t fixed_size(char type) noexcept {
  switch (type) {
  case 'y':
    return 1;
  case 'n':
  case 'q':
    return 2;
  case 'b':
  case 'i':
  case 'u':
  case 'h':
    return 4;
  case 'x':
  case 't':
  case 'd':
    return 8;
  default:
    return 0;
  }
}
[[nodiscard]] constexpr bool is_text(char type) noexcept { return type == 's' || type == 'o' || type == 'g'; }

/** @brief The size of the first complete type of @p signature; 0 if it does not begin with one. The element of a list
 * may be an entry of a dictionary. */
[[nodiscard]] constexpr std::size_t first_type(string_view signature, bool is_element = false) noexcept {
  struct group {
    bool entry{false}; // of a dictionary: a key, which is no container, and a value
    std::uint8_t members{0};
  };
  array<group, max_depth> open{};
  std::size_t depth = 0;
  bool after_list = is_element;
  for (std::size_t i = 0; i < signature.size() && i < max_name; ++i) {
    const char c = signature[i];
    const bool as_key = depth != 0 && open[depth - 1U].entry && open[depth - 1U].members == 0;
    if (c == 'a' || c == '(' || c == '{') {
      if (as_key || (c == '{' && !after_list) || depth == max_depth) {
        return 0;
      }
      after_list = c == 'a';
      if (!after_list) {
        open[depth] = {c == '{', 0};
        ++depth;
      }
      continue;
    }
    if (c == ')' || c == '}') {
      if (depth == 0 || after_list) {
        return 0;
      }
      const group &g = open[depth - 1U];
      if (g.entry != (c == '}') || (g.entry ? g.members != 2 : g.members == 0)) {
        return 0;
      }
      --depth;
    } else if ((fixed_size(c) == 0 && !is_text(c) && c != 'v') || (as_key && c == 'v')) {
      return 0;
    }
    after_list = false;
    if (depth == 0) {
      return i + 1U;
    }
    ++open[depth - 1U].members; // max_name bounds it
  }
  return 0;
}

} // namespace detail

/** @brief Whether @p s is made of complete types, or empty. */
[[nodiscard]] constexpr bool is_signature(string_view s) noexcept {
  if (s.size() > max_name) {
    return false;
  }
  while (!s.empty()) {
    const std::size_t n = detail::first_type(s);
    if (n == 0) {
      return false;
    }
    s = s.substr(n);
  }
  return true;
}
namespace detail {
[[nodiscard]] constexpr bool is_word(char c, bool digits) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (digits && c >= '0' && c <= '9');
}
/** @brief Words with dots between them. */
[[nodiscard]] constexpr bool is_dotted(string_view s, bool hyphens, bool digits_first) noexcept {
  char last = '.';
  bool dots = false;
  for (const char c : s) {
    if (c == '.' ? last == '.' : !is_word(c, digits_first || last != '.') && !(hyphens && c == '-')) {
      return false;
    }
    dots = dots || c == '.';
    last = c;
  }
  return dots && last != '.' && s.size() <= max_name;
}
} // namespace detail

/** @brief Whether @p s names an interface or an error: "org.example.Lamp". */
[[nodiscard]] constexpr bool is_interface_name(string_view s) noexcept { return detail::is_dotted(s, false, false); }
/** @brief Whether @p s names a connection to the bus: "org.example.Lamp", or ":1.42". */
[[nodiscard]] constexpr bool is_bus_name(string_view s) noexcept {
  const bool unique = !s.empty() && s[0] == ':';
  return s.size() <= max_name && detail::is_dotted(unique ? s.substr(1) : s, true, unique);
}
/** @brief Whether @p s names a method or a signal. */
[[nodiscard]] constexpr bool is_member_name(string_view s) noexcept {
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (!detail::is_word(s[i], i != 0)) {
      return false;
    }
  }
  return !s.empty() && s.size() <= max_name;
}
/** @brief Whether @p s is the name of an object: "/", or "/some/thing". */
[[nodiscard]] constexpr bool is_object_path(string_view s) noexcept {
  if (s.empty() || s[0] != '/') {
    return false;
  }
  char last = s.size() == 1 ? '_' : '/';
  for (const char c : s.substr(1)) {
    if (!detail::is_word(c, true) && (c != '/' || last == '/')) {
      return false;
    }
    last = c;
  }
  return last != '/';
}

namespace detail {

[[nodiscard]] constexpr std::size_t padding(std::size_t at, std::size_t align) noexcept {
  return (align - at % align) % align;
}

template <typename T> [[nodiscard]] T load(span<const std::byte> b, bool big) noexcept {
  using bits = std::make_unsigned_t<T>;
  std::uint64_t v = 0;
  for (std::size_t i = 0; i < sizeof(T); ++i) {
    v = v << 8U | std::to_integer<std::uint64_t>(b[big ? i : sizeof(T) - 1U - i]);
  }
  return static_cast<T>(static_cast<bits>(v));
}

/** @brief The letter of an integer type. */
template <typename T> [[nodiscard]] constexpr char letter() noexcept {
  if constexpr (!std::is_integral_v<T> || std::is_same_v<T, bool>) {
    return '\0';
  } else if constexpr (sizeof(T) == 1) {
    return std::is_signed_v<T> ? '\0' : 'y';
  } else if constexpr (sizeof(T) == 2) {
    return std::is_signed_v<T> ? 'n' : 'q';
  } else if constexpr (sizeof(T) == 4) {
    return std::is_signed_v<T> ? 'i' : 'u';
  } else {
    return std::is_signed_v<T> ? 'x' : 't';
  }
}

/** @brief A list or a variant that is gone through. */
struct RELOCO_POINTER frame {
  string_view signature{};
  std::size_t end{0}; // of a list; 0 for others
  std::uint8_t next{0};
  bool list{false};
};

/** @brief Goes over the values of @p signature from @p at on: where they end, or nothing if they are malformed. */
[[nodiscard]] RELOCO_NOINLINE inline optional<std::size_t> walk(span<const std::byte> all, std::size_t at,
                                                                string_view signature, bool big) noexcept {
  array<frame, max_depth + 1U> frames{};
  std::size_t depth = 1;
  frames[0].signature = signature;
  while (depth != 0) {
    const std::size_t top = depth - 1U;
    if (const frame f = frames[top]; f.next == f.signature.size()) { // its last value was read
      if (f.list && at < f.end) {
        frames[top].next = 0;
      } else if (f.list && at != f.end) {
        return nullopt;
      } else {
        --depth;
        continue;
      }
    }
    const string_view types = frames[top].signature.substr(frames[top].next);
    const char c = types[0];
    ++frames[top].next;
    if (c == ')' || c == '}') {
      continue;
    }
    const std::size_t skip = padding(at, align_of(c));
    if (at > all.size() || skip > all.size() - at) {
      return nullopt;
    }
    at += skip;
    const span<const std::byte> rest = all.subspan(at);
    if (const std::size_t fixed = fixed_size(c); fixed != 0) {
      if (rest.size() < fixed || (c == 'b' && load<std::uint32_t>(rest, big) > 1)) {
        return nullopt;
      }
      at += fixed;
    } else if (is_text(c)) {
      const std::size_t head = c == 'g' ? 1U : 4U;
      if (rest.size() < head + 1U) {
        return nullopt;
      }
      const std::size_t size = c == 'g' ? std::to_integer<std::size_t>(rest[0]) : load<std::uint32_t>(rest, big);
      if (size > rest.size() - head - 1U || rest.subspan(head)[size] != std::byte{0}) {
        return nullopt;
      }
      const string_view text = string_view::from_bytes(rest.subspan(head).first(size));
      if (text.contains('\0') || (c == 's' && !text.is_valid_utf8()) || (c == 'o' && !is_object_path(text)) ||
          (c == 'g' && !is_signature(text))) {
        return nullopt;
      }
      at += head + size + 1U;
    } else if (c == 'v') {
      const std::size_t size = rest.empty() ? 0 : std::to_integer<std::size_t>(rest[0]);
      if (size == 0 || rest.size() < size + 2U || rest[size + 1U] != std::byte{0} || depth == frames.size()) {
        return nullopt;
      }
      const string_view inner = string_view::from_bytes(rest.subspan(1).first(size));
      if (first_type(inner) != size) {
        return nullopt;
      }
      at += size + 2U;
      frames[depth] = {inner, 0, 0, false};
      ++depth;
    } else if (c == 'a') {
      const std::size_t element = first_type(types.substr(1), true);
      if (rest.size() < 4 || element == 0 || depth == frames.size()) {
        return nullopt;
      }
      const std::size_t size = load<std::uint32_t>(rest, big);
      const string_view inner = types.substr(1, element);
      const std::size_t before = padding(at + 4U, align_of(inner[0]));
      if (before > rest.size() - 4U || size > rest.size() - 4U - before) {
        return nullopt;
      }
      frames[top].next = static_cast<std::uint8_t>(frames[top].next + element);
      at += 4U + before;
      if (size != 0) {
        frames[depth] = {inner, at + size, 0, true};
        ++depth;
      }
    }
  }
  return at;
}

} // namespace detail

/** @brief Reads the values of a message, or of a list, a structure or a variant in it. */
class RELOCO_POINTER reader {
public:
  constexpr reader() noexcept = default;

  /** @brief Nothing follows: in a list, there is no other element. */
  [[nodiscard]] constexpr bool at_end() const noexcept { return list_ ? at_ >= end_ : next_ == signature_.size(); }
  /** @brief The letter of what comes next: 's' for a string, 'a' for a list, '(' for a structure; 0 at the end. */
  [[nodiscard]] constexpr char type() const noexcept {
    return at_end() || next_ == signature_.size() ? '\0' : signature_[next_];
  }
  /** @brief The type of all that is left, or in a list of one element. */
  [[nodiscard]] constexpr string_view signature() const noexcept { return signature_.substr(next_); }

  /** @brief A number of the type that comes next, which has to have the size and the sign of @p T. */
  template <typename T> [[nodiscard]] result<T> number() noexcept {
    constexpr char wanted = detail::letter<T>();
    static_assert(wanted != '\0', "dbus: not a type of D-Bus");
    const span<const std::byte> rest = aligned(sizeof(T));
    if ((type() != wanted && !(wanted == 'u' && type() == 'h') && !(wanted == 't' && type() == 'd')) ||
        rest.size() < sizeof(T)) {
      return reloco::unexpected(error::bad_message);
    }
    step(all_.size() - rest.size() + sizeof(T));
    return detail::load<T>(rest, big_);
  }
  [[nodiscard]] result<bool> boolean() noexcept {
    const span<const std::byte> rest = aligned(4);
    if (type() != 'b' || rest.size() < 4) {
      return reloco::unexpected(error::bad_message);
    }
    step(all_.size() - rest.size() + 4U);
    return detail::load<std::uint32_t>(rest, big_) != 0;
  }
  /** @brief A string, the name of an object, or a signature. */
  [[nodiscard]] result<string_view> text() noexcept {
    const char c = type();
    const auto to = detail::is_text(c) ? detail::walk(all_, at_, one(), big_) : optional<std::size_t>();
    if (!to.has_value()) {
      return reloco::unexpected(error::bad_message);
    }
    const span<const std::byte> rest = c == 'g' ? all_.subspan(at_).subspan(1) : aligned(4).subspan(4);
    step(*to);
    return string_view::from_bytes(rest.first(rest.size() - (all_.size() - *to) - 1U));
  }
  /** @brief A list or a dictionary, whose elements the result reads until `at_end`. */
  [[nodiscard]] result<reader> list() noexcept {
    if (type() != 'a') {
      return reloco::unexpected(error::bad_message);
    }
    const auto to = detail::walk(all_, at_, one(), big_);
    if (!to.has_value()) {
      return reloco::unexpected(error::bad_message);
    }
    reader r = *this;
    r.signature_ = one().substr(1);
    r.at_ = at_ + detail::padding(at_, 4) + 4U;
    r.at_ += detail::padding(r.at_, detail::align_of(r.signature_[0]));
    r.end_ = *to;
    r.next_ = 0;
    r.list_ = true;
    step(*to);
    return r;
  }
  /** @brief A list of bytes, as they are. */
  [[nodiscard]] result<span<const std::byte>> bytes() noexcept {
    if (type() != 'a' || one() != string_view("ay")) {
      return reloco::unexpected(error::bad_message);
    }
    const auto l = list();
    if (!l) {
      return reloco::unexpected(l.error());
    }
    return all_.first(l->end_).subspan(l->at_);
  }
  /** @brief What is in a structure, or in an entry of a dictionary: the key and the value. */
  [[nodiscard]] result<reader> structure() noexcept {
    const auto to = type() == '(' || type() == '{' ? detail::walk(all_, at_, one(), big_) : optional<std::size_t>();
    if (!to.has_value()) {
      return reloco::unexpected(error::bad_message);
    }
    reader r = *this;
    r.signature_ = one().substr(1, one().size() - 2U);
    r.at_ = at_ + detail::padding(at_, 8);
    r.end_ = *to;
    r.next_ = 0;
    r.list_ = false;
    step(*to);
    return r;
  }
  /** @brief What is in a variant: one value, whose `type` is not known before. */
  [[nodiscard]] result<reader> variant() noexcept {
    if (type() != 'v' || at_ >= all_.size()) {
      return reloco::unexpected(error::bad_message);
    }
    const auto to = detail::walk(all_, at_, one(), big_);
    if (!to.has_value()) {
      return reloco::unexpected(error::bad_message);
    }
    const auto size = std::to_integer<std::size_t>(all_[at_]);
    reader r = *this;
    r.signature_ = string_view::from_bytes(all_.subspan(at_).subspan(1).first(size));
    r.at_ = at_ + size + 2U;
    r.end_ = *to;
    r.next_ = 0;
    r.list_ = false;
    step(*to);
    return r;
  }
  /** @brief Goes past the next value, whatever it is. */
  [[nodiscard]] result<void> skip() noexcept {
    const auto to = at_end() ? optional<std::size_t>() : detail::walk(all_, at_, one(), big_);
    if (!to.has_value()) {
      return reloco::unexpected(error::bad_message);
    }
    step(*to);
    return {};
  }

  /** @brief Reads one value into each argument: a `bool`, an integer or a `string_view`. */
  template <typename... T> [[nodiscard]] result<void> read(T &...to) noexcept {
    result<void> done;
    ((done = done ? take(to) : done), ...);
    return done;
  }

private:
  friend struct message;
  friend class detail::message_reader;
  constexpr reader(span<const std::byte> all RELOCO_LIFETIMEBOUND, std::size_t at,
                   string_view signature RELOCO_LIFETIMEBOUND, bool big) noexcept
      : all_(all), at_(at), end_(all.size()), signature_(signature), big_(big) {}

  /** @brief What is left, from the next multiple of @p align on. */
  [[nodiscard]] span<const std::byte> aligned(std::size_t align) const noexcept {
    const span<const std::byte> rest = all_.subspan(std::min(at_, all_.size()));
    return rest.subspan(std::min(detail::padding(at_, align), rest.size()));
  }
  /** @brief The type that comes next, all of it. */
  [[nodiscard]] constexpr string_view one() const noexcept {
    const string_view rest = signature_.substr(next_);
    return rest.substr(0, detail::first_type(rest, list_));
  }
  void step(std::size_t to) noexcept {
    next_ += list_ ? 0 : one().size();
    at_ = to;
  }
  [[nodiscard]] result<void> take(bool &to) noexcept {
    const auto v = boolean();
    to = v ? *v : to;
    return v ? result<void>() : reloco::unexpected(v.error());
  }
  [[nodiscard]] result<void> take(string_view &to) noexcept {
    const auto v = text();
    to = v ? *v : to;
    return v ? result<void>() : reloco::unexpected(v.error());
  }
  template <typename T> [[nodiscard]] result<void> take(T &to) noexcept {
    const auto v = number<T>();
    to = v ? *v : to;
    return v ? result<void>() : reloco::unexpected(v.error());
  }

  span<const std::byte> all_{}; // the body: alignment is counted from its start
  std::size_t at_{0};
  std::size_t end_{0};
  string_view signature_{};
  std::size_t next_{0};
  bool list_{false};
  bool big_{false};
};

/** @brief What a message is about; its names and texts are used until it is written. Made by `call` and the like. */
struct RELOCO_POINTER head {
  message_type type{message_type::method_call};
  std::uint8_t flags{0};
  string_view destination{}; ///< Whom it is for.
  string_view path{};        ///< The object.
  string_view interface_name{};
  string_view member{}; ///< The method or the signal.
  string_view signature{};
  string_view error_name{};
  std::uint32_t reply_serial{0};
};

/** @brief A message that was read; all of it are views into its bytes. */
struct RELOCO_POINTER message {
  message_type type{message_type::method_call}; ///< May be none of them: ignore such a message.
  std::uint8_t flags{0};
  std::uint32_t serial{0};
  std::uint32_t reply_serial{0}; ///< Of an answer: the number of what was asked.
  string_view path{};
  string_view interface_name{};
  string_view member{};
  string_view error_name{};
  string_view destination{};
  string_view sender{};

  /** @brief Its values. */
  [[nodiscard]] reader body() const noexcept { return values; }
  /** @brief Reads as many values as there are arguments: a `bool`, an integer or a `string_view` each. */
  template <typename... T> [[nodiscard]] result<void> read(T &...to) const noexcept {
    reader r = values;
    return r.read(to...);
  }
  /** @brief Whether a method is called. A caller need not say of which interface. */
  [[nodiscard]] bool is_call(string_view of, string_view name) const noexcept {
    return type == message_type::method_call && member == name && (interface_name.empty() || interface_name == of);
  }
  [[nodiscard]] bool is_signal(string_view of, string_view name) const noexcept {
    return type == message_type::signal && member == name && interface_name == of;
  }
  [[nodiscard]] bool is_reply() const noexcept {
    return type == message_type::method_return || type == message_type::error;
  }
  [[nodiscard]] bool wants_reply() const noexcept {
    return type == message_type::method_call && (flags & no_reply_expected) == 0;
  }

  reader values{};
};

/** @brief Calls the method @p member of an object; @p signature is of what it takes. */
[[nodiscard]] constexpr head call(string_view destination RELOCO_LIFETIMEBOUND, string_view path RELOCO_LIFETIMEBOUND,
                                  string_view of RELOCO_LIFETIMEBOUND, string_view member RELOCO_LIFETIMEBOUND,
                                  string_view signature RELOCO_LIFETIMEBOUND = {}) noexcept {
  return {message_type::method_call, 0, destination, path, of, member, signature, {}, 0};
}
/** @brief Calls a method of the bus itself: "RequestName", "AddMatch" and so on. */
[[nodiscard]] constexpr head bus_call(string_view member RELOCO_LIFETIMEBOUND,
                                      string_view signature RELOCO_LIFETIMEBOUND = {}) noexcept {
  return call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", member, signature);
}
/** @brief Tells everybody who wants to know. */
[[nodiscard]] constexpr head signal_of(string_view path RELOCO_LIFETIMEBOUND, string_view of RELOCO_LIFETIMEBOUND,
                                       string_view member RELOCO_LIFETIMEBOUND,
                                       string_view signature RELOCO_LIFETIMEBOUND = {}) noexcept {
  return {message_type::signal, no_reply_expected, {}, path, of, member, signature, {}, 0};
}
/** @brief Answers @p m. */
[[nodiscard]] constexpr head reply_to(const message &m, string_view signature RELOCO_LIFETIMEBOUND = {}) noexcept {
  return {message_type::method_return, no_reply_expected, m.sender, {}, {}, {}, signature, {}, m.serial};
}
/** @brief Answers @p m with an error, such as "org.freedesktop.DBus.Error.Failed", and a text for people. */
[[nodiscard]] constexpr head error_to(const message &m, string_view name RELOCO_LIFETIMEBOUND) noexcept {
  return {message_type::error, no_reply_expected, m.sender, {}, {}, {}, "s", name, m.serial};
}

namespace detail {

inline constexpr std::size_t head_size = 16;
inline constexpr std::size_t max_message = std::size_t{1} << 27U;
enum field : std::uint8_t {
  field_path = 1,
  field_interface,
  field_member,
  field_error_name,
  field_reply_serial,
  field_destination,
  field_sender,
  field_signature,
};

/** @brief Where the body of a message begins and ends. */
struct extent {
  std::size_t body{0};
  std::size_t end{0};
  bool big{false};
};
[[nodiscard]] inline result<extent> extent_of(span<const std::byte> in) noexcept {
  if (in.size() < head_size) {
    return reloco::unexpected(error::bad_message);
  }
  const bool big = in[0] == std::byte{'B'};
  const std::size_t body = load<std::uint32_t>(in.subspan(4), big);
  const std::size_t fields = load<std::uint32_t>(in.subspan(12), big);
  if ((!big && in[0] != std::byte{'l'}) || in[3] != std::byte{1} || body > max_message || fields > max_message) {
    return reloco::unexpected(error::bad_message);
  }
  const std::size_t at = head_size + fields + padding(fields, 8);
  return extent{at, at + body, big};
}

class message_reader {
public:
  [[nodiscard]] static RELOCO_NOINLINE result<message> read(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept {
    const auto e = extent_of(in);
    if (!e || in.size() != e->end) {
      return reloco::unexpected(error::bad_message);
    }
    const span<const std::byte> top = in.first(e->body);
    const auto end = walk(top, 12, "a(yv)", e->big);
    if (!end.has_value() || padding(*end, 8) != e->body - *end) {
      return reloco::unexpected(error::bad_message);
    }
    message m;
    m.type = static_cast<message_type>(in[1]);
    m.flags = std::to_integer<std::uint8_t>(in[2]);
    m.serial = load<std::uint32_t>(in.subspan(8), e->big);
    reader fields(top, 12, "a(yv)", e->big);
    auto list = fields.list();
    string_view signature;
    while (list && !list->at_end()) {
      auto f = list->structure();
      if (!f || !read_field(*f, m, signature)) {
        return reloco::unexpected(error::bad_message);
      }
    }
    const span<const std::byte> body = in.subspan(e->body);
    const auto used = walk(body, 0, signature, e->big);
    if (!is_whole(m) || !used.has_value() || *used != body.size()) {
      return reloco::unexpected(error::bad_message);
    }
    m.values = reader(body, 0, signature, e->big);
    return m;
  }

private:
  [[nodiscard]] static bool read_field(reader &f, message &m, string_view &signature) noexcept {
    const auto code = f.number<std::uint8_t>();
    auto v = f.variant();
    if (!code || !v) {
      return false;
    }
    if (*code == field_reply_serial) {
      const auto n = v->number<std::uint32_t>();
      m.reply_serial = n ? *n : 0;
      return m.reply_serial != 0;
    }
    if (*code == 0 || *code > field_signature) {
      return *code != 0; // from later versions of the protocol, or the number of descriptors
    }
    const char wanted = *code == field_path ? 'o' : *code == field_signature ? 'g' : 's';
    const char type = v->type();
    const auto text = v->text();
    if (!text || type != wanted) {
      return false;
    }
    switch (*code) {
    case field_path:
      m.path = *text;
      return is_object_path(m.path);
    case field_interface:
      m.interface_name = *text;
      return is_interface_name(m.interface_name);
    case field_member:
      m.member = *text;
      return is_member_name(m.member);
    case field_error_name:
      m.error_name = *text;
      return is_interface_name(m.error_name);
    case field_destination:
      m.destination = *text;
      return is_bus_name(m.destination);
    case field_sender:
      m.sender = *text;
      return is_bus_name(m.sender);
    default:
      signature = *text;
      return is_signature(signature);
    }
  }
  /** @brief Whether @p m says all that its type needs. */
  [[nodiscard]] static bool is_whole(const message &m) noexcept {
    switch (m.type) {
    case message_type::method_call:
      return m.serial != 0 && !m.path.empty() && !m.member.empty();
    case message_type::signal:
      return m.serial != 0 && !m.path.empty() && !m.member.empty() && !m.interface_name.empty();
    case message_type::method_return:
      return m.serial != 0 && m.reply_serial != 0;
    case message_type::error:
      return m.serial != 0 && m.reply_serial != 0 && !m.error_name.empty();
    }
    return m.serial != 0 && m.type != message_type{0};
  }
};

} // namespace detail

/** @brief The size of the message that begins with these, at least 16, bytes. */
[[nodiscard]] inline result<std::size_t> message_size(span<const std::byte> begin) noexcept {
  const auto e = detail::extent_of(begin);
  if (!e) {
    return reloco::unexpected(e.error());
  }
  return e->end;
}
/** @brief Reads a message, of which @p in is all and nothing else. */
[[nodiscard]] inline result<message> read_message(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept {
  return detail::message_reader::read(in);
}

/**
 * @brief Writes a message into a buffer. Values are added in the order of the signature.
 *
 * @code
 * dbus::message_writer w(room, dbus::signal_of("/lamp", "org.example.Lamp", "Changed", "sa{sv}"), serial);
 * w.add("kitchen");
 * w.open();                                                     // the dictionary
 *   w.open(); w.add("On"); w.add_variant(true); w.close();      // an entry
 *   w.open(); w.add("Color"); w.open_variant("(yyy)"); w.open(); w.add(r, g, b); w.close(); w.close(); w.close();
 * w.close();
 * auto bytes = w.finish();                                      // result<span<const std::byte>>
 * @endcode
 */
class RELOCO_POINTER message_writer {
public:
  /** @brief @p serial numbers the messages of a connection, from 1 on. */
  message_writer(span<std::byte> room RELOCO_LIFETIMEBOUND, const head &h, std::uint32_t serial) noexcept
      : out_(room.first(std::min(room.size(), detail::max_message))) {
    const bool is_call = h.type == message_type::method_call;
    const bool is_signal = h.type == message_type::signal;
    check(serial != 0 && h.signature.size() <= max_name && is_signature(h.signature));
    check(h.destination.empty() || is_bus_name(h.destination));
    check(h.interface_name.empty() ? !is_signal : is_interface_name(h.interface_name));
    check(is_call || is_signal ? is_object_path(h.path) && is_member_name(h.member) : h.reply_serial != 0);
    check(h.type != message_type::error || is_interface_name(h.error_name));
    byte('l');
    byte(static_cast<std::uint8_t>(h.type));
    byte(h.flags);
    byte(1);
    word(0); // the size of the body, by finish()
    word(serial);
    word(0); // the size of the fields
    text_field(detail::field_path, 'o', h.path);
    text_field(detail::field_interface, 's', h.interface_name);
    text_field(detail::field_member, 's', h.member);
    text_field(detail::field_error_name, 's', h.error_name);
    if (h.reply_serial != 0) {
      begin_field(detail::field_reply_serial, 'u');
      word(h.reply_serial);
    }
    text_field(detail::field_destination, 's', h.destination);
    if (!h.signature.empty()) {
      begin_field(detail::field_signature, 'g');
      byte(static_cast<std::uint8_t>(h.signature.size()));
      frames_[0] = open_at(end_, h.signature.size(), 0, 0);
      raw(h.signature.as_bytes());
      byte(0);
    }
    patch(12, end_ - detail::head_size);
    pad(8);
    body_ = end_;
  }

  /** @brief Adds a `bool`, integers of the size and sign that the signature has, or texts. */
  template <typename... T> void add(const T &...values) noexcept { (add_one(values), ...); }
  /** @brief Adds bytes, "ay". */
  void add_bytes(span<const std::byte> bytes) noexcept {
    check(one() == string_view("ay"));
    word(static_cast<std::uint32_t>(bytes.size()));
    raw(bytes);
    advance();
  }
  /** @brief Adds a variant of a `bool`, an integer or a string. */
  template <typename T> void add_variant(const T &value) noexcept {
    if constexpr (std::is_same_v<T, bool>) {
      open_variant("b");
    } else if constexpr (std::is_integral_v<T>) {
      const array<char, 1> type{detail::letter<T>()};
      open_variant(string_view(type.as_span()));
    } else {
      open_variant("s");
    }
    add_one(value);
    close();
  }
  /** @brief Begins the list, dictionary, entry or structure that comes next, until `close`. */
  void open() noexcept {
    const string_view type = one();
    const char kind = type.empty() ? '\0' : type[0];
    const frame &f = frames_[depth_ - 1U];
    const std::size_t signature = std::size_t{f.signature} + f.next + 1U;
    if (kind == 'a') {
      const std::size_t align = detail::align_of(type[1]);
      const std::size_t size = type.size() - 1U;
      pad(4);
      const std::size_t length = end_;
      word(0);
      pad(align);
      push(open_at(signature, size, length, end_));
    } else if (kind == '(' || kind == '{') {
      const std::size_t size = type.size() - 2U;
      pad(8);
      push(open_at(signature, size, 0, 0));
    } else {
      fail(error::invalid_argument);
    }
  }
  /** @brief Begins a variant, in which one value of the type @p signature follows. */
  void open_variant(string_view signature) noexcept {
    check(next_is('v') && signature.size() <= max_name && detail::first_type(signature) == signature.size() &&
          !signature.empty());
    byte(static_cast<std::uint8_t>(signature.size()));
    const std::size_t at = end_;
    raw(signature.as_bytes());
    byte(0);
    push(open_at(at, signature.size(), 0, 0));
  }
  /** @brief Ends what `open` or `open_variant` began last. */
  void close() noexcept {
    const frame f = frames_[depth_ - 1U];
    if (depth_ == 1 || (f.length == 0 && f.next != f.size)) {
      fail(error::invalid_argument);
      return;
    }
    if (f.length != 0) {
      patch(f.length, end_ - f.begin);
    }
    --depth_;
    advance();
  }

  /** @brief The message. `invalid_argument` if something is missing or not what the signature says, and
   * `capacity_exceeded` if the buffer is too small. */
  [[nodiscard]] result<span<const std::byte>> finish() noexcept {
    check(depth_ == 1 && frames_[0].next == frames_[0].size);
    if (failure_.has_value()) {
      return reloco::unexpected(*failure_);
    }
    patch(4, end_ - body_);
    return span<const std::byte>(out_.first(end_));
  }

private:
  /** @brief Something open: its signature is that in the buffer. */
  struct frame {
    std::uint32_t signature{0};
    std::uint32_t length{0}; // of a list: where its size goes
    std::uint32_t begin{0};
    std::uint8_t size{0};
    std::uint8_t next{0};
  };
  static constexpr std::size_t max_open = 16;

  void fail(error e) noexcept {
    if (!failure_.has_value()) {
      failure_ = e;
    }
  }
  void check(bool ok) noexcept {
    if (!ok) {
      fail(error::invalid_argument);
    }
  }
  /** @brief The type of what comes next. */
  [[nodiscard]] string_view one() const noexcept RELOCO_LIFETIMEBOUND {
    const frame &f = frames_[depth_ - 1U];
    if (failure_.has_value() || f.next == f.size) {
      return {};
    }
    const string_view rest =
        string_view::from_bytes(span<const std::byte>(out_).subspan(f.signature).first(f.size).subspan(f.next));
    return rest.substr(0, detail::first_type(rest, f.length != 0));
  }
  [[nodiscard]] bool next_is(char type) const noexcept {
    const string_view t = one();
    return !t.empty() && t[0] == type;
  }
  void advance() noexcept {
    const std::size_t size = one().size();
    frame &f = frames_[depth_ - 1U];
    f.next = static_cast<std::uint8_t>(f.next + (f.length != 0 ? 0 : size));
  }
  [[nodiscard]] static frame open_at(std::size_t signature, std::size_t size, std::size_t length,
                                     std::size_t begin) noexcept { // they are places in a message
    frame f;
    f.signature = static_cast<std::uint32_t>(signature);
    f.length = static_cast<std::uint32_t>(length);
    f.begin = static_cast<std::uint32_t>(begin);
    f.size = static_cast<std::uint8_t>(size);
    return f;
  }
  void push(const frame &f) noexcept {
    if (depth_ == frames_.size()) {
      fail(error::invalid_argument);
    }
    if (!failure_.has_value()) {
      frames_[depth_] = f;
      ++depth_;
    }
  }

  template <typename T> void add_one(const T &value) noexcept {
    if constexpr (std::is_same_v<T, bool>) {
      check(next_is('b'));
      word(value ? 1 : 0);
    } else if constexpr (std::is_integral_v<T>) {
      constexpr char type = detail::letter<T>();
      static_assert(type != '\0', "dbus: not a type of D-Bus");
      check(next_is(type) || (type == 't' && next_is('d')) || (type == 'u' && next_is('h')));
      number(static_cast<std::uint64_t>(value), sizeof(T));
    } else {
      add_text(as_text(value));
    }
    advance();
  }
  template <typename T> [[nodiscard]] static string_view as_text(const T &value RELOCO_LIFETIMEBOUND) noexcept {
    static_assert(std::is_convertible_v<const T &, string_view> && !std::is_pointer_v<T>,
                  "dbus: neither a number nor a text whose size is known");
    if constexpr (std::is_array_v<T>) { // a literal
      const string_view all(span<const char>{value});
      return all.substr(0, std::min(all.find('\0'), all.size()));
    } else {
      return value;
    }
  }
  void add_text(string_view text) noexcept {
    if (next_is('g')) {
      check(is_signature(text));
      byte(static_cast<std::uint8_t>(text.size()));
    } else {
      check(next_is('s') ? text.is_valid_utf8() && !text.contains('\0') : next_is('o') && is_object_path(text));
      word(static_cast<std::uint32_t>(text.size()));
    }
    raw(text.as_bytes());
    byte(0);
  }

  void begin_field(std::uint8_t code, char type) noexcept {
    pad(8);
    byte(code);
    byte(1);
    byte(static_cast<std::uint8_t>(type));
    byte(0);
  }
  void text_field(std::uint8_t code, char type, string_view text) noexcept {
    if (!text.empty()) {
      begin_field(code, type);
      word(static_cast<std::uint32_t>(text.size()));
      raw(text.as_bytes());
      byte(0);
    }
  }

  /** @brief The next @p size bytes, or none if they are not there. */
  [[nodiscard]] span<std::byte> take(std::size_t size) noexcept RELOCO_LIFETIMEBOUND {
    if (failure_.has_value() || size > out_.size() - end_) {
      fail(error::capacity_exceeded);
      return {};
    }
    const std::size_t at = end_;
    end_ += size;
    return out_.subspan(at).first(size);
  }
  void raw(span<const std::byte> bytes) noexcept {
    const span<std::byte> to = take(bytes.size());
    if (!to.empty()) {
      to.copy_from(bytes);
    }
  }
  void pad(std::size_t align) noexcept { take(detail::padding(end_, align)).fill(std::byte{0}); }
  void byte(std::uint8_t v) noexcept { take(1).fill(std::byte{v}); }
  void number(std::uint64_t v, std::size_t size) noexcept {
    pad(size);
    for (std::byte &b : take(size)) {
      b = static_cast<std::byte>(v & 0xFFU);
      v >>= 8U;
    }
  }
  void word(std::uint32_t v) noexcept { number(v, 4); }
  void patch(std::size_t at, std::size_t v) noexcept {
    if (failure_.has_value()) {
      return;
    }
    for (std::byte &b : out_.subspan(at).first(4)) {
      b = static_cast<std::byte>(v & 0xFFU);
      v >>= 8U;
    }
  }

  span<std::byte> out_;
  std::size_t end_{0};
  std::size_t body_{0};
  array<frame, max_open> frames_{};
  std::size_t depth_{1};
  optional<error> failure_{};
};

inline constexpr string_view system_bus = "/run/dbus/system_bus_socket"; ///< Of the machine: systemd and the like.

/**
 * @brief The Unix socket of an address such as `DBUS_SESSION_BUS_ADDRESS` has: "unix:path=/run/user/1000/bus". The
 * result is written into @p room; an abstract one begins with '@', as `posix::unix_address::from_path` takes it.
 */
[[nodiscard]] inline result<string_view> socket_path(string_view address,
                                                     span<char> room RELOCO_LIFETIMEBOUND) noexcept {
  while (!address.empty()) {
    const std::size_t end = std::min(address.find(';'), address.size());
    string_view one = address.substr(0, end);
    address = address.substr(std::min(end + 1U, address.size()));
    if (!one.starts_with("unix:")) {
      continue;
    }
    one = one.substr(5);
    while (!one.empty()) {
      const std::size_t stop = std::min(one.find(','), one.size());
      const string_view pair = one.substr(0, stop);
      one = one.substr(std::min(stop + 1U, one.size()));
      const bool abstract = pair.starts_with("abstract=");
      if (!abstract && !pair.starts_with("path=")) {
        continue;
      }
      const string_view from = pair.substr(abstract ? 9 : 5);
      std::size_t size = 0;
      if (abstract && !room.empty()) {
        room[size] = '@';
        ++size;
      }
      for (std::size_t i = 0; i < from.size(); ++i) {
        char c = from[i];
        if (c == '%') {
          array<std::byte, 1> byte{};
          if (from.size() - i < 3 || !hex_decode(from.substr(i + 1U, 2), byte.as_span())) {
            return reloco::unexpected(error::invalid_argument);
          }
          c = std::to_integer<char>(byte[0]);
          i += 2;
        }
        if (size == room.size()) {
          return reloco::unexpected(error::name_too_long);
        }
        room[size] = c;
        ++size;
      }
      return string_view(room.first(size));
    }
  }
  return reloco::unexpected(error::not_found);
}

/** @brief A program's end of a connection to a bus. See the file comment. */
class RELOCO_POINTER client {
public:
  /** @brief A message that is larger than its room cannot be received or sent. */
  client(span<std::byte> in RELOCO_LIFETIMEBOUND, span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept
      : in_(in), out_(out) {}
  client(const client &) = delete;
  client &operator=(const client &) = delete;
  ~client() = default;

  /** @brief Says hello. Messages may be sent right after it. */
  [[nodiscard]] result<void> start() noexcept {
    constexpr string_view login = "AUTH EXTERNAL\r\nDATA\r\nBEGIN\r\n"; // behind a zero
    if (end_out_ != 0 || stage_ != stage::login || out_.size() <= login.size()) {
      return reloco::unexpected(end_out_ != 0 ? error::invalid_state : error::capacity_exceeded);
    }
    out_[0] = std::byte{0};
    out_.subspan(1).first(login.size()).copy_from(login.as_bytes());
    end_out_ = login.size() + 1U;
    const auto n = send(bus_call("Hello"));
    if (!n) {
      return reloco::unexpected(n.error());
    }
    return {};
  }

  /** @brief Where to put what the bus sends; tell `received`. */
  [[nodiscard]] span<std::byte> receive_room() noexcept RELOCO_LIFETIMEBOUND {
    drop();
    return in_.subspan(end_in_);
  }
  void received(std::size_t count) noexcept {
    RELOCO_ASSERT(count <= in_.size() - end_in_, "dbus::client: received more than there was room for");
    end_in_ += count;
  }
  /** @brief What is to be sent; tell `sent`. */
  [[nodiscard]] span<const std::byte> output() const noexcept RELOCO_LIFETIMEBOUND {
    return out_.subspan(begin_out_, end_out_ - begin_out_);
  }
  /** @brief `output`, which nothing moves until `sent`: for a write that goes on meanwhile. */
  [[nodiscard]] span<const std::byte> begin_send() noexcept RELOCO_LIFETIMEBOUND {
    held_ = true;
    return out_.subspan(begin_out_, end_out_ - begin_out_);
  }
  void sent(std::size_t count) noexcept {
    RELOCO_ASSERT(count <= end_out_ - begin_out_, "dbus::client: sent more than there was");
    held_ = false;
    begin_out_ += count;
    if (begin_out_ == end_out_) {
      begin_out_ = 0;
      end_out_ = 0;
    }
  }

  /** @brief The next message, or nothing if more has to be received. After an error close the connection:
   * `permission_denied` if the bus does not want us. */
  [[nodiscard]] result<optional<message>> next() & noexcept RELOCO_LIFETIMEBOUND {
    while (stage_ == stage::login) {
      const auto more = take_line();
      if (!more || !*more) {
        return more ? result<optional<message>>(nullopt) : reloco::unexpected(more.error());
      }
    }
    for (;;) {
      const span<const std::byte> all = span<const std::byte>(in_).first(end_in_).subspan(used_);
      if (all.size() < detail::head_size) {
        return optional<message>();
      }
      const auto size = message_size(all);
      if (!size || *size > in_.size()) {
        return reloco::unexpected(size ? error::message_too_large : size.error());
      }
      if (all.size() < *size) {
        return optional<message>();
      }
      used_ += *size;
      const auto m = read_message(all.first(*size));
      if (!m) {
        return reloco::unexpected(m.error());
      }
      if (stage_ == stage::open) {
        return optional<message>(*m);
      }
      string_view name;
      if (m->type != message_type::method_return || m->reply_serial != 1 || !m->read(name) || !name_.try_assign(name)) {
        return reloco::unexpected(error::permission_denied);
      }
      stage_ = stage::open;
    }
  }
  /** @brief What the bus calls this connection, ":1.42"; empty before it has said so. */
  [[nodiscard]] string_view name() const noexcept RELOCO_LIFETIMEBOUND { return name_.view(); }

  /** @brief Sends a message with these values (`message_writer::add`): its number, which an answer has as
   * `reply_serial`. `busy` if there is no room until more is sent. */
  template <typename... T> [[nodiscard]] result<std::uint32_t> send(const head &h, const T &...values) noexcept {
    return write(h, [&](message_writer &w) noexcept { w.add(values...); });
  }
  /** @brief The same with lists and the like: `fill(message_writer &)` adds the values. */
  template <typename Fill> [[nodiscard]] result<std::uint32_t> write(const head &h, Fill &&fill) noexcept {
    message_writer w(room_for_message(), h, serial_ + 1U);
    fill(w);
    const auto bytes = w.finish();
    if (!bytes) {
      const bool later = bytes.error() == error::capacity_exceeded && end_out_ != 0;
      return reloco::unexpected(later ? error::busy : bytes.error());
    }
    end_out_ += bytes->size();
    ++serial_;
    return serial_;
  }
  /** @brief Answers a call that nobody here knows; other messages need no answer. */
  [[nodiscard]] RELOCO_NOINLINE result<void> refuse(const message &m) noexcept {
    if (!m.wants_reply()) {
      return {};
    }
    const auto n = send(error_to(m, "org.freedesktop.DBus.Error.UnknownMethod"), "No such method");
    return n ? result<void>() : reloco::unexpected(n.error());
  }

private:
  enum class stage : std::uint8_t { login, hello, open };

  /** @brief Forgets the bytes that `next` has given out. */
  void drop() noexcept {
    if (used_ == 0) {
      return;
    }
    const std::size_t left = end_in_ - used_;
    for (std::size_t i = 0; i < left; ++i) {
      in_[i] = in_[used_ + i];
    }
    end_in_ = left;
    used_ = 0;
  }
  /** @brief Reads an answer to the login. */
  [[nodiscard]] result<bool> take_line() noexcept {
    const string_view all = string_view::from_bytes(span<const std::byte>(in_).first(end_in_).subspan(used_));
    const std::size_t size = all.find("\r\n");
    if (size == string_view::npos) {
      if (all.size() > 512) {
        return reloco::unexpected(error::bad_message);
      }
      return false;
    }
    const string_view line = all.substr(0, size);
    if (line.starts_with("OK ")) {
      stage_ = stage::hello;
    } else if (!line.starts_with("DATA")) {
      return reloco::unexpected(error::permission_denied);
    }
    used_ += size + 2U;
    return true;
  }
  [[nodiscard]] span<std::byte> room_for_message() noexcept RELOCO_LIFETIMEBOUND {
    if (begin_out_ != 0 && !held_) {
      const std::size_t there = end_out_ - begin_out_;
      for (std::size_t i = 0; i < there; ++i) {
        out_[i] = out_[begin_out_ + i];
      }
      begin_out_ = 0;
      end_out_ = there;
    }
    return out_.subspan(end_out_);
  }

  span<std::byte> in_;
  span<std::byte> out_;
  std::size_t used_{0};
  std::size_t end_in_{0};
  std::size_t begin_out_{0};
  std::size_t end_out_{0};
  std::uint32_t serial_{0};
  bool held_{false};
  stage stage_{stage::login};
  inline_string<max_name> name_{};
};

} // namespace reloco::dbus
