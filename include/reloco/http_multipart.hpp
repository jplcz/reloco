// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http_multipart.hpp
 * @brief Forms with files, as browsers upload them: `multipart/form-data` (RFC 7578), read and written piece by piece,
 * so that files of any size need little memory.
 *
 * @code
 * auto boundary = http::multipart_boundary(content_type);                  // result: from the Content-Type header
 * http::multipart_reader form(*boundary, memory);                          // 512 bytes; more is faster
 * while (auto piece = next_piece_of_the_body()) {
 *   while (!piece->empty()) {
 *     piece = piece->subspan(form.fill(*piece));
 *     for (;;) {
 *       auto e = form.next();                                              // valid until the next call
 *       if (!e) return e.error();                                          // answer 400
 *       if (e->what == http::multipart_event::need_more) break;
 *       if (e->what == http::multipart_event::part) begin(e->name, e->filename);
 *       if (e->what == http::multipart_event::content) save(e->data);
 *     }
 *   }
 * }
 * if (!form.ended()) ...                                                   // it was cut off
 *
 * auto mark = http::make_multipart_boundary(random);
 * http::multipart_writer w(out, mark.view());                              // and Content-Type: w.content_type(room)
 * w.field("title", "Holiday").file("photo", "beach.jpg", "image/jpeg", bytes);
 * auto body = w.finish();
 * @endcode
 *
 * - Names are as they were sent; browsers write `%22` for a quote in them.
 * - **A file name is what somebody typed.** Do not use it as a path: it may be `../../etc/passwd`.
 * - How many parts there may be, and how large, is up to you.
 */

#include "array.hpp"
#include "detail/http_parameters.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "random.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::http {

inline constexpr std::size_t multipart_max_boundary = 70;

namespace detail {
[[nodiscard]] constexpr bool is_boundary(string_view s) noexcept {
  for (const char c : s) {
    const bool good = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                      string_view("'()+_,-./:=? ").find(c) != string_view::npos;
    if (!good) {
      return false;
    }
  }
  return !s.empty() && s.size() <= multipart_max_boundary && s[s.size() - 1] != ' ';
}
[[nodiscard]] inline string_view as_text(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept {
  return string_view::from_bytes(bytes);
}
} // namespace detail

/** @brief What separates the parts, from a `Content-Type` header. `invalid_argument` if it is no multipart type,
 * `bad_message` if it does not say. */
[[nodiscard]] inline result<string_view> multipart_boundary(string_view content_type RELOCO_LIFETIMEBOUND) noexcept {
  if (!content_type.substr(0, 10).eq_ignore_ascii_case(string_view("multipart/"))) {
    return reloco::unexpected(error::invalid_argument);
  }
  const auto b = detail::find_parameter(content_type, "boundary");
  if (!b || !detail::is_boundary(*b)) {
    return reloco::unexpected(error::bad_message);
  }
  return *b;
}

/** @brief What `multipart_reader::next` found. */
struct RELOCO_POINTER multipart_event {
  enum kind : std::uint8_t {
    need_more, ///< Give it more to read.
    part,      ///< A part begins: the names are set.
    content,   ///< `data` is some of what is in the part. The next part, or `end`, ends it.
    end,       ///< All is there; what follows does not matter.
  };
  kind what{need_more};
  string_view name{};               ///< Of the field.
  optional<string_view> filename{}; ///< If it is a file.
  string_view type{};               ///< The `Content-Type` of the part; empty if it does not say: then it is text.
  span<const std::byte> data{};
};

/** @brief Takes a body apart; see the file comment. */
class RELOCO_POINTER multipart_reader {
public:
  /** @brief The headers of a part, and the boundary, must fit in @p memory. */
  multipart_reader(string_view boundary RELOCO_LIFETIMEBOUND, span<std::byte> memory RELOCO_LIFETIMEBOUND) noexcept
      : boundary_(boundary), memory_(memory) {}

  /** @brief Copies as much of @p piece as there is room for; how much that is. After `need_more`, some always is. */
  [[nodiscard]] std::size_t fill(span<const std::byte> piece) noexcept {
    drop();
    if (at_ == state::ended) {
      return piece.size();
    }
    const std::size_t room = memory_.size() - size_;
    const std::size_t n = piece.size() < room ? piece.size() : room;
    memory_.subspan(size_, n).copy_from(piece.first(n));
    size_ += n;
    return n;
  }

  /** @brief The next event. `bad_message` if it is no such form, `capacity_exceeded` if the headers of a part do not
   * fit in the memory: do not go on after that. */
  [[nodiscard]] result<multipart_event> next() noexcept RELOCO_LIFETIMEBOUND {
    drop();
    for (;;) {
      const string_view text = detail::as_text(memory_.first(size_));
      switch (at_) {
      case state::ended:
        return multipart_event{multipart_event::end};
      case state::begin: {
        // The first boundary has no line before it, unless there is text in front, which is skipped.
        if (text.size() < boundary_.size() + 2) {
          return more();
        }
        const bool here = text.starts_with("--") && text.substr(2, boundary_.size()) == boundary_;
        used_ = here ? boundary_.size() + 2 : 0;
        at_ = here ? state::boundary : state::preamble;
        drop();
        break;
      }
      case state::preamble:
      case state::data: {
        const std::size_t found = find_boundary(text);
        const bool there = found != string_view::npos;
        // The last bytes may be the beginning of a boundary.
        const std::size_t keep = boundary_.size() + 3;
        const std::size_t sure = there ? found : text.size() > keep ? text.size() - keep : 0;
        const bool skip = at_ == state::preamble;
        used_ = there ? found + boundary_.size() + 4 : sure;
        at_ = there ? state::boundary : at_;
        if (sure != 0 && !skip) {
          multipart_event e;
          e.what = multipart_event::content;
          e.data = memory_.first(sure);
          return e;
        }
        if (!there) {
          drop();
          return more();
        }
        drop();
        break;
      }
      case state::boundary: {
        const std::size_t line = text.find("\r\n");
        if (text.starts_with("--")) {
          at_ = state::ended;
          size_ = 0;
          break;
        }
        if (line == string_view::npos && text.size() < 64 + 2) { // spaces, and the line end after them
          return more();
        }
        if (line > 64 || !text.substr(0, line).trim_ascii().empty()) {
          return reloco::unexpected(error::bad_message);
        }
        used_ = line + 2;
        at_ = state::head;
        drop();
        break;
      }
      case state::head: {
        const std::size_t end = text.find("\r\n\r\n");
        if (text.starts_with("\r\n")) {
          return reloco::unexpected(error::bad_message); // no headers, so no name
        }
        if (end == string_view::npos) {
          return more();
        }
        used_ = end + 4;
        at_ = state::data;
        return read_head(text.substr(0, end));
      }
      }
    }
  }
  /** @brief All parts were there. */
  [[nodiscard]] bool ended() const noexcept { return at_ == state::ended; }

private:
  enum class state : std::uint8_t { begin, preamble, boundary, head, data, ended };

  [[nodiscard]] result<multipart_event> more() const noexcept {
    if (size_ == memory_.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return multipart_event{};
  }
  /** @brief Forgets what was used, and moves the rest to the front. */
  void drop() noexcept {
    if (used_ != 0) {
      for (std::size_t i = used_; i < size_; ++i) {
        memory_[i - used_] = memory_[i];
      }
      size_ -= used_;
      used_ = 0;
    }
  }
  /** @brief Where the line end before a boundary is. */
  [[nodiscard]] std::size_t find_boundary(string_view text) const noexcept {
    for (std::size_t from = 0;;) {
      const std::size_t at = text.find("\r\n--", from);
      if (at == string_view::npos || text.size() - at < boundary_.size() + 4) {
        return string_view::npos;
      }
      if (text.substr(at + 4, boundary_.size()) == boundary_) {
        return at;
      }
      from = at + 1;
    }
  }
  [[nodiscard]] static result<multipart_event> read_head(string_view head RELOCO_LIFETIMEBOUND) noexcept {
    result<multipart_event> out{multipart_event()};
    if (auto ok = read_head_into(head, *out); !ok) {
      out = reloco::unexpected(ok.error());
    }
    return out;
  }
  [[nodiscard]] static RELOCO_NOINLINE result<void> read_head_into(string_view head RELOCO_LIFETIME_CAPTURE_BY(e),
                                                                   multipart_event &e) noexcept {
    e.what = multipart_event::part;
    bool named = false;
    while (!head.empty()) {
      const std::size_t end = head.find("\r\n");
      const string_view line = head.substr(0, end);
      head = end == string_view::npos ? string_view() : head.substr(end + 2);
      const std::size_t colon = line.find(':');
      if (colon == string_view::npos || !detail::is_token(line.substr(0, colon))) {
        return reloco::unexpected(error::bad_message);
      }
      const string_view name = line.substr(0, colon);
      const string_view value = line.substr(colon + 1).trim_ascii();
      if (name.eq_ignore_ascii_case(string_view("content-disposition"))) {
        const auto field = detail::find_parameter(value, "name");
        if (named || !field || !value.substr(0, 9).eq_ignore_ascii_case(string_view("form-data"))) {
          return reloco::unexpected(error::bad_message);
        }
        named = true;
        e.name = *field;
        e.filename = detail::find_parameter(value, "filename");
      } else if (name.eq_ignore_ascii_case(string_view("content-type"))) {
        e.type = value;
      }
    }
    if (!named) {
      return reloco::unexpected(error::bad_message);
    }
    return {};
  }

  string_view boundary_;
  span<std::byte> memory_;
  std::size_t size_{0}; // of what is in the memory
  std::size_t used_{0}; // of that, what the last event was about
  state at_{state::begin};
};

/** @brief 32 letters and digits that are in no file. */
class multipart_mark {
public:
  [[nodiscard]] string_view view() const & noexcept RELOCO_LIFETIMEBOUND {
    return string_view(span<const char>(text_));
  }

private:
  template <typename Rng> friend multipart_mark make_multipart_boundary(Rng &random) noexcept;
  array<char, 32> text_{};
};
/** @brief A new boundary for `multipart_writer`, from a generator of `random.hpp`. Nobody should be able to guess it.
 */
template <typename Rng> [[nodiscard]] multipart_mark make_multipart_boundary(Rng &random) noexcept {
  constexpr string_view digits = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
  multipart_mark out;
  for (char &c : out.text_) {
    c = digits[static_cast<std::size_t>(uniform_below(random, digits.size()))];
  }
  return out;
}

/** @brief Writes a form into the caller's bytes; see the file comment. An error is kept until `finish` or `take`. */
class RELOCO_POINTER multipart_writer {
public:
  multipart_writer(span<std::byte> out RELOCO_LIFETIMEBOUND, string_view boundary RELOCO_LIFETIMEBOUND) noexcept
      : out_(out), boundary_(boundary), wrong_(!detail::is_boundary(boundary)) {}

  multipart_writer &field(string_view name, string_view value) & noexcept RELOCO_LIFETIMEBOUND {
    begin(name, nullopt, {});
    put(value.as_bytes());
    return *this;
  }
  multipart_writer &file(string_view name, string_view filename, string_view type,
                         span<const std::byte> data) & noexcept RELOCO_LIFETIMEBOUND {
    begin(name, filename, type);
    put(data);
    return *this;
  }
  /** @brief Begins a file whose bytes are sent next, by the caller, after what `take` gives. The next call ends it. */
  multipart_writer &begin_file(string_view name, string_view filename,
                               string_view type) & noexcept RELOCO_LIFETIMEBOUND {
    begin(name, filename, type);
    return *this;
  }
  /** @brief What was written so far, to be sent; then there is room again. `capacity_exceeded` if something did not
   * fit, `invalid_argument` for a boundary or type that cannot be. */
  [[nodiscard]] result<span<const std::byte>> take() & noexcept {
    if (wrong_ || size_ > out_.size()) {
      return reloco::unexpected(wrong_ ? error::invalid_argument : error::capacity_exceeded);
    }
    const std::size_t n = size_;
    size_ = 0;
    return span<const std::byte>(out_.first(n));
  }
  /** @brief Ends the form, and gives what `take` does. */
  [[nodiscard]] result<span<const std::byte>> finish() & noexcept {
    text(first_ ? string_view("--") : string_view("\r\n--"));
    text(boundary_);
    text("--\r\n");
    return take();
  }
  /** @brief The `Content-Type` header of the request, in @p room: about 60 characters. */
  [[nodiscard]] result<string_view> content_type(span<char> room RELOCO_LIFETIMEBOUND) const noexcept {
    constexpr string_view begin = "multipart/form-data; boundary=\"";
    const std::size_t size = begin.size() + boundary_.size() + 1;
    if (wrong_ || room.size() < size) {
      return reloco::unexpected(wrong_ ? error::invalid_argument : error::capacity_exceeded);
    }
    room.first(begin.size()).copy_from(span<const char>(begin));
    room.subspan(begin.size(), boundary_.size()).copy_from(span<const char>(boundary_));
    room[size - 1] = '"';
    return string_view(span<const char>(room.first(size)));
  }

private:
  void put(span<const std::byte> bytes) noexcept {
    if (size_ <= out_.size() && bytes.size() <= out_.size() - size_) {
      out_.subspan(size_, bytes.size()).copy_from(bytes);
      size_ += bytes.size();
    } else {
      size_ = out_.size() + 1;
    }
  }
  void text(string_view s) noexcept { put(s.as_bytes()); }
  /** @brief As browsers do: what would end the name is written with percent signs. */
  void name(string_view s) noexcept {
    for (std::size_t i = 0; i < s.size(); ++i) {
      text(s[i] == '"'    ? string_view("%22")
           : s[i] == '\r' ? string_view("%0D")
           : s[i] == '\n' ? string_view("%0A")
                          : s.substr(i, 1));
    }
  }
  void begin(string_view field, optional<string_view> filename, string_view type) noexcept {
    text(first_ ? string_view("--") : string_view("\r\n--"));
    first_ = false;
    text(boundary_);
    text("\r\nContent-Disposition: form-data; name=\"");
    name(field);
    if (filename) {
      text("\"; filename=\"");
      name(*filename);
    }
    text("\"\r\n");
    if (!type.empty()) {
      for (const char c : type) {
        wrong_ = wrong_ || c < ' ' || c > '~';
      }
      text("Content-Type: ");
      text(type);
      text("\r\n");
    }
    text("\r\n");
  }

  span<std::byte> out_;
  string_view boundary_;
  std::size_t size_{0};
  bool first_{true};
  bool wrong_;
};

} // namespace reloco::http
