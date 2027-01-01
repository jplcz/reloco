// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file xml.hpp
 * @brief XML 1.0 with namespaces: a strict reader that gives one piece after the other, and a writer. For a whole
 * document at once see `xml_document.hpp`.
 *
 * @code
 * reloco::xml_reader r("<menu><dish price='7'>Soup</dish><dish price='9'>Fish</dish></menu>", alloc);
 * auto menu = r.next_child(0);                                         // result<optional<xml_node>>
 * while (auto dish = r.next_child(1)) {                                // the elements in <menu>
 *   if (!*dish) break;                                                 // no more of them
 *   auto price = r.attribute("price");                                 // optional<xml_text>
 *   if (!r.try_text(name)) break;                                      // appends "Soup"
 * }
 * if (auto end = r.finish(); !end) report(end.error(), r.offset());    // what was wrong, and where
 *
 * reloco::xml_writer w(sink, alloc, 2);                                // indent by two spaces
 * w.declaration().begin("menu").begin("dish").attribute("price", 7).text("Soup").end().end();
 * auto ok = w.finish();
 * @endcode
 *
 * **Nothing recurses.** The elements that are open are in a stack from the allocator that is given; `xml_limits` says
 * how deep it may become, and how many attributes and namespaces there may be. More is `capacity_exceeded`. Besides
 * this stack nothing is allocated: names and texts are views of the document.
 *
 * **Entities are never expanded**, other than `&lt;`, `&gt;`, `&amp;`, `&apos;`, `&quot;` and characters by number. A
 * document can thus neither become larger than it is ("billion laughs") nor have other files read (XXE). `<!DOCTYPE
 * name SYSTEM "...">` is allowed, and nothing is done with it. One with declarations of its own, in `[` and `]`, is
 * `unsupported_operation`, as are names of entities after a `<!DOCTYPE`: without them the text would be another one.
 *
 * The reader is as strict as the standards: Extensible Markup Language 1.0 (fifth edition) and Namespaces in XML 1.0
 * (third edition). All else is `bad_message`. It reads UTF-8; transcode UTF-16 with `utf.hpp`. Another encoding in the
 * declaration is `unsupported_operation`, unless `any_encoding` says that the text was transcoded already.
 *
 * Text comes as it is in the document, as an `xml_text`, which knows what it means: that `&lt;` is `<`, and that lines
 * end with `\n`. Text with a `<![CDATA[...]]>` or a comment in it comes in several pieces; `try_text` puts them
 * together.
 */

#include "allocator.hpp"
#include "array.hpp"
#include "data_event.hpp"
#include "default_allocator.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"
#include "utf.hpp"
#include "vector.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

/** @brief How large a document may be for a reader. */
struct xml_limits {
  std::size_t max_depth{256};      ///< Elements in each other.
  std::size_t max_attributes{256}; ///< Of one element. The time for an element grows with their square.
  std::size_t max_namespaces{256}; ///< Declared at the same time.
  bool any_encoding{false};        ///< The text is UTF-8, whatever its declaration says.
};

namespace detail::xml {

inline constexpr string_view xml_space = "http://www.w3.org/XML/1998/namespace";
inline constexpr string_view xmlns_space = "http://www.w3.org/2000/xmlns/";

[[nodiscard]] constexpr bool is_space(char c) noexcept { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
[[nodiscard]] constexpr bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }
[[nodiscard]] constexpr bool is_letter(char c) noexcept { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
/** @brief Whether a document may have this character in it, directly or by number. */
[[nodiscard]] constexpr bool is_char(char32_t c) noexcept {
  return c >= 0x20 ? c <= 0xD7FF || (c >= 0xE000 && c <= 0xFFFD) || (c >= 0x10000 && c <= 0x10FFFF)
                   : c == '\t' || c == '\n' || c == '\r';
}
/** @brief Whether a name may begin with @p c; the colon, which separates the prefix, is not one of them. */
[[nodiscard]] constexpr bool is_name_start(char32_t c) noexcept {
  if (c < 0x80) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
  }
  return (c >= 0xC0 && c <= 0x2FF && c != 0xD7 && c != 0xF7) || (c >= 0x370 && c <= 0x1FFF && c != 0x37E) ||
         c == 0x200C || c == 0x200D || (c >= 0x2070 && c <= 0x218F) || (c >= 0x2C00 && c <= 0x2FEF) ||
         (c >= 0x3001 && c <= 0xD7FF) || (c >= 0xF900 && c <= 0xFDCF) || (c >= 0xFDF0 && c <= 0xFFFD) ||
         (c >= 0x10000 && c <= 0xEFFFF);
}
[[nodiscard]] constexpr bool is_name_char(char32_t c) noexcept {
  return is_name_start(c) || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == 0xB7 ||
         (c >= 0x300 && c <= 0x36F) || c == 0x203F || c == 0x2040;
}
/** @brief How long the name without a colon is that @p s has at @p at; 0 if there is none. */
[[nodiscard]] constexpr std::size_t name_length(string_view s, std::size_t at) noexcept {
  std::size_t i = at;
  while (i < s.size()) {
    const utf_decoded c = decode_utf8(s, i);
    if (!c.valid || !(i == at ? is_name_start(c.code_point) : is_name_char(c.code_point))) {
      break;
    }
    i += c.length;
  }
  return i - at;
}
/** @brief Whether @p s is a name, with a prefix or without. */
[[nodiscard]] constexpr bool is_qualified_name(string_view s) noexcept {
  const std::size_t first = name_length(s, 0);
  if (first == 0 || first == s.size()) {
    return first != 0;
  }
  const std::size_t second = s[first] == ':' ? name_length(s, first + 1) : 0;
  return second != 0 && first + 1 + second == s.size();
}

/** @brief What a reference such as `&lt;` or `&#x41;` stands for. */
struct reference {
  char32_t code_point{0};
  std::size_t length{0}; ///< 0: it is none.
  bool named{false};     ///< It names an entity that is none of the five which always exist.
};
/** @brief Reads the reference at the `&` at @p at. */
[[nodiscard]] constexpr reference read_reference(string_view s, std::size_t at) noexcept {
  std::size_t i = at + 1;
  if (i < s.size() && s[i] == '#') {
    ++i;
    const bool hexadecimal = i < s.size() && s[i] == 'x';
    i += hexadecimal ? 1U : 0U;
    const std::size_t digits = i;
    std::uint32_t value = 0;
    for (; i < s.size(); ++i) {
      const char c = s[i];
      const char lower = is_letter(c) ? static_cast<char>(static_cast<unsigned char>(c) | 0x20U) : c;
      std::uint32_t digit = 0;
      if (is_digit(c)) {
        digit = static_cast<std::uint32_t>(c - '0');
      } else if (hexadecimal && lower >= 'a' && lower <= 'f') {
        digit = static_cast<std::uint32_t>(lower - 'a') + 10U;
      } else {
        break;
      }
      value = std::min<std::uint32_t>(value * (hexadecimal ? 16U : 10U) + digit, 0x110000U); // too large stays so
    }
    const auto code_point = static_cast<char32_t>(value);
    if (i == digits || i == s.size() || s[i] != ';' || !is_char(code_point)) {
      return {};
    }
    return {code_point, i + 1 - at, false};
  }
  const string_view rest = s.substr(i);
  const std::size_t n = name_length(rest, 0);
  if (n == 0 || n == rest.size() || rest[n] != ';') {
    return {};
  }
  const string_view name = rest.substr(0, n);
  const char32_t c = name == "lt"     ? U'<'
                     : name == "gt"   ? U'>'
                     : name == "amp"  ? U'&'
                     : name == "apos" ? U'\''
                     : name == "quot" ? U'"'
                                      : U'\0';
  return {c, n + 2, c == U'\0'};
}

/** @brief What is not as it is written in a piece of a document. */
enum class reading : std::uint8_t {
  literal,   ///< Nothing.
  lines,     ///< The ends of lines.
  text,      ///< Also references.
  attribute, ///< References, and all white space that is not written as one is a space.
};

} // namespace detail::xml

/** @brief Text of a document, which may still have references such as `&lt;` in it. It is known to be right. */
class RELOCO_POINTER xml_text {
public:
  constexpr xml_text() noexcept = default;

  /** @brief The text, if it is in the document as it is. */
  [[nodiscard]] constexpr optional<string_view> plain() const noexcept {
    return how_ == detail::xml::reading::literal ? optional<string_view>(raw_) : nullopt;
  }
  /** @brief As it is written in the document. */
  [[nodiscard]] constexpr string_view raw() const noexcept { return raw_; }
  /** @brief Whether there is nothing. */
  [[nodiscard]] constexpr bool empty() const noexcept { return raw_.empty(); } // no reference stands for nothing
  /** @brief Whether there is nothing but white space, as between elements that were indented. */
  [[nodiscard]] constexpr bool blank() const noexcept {
    for (std::size_t i = 0; i < raw_.size(); ++i) {
      if (!detail::xml::is_space(raw_[i])) {
        return false;
      }
    }
    return true;
  }

  /** @brief Calls @p f with the pieces of the text, each a `string_view` that is gone afterwards, until it returns
   * false. Whether it never did. */
  template <typename F> constexpr bool each_piece(F f) const noexcept {
    pieces all(*this);
    while (all.next()) {
      if (!f(all.piece())) {
        return false;
      }
    }
    return true;
  }

  /** @brief How many bytes of UTF-8 it has. */
  [[nodiscard]] constexpr std::size_t size() const noexcept {
    std::size_t n = 0;
    each_piece([&n](string_view piece) noexcept {
      n += piece.size();
      return true;
    });
    return n;
  }
  /** @brief Whether it is @p other, however it is written. */
  [[nodiscard]] constexpr bool equals(string_view other) const noexcept {
    std::size_t at = 0;
    const bool same = each_piece([&at, other](string_view piece) noexcept {
      if (!other.substr(at).starts_with(piece)) {
        return false;
      }
      at += piece.size();
      return true;
    });
    return same && at == other.size();
  }
  /** @brief Whether both are the same text, however they are written. */
  [[nodiscard]] constexpr bool equals(const xml_text &other) const noexcept {
    pieces a(*this);
    pieces b(other);
    string_view left;
    string_view right;
    for (;;) {
      if (left.empty()) {
        left = a.next() ? a.piece() : string_view();
      }
      if (right.empty()) {
        right = b.next() ? b.piece() : string_view();
      }
      if (left.empty() || right.empty()) {
        return left.empty() && right.empty();
      }
      const std::size_t n = std::min(left.size(), right.size());
      if (left.substr(0, n) != right.substr(0, n)) {
        return false;
      }
      left = left.substr(n);
      right = right.substr(n);
    }
  }
  friend constexpr bool operator==(const xml_text &a, string_view b) noexcept { return a.equals(b); }
  friend constexpr bool operator!=(const xml_text &a, string_view b) noexcept { return !a.equals(b); }

  /** @brief Appends it to @p out. */
  [[nodiscard]] result<void> try_append_to(string &out) const noexcept {
    result<void> status{};
    each_piece([&out, &status](string_view piece) noexcept {
      status = out.try_append(piece);
      return status.has_value();
    });
    return status;
  }
  /** @brief Copies it to @p out, which has room for it (`out_of_bounds`); how many bytes it has. */
  [[nodiscard]] result<std::size_t> copy_to(span<char> out) const noexcept {
    std::size_t at = 0;
    const bool all = each_piece([&at, out](string_view piece) noexcept {
      if (piece.size() > out.size() - at) {
        return false;
      }
      out.subspan(at, piece.size()).copy_from(span<const char>(piece));
      at += piece.size();
      return true;
    });
    if (!all) {
      return reloco::unexpected(error::out_of_bounds);
    }
    return at;
  }

private:
  friend class xml_reader;
  /** @brief The pieces one after the other. Each is there until `next` is called again. */
  class RELOCO_POINTER pieces {
  public:
    constexpr explicit pieces(const xml_text &of) noexcept : raw_(of.raw_), how_(of.how_) {}
    [[nodiscard]] constexpr bool next() noexcept {
      using detail::xml::reading;
      const std::size_t from = at_;
      while (at_ < raw_.size() && !is_special(raw_[at_])) {
        ++at_;
      }
      decoded_ = at_ == from;
      if (!decoded_) {
        part_ = raw_.substr(from, at_ - from);
        return true;
      }
      if (at_ == raw_.size()) {
        return false;
      }
      if (raw_[at_] == '&') {
        const detail::xml::reference r = detail::xml::read_reference(raw_, at_);
        one_ = encode_utf8(r.code_point);
        at_ += std::max<std::size_t>(r.length, 1);
      } else {
        one_ = encode_utf8(how_ == reading::attribute ? U' ' : U'\n');
        at_ += raw_.substr(at_).starts_with("\r\n") ? 2U : 1U;
      }
      return true;
    }
    [[nodiscard]] constexpr string_view piece() const noexcept RELOCO_LIFETIMEBOUND {
      return decoded_ ? one_.view() : part_;
    }

  private:
    /** @brief Whether @p c is not as it is written. */
    [[nodiscard]] constexpr bool is_special(char c) const noexcept {
      using detail::xml::reading;
      switch (c) {
      case '&':
        return how_ == reading::text || how_ == reading::attribute;
      case '\r':
        return how_ != reading::literal;
      case '\n':
      case '\t':
        return how_ == reading::attribute;
      default:
        return false;
      }
    }
    string_view raw_;
    string_view part_;
    utf8_encoded one_{};
    std::size_t at_{0};
    detail::xml::reading how_;
    bool decoded_{false};
  };
  constexpr xml_text(string_view raw RELOCO_LIFETIMEBOUND, detail::xml::reading how) noexcept : raw_(raw), how_(how) {}

  string_view raw_;
  detail::xml::reading how_{detail::xml::reading::literal};
};

/** @brief The name of an element or an attribute. */
struct RELOCO_POINTER xml_name {
  string_view prefix{}; ///< As written, `a` of `a:b`. It means nothing by itself; compare `space`.
  string_view local{};  ///< `b` of `a:b`.
  xml_text space{};     ///< The namespace, or nothing.
  /** @brief A number for the namespace: 0 for none, 1 for that of `xml:`, and then 2 for the first one that the
   * document declares, and so on. Names that are there at the same time have the same number if, and only if, they are
   * in the same namespace. One that is declared again after the end of its element has another one. */
  std::size_t space_number{0};

  /** @brief Whether it is @p name in the namespace @p space_name. */
  [[nodiscard]] constexpr bool is(string_view space_name, string_view name) const noexcept {
    return local == name && space.equals(space_name);
  }
  /** @brief Whether it is @p name without a namespace. */
  [[nodiscard]] constexpr bool is(string_view name) const noexcept { return local == name && space.empty(); }
};
/** @brief An attribute, but for declarations of namespaces. */
struct RELOCO_POINTER xml_attribute {
  xml_name name{};
  xml_text value{};
};
/** @brief A declaration of a namespace, `xmlns:prefix="space"`. */
struct RELOCO_POINTER xml_namespace {
  string_view prefix{};        ///< Nothing for the one of names without a prefix.
  xml_text space{};            ///< Nothing if such names are in none any more.
  std::size_t space_number{0}; ///< As in `xml_name`.
};

/** @brief What a reader gives. */
enum class xml_kind : std::uint8_t {
  end, ///< Of the document.
  start_element,
  end_element, ///< Also for `<a/>`.
  text,
  comment,
  instruction, ///< `<?name text?>`
};
/** @brief A piece of a document. */
struct RELOCO_POINTER xml_node {
  xml_kind kind{xml_kind::end};
  bool cdata{false};    ///< Text in `<![CDATA[...]]>`.
  xml_name name{};      ///< Of an element or an instruction.
  xml_text text{};      ///< Also that of a comment or an instruction.
  std::size_t depth{0}; ///< In how many elements it is; 0 for the root.
};
/** @brief What a `<!DOCTYPE` says. */
struct RELOCO_POINTER xml_doctype {
  string_view name{};
  string_view public_id{};
  string_view system_id{};
};

/** @brief Reads a document piece by piece; see the file comment. */
class RELOCO_OWNER xml_reader {
public:
  explicit xml_reader(string_view text RELOCO_LIFETIMEBOUND, allocator_ref alloc RELOCO_LIFETIMEBOUND,
                      xml_limits limits = {}) noexcept
      : text_(text), limits_(limits), open_(alloc), attributes_(alloc), spaces_(alloc) {}
  explicit xml_reader(string_view text RELOCO_LIFETIMEBOUND) noexcept : xml_reader(text, default_allocator()) {}

  /** @brief The next piece; `xml_kind::end` at the end, again and again. An error is final. */
  [[nodiscard]] RELOCO_LT_RETURN(input) result<xml_node> next() noexcept {
    if (failed_) {
      return reloco::unexpected(*failed_);
    }
    attributes_.clear();
    declared_ = spaces_.size();
    auto r = read();
    if (!r) {
      failed_ = r.error();
    }
    return r;
  }

  /** @brief The next element at @p depth, in the same one as the last: 0 is the root, 1 what is in it. It passes over
   * all else, also over what was not read of the last one. Nothing if there are no more, whereupon the end of the
   * element that they are in was read. `invalid_state` if the root has to be read first. */
  [[nodiscard]] RELOCO_LT_RETURN(input) result<optional<xml_node>> next_child(std::size_t depth) noexcept {
    if (depth != 0 && !had_root_ && !failed_) {
      return reloco::unexpected(error::invalid_state);
    }
    while (open_.size() >= depth) {
      RELOCO_ASSIGN_OR_RETURN(const xml_node node, next());
      if (node.kind == xml_kind::end) {
        break;
      }
      if (node.kind == xml_kind::start_element && node.depth == depth) {
        return optional<xml_node>(node);
      }
    }
    if (failed_) {
      return reloco::unexpected(*failed_);
    }
    return optional<xml_node>();
  }
  /** @brief Reads to the end of the innermost element that is open, and that, too. */
  [[nodiscard]] result<void> skip() noexcept { return rest_of_element({}); }
  /** @brief As `skip`, and appends all text in the element to @p out, also that of the elements in it. */
  [[nodiscard]] result<void> try_text(string &out) noexcept { return rest_of_element(out); }
  /** @brief Reads to the end of the document; an error if anything in it is wrong. */
  [[nodiscard]] result<void> finish() noexcept {
    for (;;) {
      RELOCO_ASSIGN_OR_RETURN(const xml_node node, next());
      if (node.kind == xml_kind::end) {
        return {};
      }
    }
  }

  /** @brief The attributes of the element that `next` just gave. */
  [[nodiscard]] span<const xml_attribute> attributes() const noexcept RELOCO_LIFETIMEBOUND { return attributes_; }
  /** @brief The one with @p name and no namespace. */
  [[nodiscard]] RELOCO_LT_RETURN(input) optional<xml_text> attribute(string_view name) const noexcept {
    return attribute({}, name);
  }
  [[nodiscard]] RELOCO_LT_RETURN(input) optional<xml_text> attribute(string_view space,
                                                                     string_view name) const noexcept {
    for (const xml_attribute &a : attributes_) {
      if (a.name.is(space, name)) {
        return a.value;
      }
    }
    return nullopt;
  }
  /** @brief The namespaces that the element declares which `next` just gave. */
  [[nodiscard]] span<const xml_namespace> declarations() const noexcept RELOCO_LIFETIMEBOUND {
    return span<const xml_namespace>(spaces_).subspan(declared_);
  }
  /** @brief The namespace that @p prefix stands for here, for values that have such names in them. */
  [[nodiscard]] RELOCO_LT_RETURN(input) optional<xml_text> find_namespace(string_view prefix) const noexcept {
    const optional<xml_namespace> found = look_up(prefix);
    return found && !found->space.empty() ? optional<xml_text>(found->space) : nullopt;
  }

  /** @brief How many elements are open. */
  [[nodiscard]] std::size_t depth() const noexcept { return open_.size(); }
  /** @brief How much was read; after an error, where it is. */
  [[nodiscard]] constexpr std::size_t offset() const noexcept { return pos_; }
  /** @brief The line, from 1, of `offset`; it counts from the beginning. */
  [[nodiscard]] constexpr std::size_t line() const noexcept {
    std::size_t n = 1;
    for (std::size_t i = 0; i < pos_ && i < text_.size(); ++i) {
      n += text_[i] == '\n' || (text_[i] == '\r' && (i + 1 == text_.size() || text_[i + 1] != '\n')) ? 1U : 0U;
    }
    return n;
  }
  /** @brief The `<!DOCTYPE`, if there was one. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr optional<xml_doctype> doctype() const noexcept { return doctype_; }

private:
  using reading = detail::xml::reading;

  /** @brief An element that is open. */
  struct RELOCO_POINTER element {
    string_view written{}; // the whole name, which its end has to have, too
    xml_name name{};
    std::size_t spaces{0}; // how many namespaces there were before it
  };
  /** @brief A name as it is written. */
  struct RELOCO_POINTER qualified {
    string_view written{};
    string_view prefix{};
    string_view local{};
  };

  [[nodiscard]] static auto wrong() noexcept { return reloco::unexpected(error::bad_message); }
  [[nodiscard]] constexpr bool at(string_view what) const noexcept { return text_.substr(pos_).starts_with(what); }
  [[nodiscard]] constexpr bool take(string_view what) noexcept {
    const bool there = at(what);
    pos_ += there ? what.size() : 0U;
    return there;
  }
  /** @brief Passes over white space; whether there was any. */
  constexpr bool space() noexcept {
    const std::size_t from = pos_;
    while (pos_ < text_.size() && detail::xml::is_space(text_[pos_])) {
      ++pos_;
    }
    return pos_ != from;
  }
  /** @brief A name without a colon. */
  [[nodiscard]] result<string_view> simple_name() noexcept {
    const std::size_t from = pos_;
    pos_ += detail::xml::name_length(text_, pos_);
    if (pos_ == from) {
      return wrong();
    }
    return text_.substr(from, pos_ - from);
  }
  [[nodiscard]] result<qualified> name() noexcept {
    const std::size_t from = pos_;
    qualified out;
    RELOCO_ASSIGN_OR_RETURN(out.local, simple_name());
    if (take(":")) {
      out.prefix = out.local;
      RELOCO_ASSIGN_OR_RETURN(out.local, simple_name());
    }
    out.written = text_.substr(from, pos_ - from);
    return out;
  }
  /** @brief Passes over one character, if a document may have it. */
  [[nodiscard]] bool character() noexcept {
    const auto c = static_cast<unsigned char>(text_[pos_]);
    if (c < 0x80U) {
      pos_ += detail::xml::is_char(c) ? 1U : 0U;
      return detail::xml::is_char(c);
    }
    const utf_decoded d = decode_utf8(text_, pos_);
    const bool good = d.valid && detail::xml::is_char(d.code_point);
    pos_ += good ? d.length : 0U;
    return good;
  }
  /** @brief Passes over a reference; why not, if it is none. */
  [[nodiscard]] result<void> reference() noexcept {
    const detail::xml::reference r = detail::xml::read_reference(text_, pos_);
    if (r.length == 0 || r.named) {
      return reloco::unexpected(r.named && doctype_ ? error::unsupported_operation : error::bad_message);
    }
    pos_ += r.length;
    return {};
  }
  /** @brief All until @p end, which is passed over; only the ends of lines are not as they are written. */
  [[nodiscard]] result<xml_text> until(string_view end) noexcept {
    const std::size_t from = pos_;
    bool lines = false;
    while (!at(end)) {
      if (pos_ == text_.size()) {
        return wrong();
      }
      lines = lines || text_[pos_] == '\r';
      if (!character()) {
        return wrong();
      }
    }
    const string_view raw = text_.substr(from, pos_ - from);
    pos_ += end.size();
    return xml_text(raw, lines ? reading::lines : reading::literal);
  }
  /** @brief Something in quotes, as it is. */
  [[nodiscard]] result<string_view> quoted() noexcept {
    const char quote = pos_ < text_.size() ? text_[pos_] : '\0';
    if (quote != '"' && quote != '\'') {
      return wrong();
    }
    ++pos_;
    RELOCO_ASSIGN_OR_RETURN(const xml_text all, until(quote == '"' ? "\"" : "'"));
    return all.raw();
  }

  [[nodiscard]] result<xml_node> read() noexcept {
    if (!begun_) {
      begun_ = true;
      (void)take("\xEF\xBB\xBF");
      if (at("<?xml") && pos_ + 5 < text_.size() && detail::xml::is_space(text_[pos_ + 5])) {
        RELOCO_RETURN_IF_ERROR(declaration());
      }
    }
    if (empty_element_) {
      empty_element_ = false;
      return close();
    }
    while (pos_ < text_.size()) {
      if (text_[pos_] == '<') {
        RELOCO_ASSIGN_OR_RETURN(const optional<xml_node> node, markup());
        if (node) {
          return *node;
        }
      } else if (!open_.empty()) {
        return content();
      } else if (!space()) {
        return wrong(); // text that is in no element
      }
    }
    if (!had_root_ || !open_.empty()) {
      return wrong();
    }
    return xml_node{};
  }

  /** @brief `<?xml version="1.0" encoding="UTF-8" standalone="yes"?>` */
  [[nodiscard]] result<void> declaration() noexcept {
    pos_ += 5;
    RELOCO_ASSIGN_OR_RETURN(const optional<string_view> version, parameter("version"));
    if (!version || version->size() < 3 || !version->starts_with("1.")) {
      return wrong();
    }
    for (std::size_t i = 2; i < version->size(); ++i) {
      if (!detail::xml::is_digit((*version)[i])) {
        return wrong();
      }
    }
    RELOCO_ASSIGN_OR_RETURN(const optional<string_view> encoding, parameter("encoding"));
    if (encoding) {
      if (encoding->empty() || !detail::xml::is_letter((*encoding)[0])) {
        return wrong();
      }
      for (std::size_t i = 1; i < encoding->size(); ++i) {
        const char c = (*encoding)[i];
        if (!detail::xml::is_letter(c) && !detail::xml::is_digit(c) && c != '.' && c != '_' && c != '-') {
          return wrong();
        }
      }
      if (!limits_.any_encoding && !is_ignoring_case(*encoding, "utf-8") && !is_ignoring_case(*encoding, "us-ascii")) {
        return reloco::unexpected(error::unsupported_operation);
      }
    }
    RELOCO_ASSIGN_OR_RETURN(const optional<string_view> standalone, parameter("standalone"));
    if (standalone && *standalone != "yes" && *standalone != "no") {
      return wrong();
    }
    (void)space();
    if (!take("?>")) {
      return wrong();
    }
    return {};
  }
  /** @brief White space, @p name, `=` and its value; nothing, if it is not @p name that comes. */
  [[nodiscard]] result<optional<string_view>> parameter(string_view name) noexcept {
    const std::size_t from = pos_;
    if (!space() || !take(name)) {
      pos_ = from;
      return optional<string_view>();
    }
    RELOCO_RETURN_IF_ERROR(equals_sign());
    RELOCO_ASSIGN_OR_RETURN(const string_view value, quoted());
    return optional<string_view>(value);
  }
  [[nodiscard]] result<void> equals_sign() noexcept {
    (void)space();
    if (!take("=")) {
      return wrong();
    }
    (void)space();
    return {};
  }
  [[nodiscard]] static constexpr bool is_ignoring_case(string_view s, string_view lower) noexcept {
    bool same = s.size() == lower.size();
    for (std::size_t i = 0; same && i < s.size(); ++i) {
      const char c = s[i];
      same = (c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c) == lower[i];
    }
    return same;
  }

  /** @brief What begins with `<`; nothing for a `<!DOCTYPE`. */
  [[nodiscard]] result<optional<xml_node>> markup() noexcept {
    xml_node node;
    node.depth = open_.size();
    if (take("</")) {
      RELOCO_ASSIGN_OR_RETURN(node, end_tag());
    } else if (take("<?")) {
      node.kind = xml_kind::instruction;
      RELOCO_ASSIGN_OR_RETURN(node.name.local, simple_name());
      if (is_ignoring_case(node.name.local, "xml")) {
        return wrong();
      }
      if (!space() && !at("?>")) {
        return wrong();
      }
      RELOCO_ASSIGN_OR_RETURN(node.text, until("?>"));
    } else if (take("<!--")) {
      node.kind = xml_kind::comment;
      RELOCO_ASSIGN_OR_RETURN(node.text, until("--"));
      if (!take(">")) {
        return wrong();
      }
    } else if (!open_.empty() && take("<![CDATA[")) {
      node.kind = xml_kind::text;
      node.cdata = true;
      RELOCO_ASSIGN_OR_RETURN(node.text, until("]]>"));
    } else if (!had_root_ && !doctype_ && take("<!DOCTYPE")) {
      RELOCO_RETURN_IF_ERROR(document_type());
      return optional<xml_node>();
    } else if (!had_root_ || !open_.empty()) {
      RELOCO_ASSIGN_OR_RETURN(node, start_tag());
    } else {
      return wrong(); // a second root
    }
    return optional<xml_node>(node);
  }

  [[nodiscard]] result<void> document_type() noexcept {
    xml_doctype type;
    if (!space()) {
      return wrong();
    }
    RELOCO_ASSIGN_OR_RETURN(const qualified root, name());
    type.name = root.written;
    if (space() && !at("[") && !at(">")) {
      const bool is_public = take("PUBLIC");
      if ((!is_public && !take("SYSTEM")) || !space()) {
        return wrong();
      }
      if (is_public) {
        RELOCO_ASSIGN_OR_RETURN(type.public_id, quoted());
        for (std::size_t i = 0; i < type.public_id.size(); ++i) {
          const char c = type.public_id[i];
          if (!detail::xml::is_letter(c) && !detail::xml::is_digit(c) &&
              !string_view(" \r\n-'()+,./:=?;!*#@$_%").contains(c)) {
            return wrong();
          }
        }
        if (!space()) {
          return wrong();
        }
      }
      RELOCO_ASSIGN_OR_RETURN(type.system_id, quoted());
      (void)space();
    }
    if (at("[")) {
      return reloco::unexpected(error::unsupported_operation);
    }
    if (!take(">")) {
      return wrong();
    }
    doctype_ = type;
    return {};
  }

  /** @brief Text until the next `<`. */
  [[nodiscard]] result<xml_node> content() noexcept {
    const std::size_t from = pos_;
    bool plain = true;
    while (pos_ < text_.size() && text_[pos_] != '<') {
      const char c = text_[pos_];
      if (c == '&') {
        plain = false;
        RELOCO_RETURN_IF_ERROR(reference());
        continue;
      }
      if (c == ']' && at("]]>")) {
        return wrong();
      }
      plain = plain && c != '\r';
      if (!character()) {
        return wrong();
      }
    }
    xml_node node;
    node.kind = xml_kind::text;
    node.depth = open_.size();
    node.text = xml_text(text_.substr(from, pos_ - from), plain ? reading::literal : reading::text);
    return node;
  }

  /** @brief The value of an attribute, in its quotes. */
  [[nodiscard]] result<xml_text> attribute_value() noexcept {
    const char quote = pos_ < text_.size() ? text_[pos_] : '\0';
    if (quote != '"' && quote != '\'') {
      return wrong();
    }
    ++pos_;
    const std::size_t from = pos_;
    bool plain = true;
    for (;;) {
      if (pos_ == text_.size() || text_[pos_] == '<') {
        return wrong();
      }
      const char c = text_[pos_];
      if (c == quote) {
        break;
      }
      if (c == '&') {
        plain = false;
        RELOCO_RETURN_IF_ERROR(reference());
        continue;
      }
      plain = plain && (c == ' ' || !detail::xml::is_space(c));
      if (!character()) {
        return wrong();
      }
    }
    const string_view raw = text_.substr(from, pos_ - from);
    ++pos_;
    return xml_text(raw, plain ? reading::literal : reading::attribute);
  }

  [[nodiscard]] result<xml_node> start_tag() noexcept {
    const std::size_t from = pos_;
    ++pos_;
    RELOCO_ASSIGN_OR_RETURN(const qualified tag, name());
    for (;;) {
      const bool spaced = space();
      empty_element_ = take("/>");
      if (empty_element_ || take(">")) {
        break;
      }
      if (!spaced) {
        return wrong();
      }
      RELOCO_RETURN_IF_ERROR(one_attribute());
    }
    const std::size_t end = pos_;
    pos_ = from; // where the element is, if its names mean nothing
    if (open_.size() >= limits_.max_depth) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    element e;
    e.written = tag.written;
    e.spaces = declared_;
    e.name.prefix = tag.prefix;
    e.name.local = tag.local;
    RELOCO_RETURN_IF_ERROR(resolve(e.name, true));
    RELOCO_RETURN_IF_ERROR(resolve_attributes());
    RELOCO_RETURN_IF_ERROR(open_.try_push_back(e));
    pos_ = end;
    had_root_ = true;
    xml_node node;
    node.kind = xml_kind::start_element;
    node.name = e.name;
    node.depth = open_.size() - 1;
    return node;
  }
  /** @brief Reads an attribute, which is among `attributes_` or `spaces_` then. */
  [[nodiscard]] result<void> one_attribute() noexcept {
    const std::size_t from = pos_;
    RELOCO_ASSIGN_OR_RETURN(const qualified q, name());
    RELOCO_RETURN_IF_ERROR(equals_sign());
    RELOCO_ASSIGN_OR_RETURN(const xml_text value, attribute_value());
    if (q.prefix == "xmlns" || (q.prefix.empty() && q.local == "xmlns")) {
      const string_view prefix = q.prefix.empty() ? string_view() : q.local;
      if (!may_declare(prefix, value) || is_declared_twice(prefix)) {
        pos_ = from;
        return wrong();
      }
      if (spaces_.size() >= limits_.max_namespaces) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      xml_namespace space;
      space.prefix = prefix;
      space.space = value;
      space.space_number = number_of(value);
      return spaces_.try_push_back(space);
    }
    if (attributes_.size() >= limits_.max_attributes) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    xml_attribute a;
    a.name.prefix = q.prefix;
    a.name.local = q.local;
    a.value = value;
    return attributes_.try_push_back(a);
  }
  /** @brief What Namespaces in XML forbids: another meaning for `xml` and `xmlns`, and a prefix that means nothing. */
  [[nodiscard]] static bool may_declare(string_view prefix, const xml_text &space) noexcept {
    const bool is_xml = space == detail::xml::xml_space;
    if (prefix == "xml") {
      return is_xml;
    }
    return !is_xml && prefix != "xmlns" && space != detail::xml::xmlns_space && (prefix.empty() || !space.empty());
  }
  [[nodiscard]] bool is_declared_twice(string_view prefix) const noexcept {
    for (const xml_namespace &s : declarations()) {
      if (s.prefix == prefix) {
        return true;
      }
    }
    return false;
  }
  /** @brief The number for the namespace @p space: that of one which is declared already if it is the same. Names are
   * only compared by these numbers. To compare the namespaces of any two attributes would take a time that grows with
   * the square of their number, for each element, and with the length of what is declared only once. */
  [[nodiscard]] std::size_t number_of(const xml_text &space) noexcept {
    if (space.empty()) {
      return 0;
    }
    if (space == detail::xml::xml_space) {
      return 1;
    }
    for (const xml_namespace &s : spaces_) {
      if (s.space.equals(space)) {
        return s.space_number;
      }
    }
    return next_number_++;
  }
  [[nodiscard]] optional<xml_namespace> look_up(string_view prefix) const noexcept {
    const span<const xml_namespace> all(spaces_);
    for (std::size_t i = all.size(); i != 0; --i) {
      if (all[i - 1].prefix == prefix) {
        return all[i - 1];
      }
    }
    if (prefix == "xml") {
      xml_namespace always;
      always.prefix = "xml";
      always.space = xml_text(detail::xml::xml_space, reading::literal);
      always.space_number = 1;
      return always;
    }
    return nullopt;
  }
  /** @brief Finds the namespace of @p name. One without a prefix is in the default one only if it is of an element. */
  [[nodiscard]] result<void> resolve(xml_name &name, bool of_element) const noexcept {
    if (name.prefix.empty() && !of_element) {
      return {};
    }
    const optional<xml_namespace> found = look_up(name.prefix);
    if (!found) {
      return name.prefix.empty() ? result<void>() : result<void>(wrong());
    }
    name.space = found->space;
    name.space_number = found->space_number;
    return {};
  }
  /** @brief Finds the namespaces of all attributes, none of which may be there twice. */
  [[nodiscard]] result<void> resolve_attributes() noexcept {
    for (std::size_t i = 0; i < attributes_.size(); ++i) {
      xml_name name = attributes_[i].name;
      RELOCO_RETURN_IF_ERROR(resolve(name, false));
      attributes_[i].name = name;
      for (std::size_t k = 0; k < i; ++k) {
        const xml_name &other = attributes_[k].name;
        if (other.local == name.local && (other.space_number == name.space_number)) {
          return wrong();
        }
      }
    }
    return {};
  }
  /** @brief After `</`. */
  [[nodiscard]] result<xml_node> end_tag() noexcept {
    const std::size_t from = pos_ - 2;
    RELOCO_ASSIGN_OR_RETURN(const qualified tag, name());
    (void)space();
    if (!take(">")) {
      return wrong();
    }
    if (open_.empty() || open_[open_.size() - 1].written != tag.written) {
      pos_ = from;
      return wrong();
    }
    return close();
  }
  /** @brief Closes the innermost element. */
  [[nodiscard]] result<xml_node> close() noexcept {
    const element e = open_[open_.size() - 1];
    RELOCO_RETURN_IF_ERROR(open_.try_pop_back());
    spaces_.truncate(e.spaces);
    declared_ = e.spaces;
    xml_node node;
    node.kind = xml_kind::end_element;
    node.name = e.name;
    node.depth = open_.size();
    return node;
  }
  [[nodiscard]] result<void> rest_of_element(optional<string &> out) noexcept {
    const std::size_t level = open_.size();
    while (open_.size() >= level && level != 0) {
      RELOCO_ASSIGN_OR_RETURN(const xml_node node, next());
      if (out && node.kind == xml_kind::text) {
        RELOCO_RETURN_IF_ERROR(node.text.try_append_to(*out));
      }
    }
    return {};
  }

  string_view text_ RELOCO_LT(input);
  std::size_t pos_{0};
  xml_limits limits_;
  vector<element> open_ RELOCO_LT(input);
  vector<xml_attribute> attributes_ RELOCO_LT(input);
  vector<xml_namespace> spaces_ RELOCO_LT(input);
  std::size_t declared_{0}; // those from here on are of the element that was given last
  std::size_t next_number_{2};
  optional<xml_doctype> doctype_ RELOCO_LT(input);
  optional<error> failed_;
  bool begun_{false};
  bool had_root_{false};
  bool empty_element_{false}; // the end of `<a/>` comes next
};

namespace detail::xml {

/** @brief Where a writer writes to, and the first error. */
class RELOCO_POINTER output {
public:
  explicit output(data_sink sink RELOCO_LIFETIMEBOUND) noexcept : sink_(sink) {}

  void check(const result<void> &r) noexcept {
    if (status_ && !r) {
      status_ = r;
    }
  }
  /** @brief Whether all was good so far, and this, too; otherwise it is @p e. */
  [[nodiscard]] bool allow(bool good, error e) noexcept {
    if (status_ && !good) {
      status_ = reloco::unexpected(e);
    }
    return status_.has_value();
  }
  void put(string_view s) noexcept {
    if (status_ && !s.empty()) {
      status_ = sink_(s.as_bytes());
    }
  }
  [[nodiscard]] const result<void> &status() const noexcept RELOCO_LIFETIMEBOUND { return status_; }

private:
  data_sink sink_;
  result<void> status_{};
};

} // namespace detail::xml

/** @brief Writes a document to a `data_sink`. Calls can be chained; the first error stays until `finish`. */
class RELOCO_OWNER xml_writer {
public:
  /** @brief With @p indent not negative, each element that has no text beside it is in a line of its own, by so many
   * spaces further in than the one that it is in. The names of the elements that are open are kept in @p alloc. */
  explicit xml_writer(data_sink sink RELOCO_LIFETIMEBOUND, allocator_ref alloc RELOCO_LIFETIMEBOUND,
                      int indent = -1) noexcept
      : out_(sink), names_(alloc), open_(alloc), indent_(indent) {}
  explicit xml_writer(data_sink sink RELOCO_LIFETIMEBOUND) noexcept : xml_writer(sink, default_allocator()) {}

  /** @brief `<?xml version="1.0" encoding="UTF-8"?>`; only at the beginning. */
  xml_writer &declaration() noexcept RELOCO_LIFETIMEBOUND {
    if (allow(!begun_)) {
      begun_ = true;
      out_.put("<?xml version=\"1.0\" encoding=\"UTF-8\"?>");
    }
    return *this;
  }
  /** @brief Begins an element with @p name, written as it is: `svg` or `svg:path`. Its namespace is declared as an
   * attribute, such as `xmlns:svg`. */
  xml_writer &begin(string_view name) noexcept RELOCO_LIFETIMEBOUND {
    if (!allow(!open_.empty() || !had_root_) || !valid(detail::xml::is_qualified_name(name))) {
      return *this;
    }
    before_item();
    had_root_ = true;
    level l;
    l.name = names_.size();
    l.name_end = l.name + name.size();
    out_.check(names_.try_append(name));
    out_.check(open_.try_push_back(l));
    out_.put("<");
    out_.put(name);
    tag_open_ = true;
    return *this;
  }
  /** @brief An attribute of the element that was begun last, before anything that is in it; each name only once. */
  xml_writer &attribute(string_view name, string_view value) noexcept RELOCO_LIFETIMEBOUND {
    if (!allow(tag_open_) || !valid(detail::xml::is_qualified_name(name) && !is_there(name))) {
      return *this;
    }
    out_.check(names_.try_append_all(string_view(" "), name));
    out_.put(" ");
    out_.put(name);
    out_.put("=\"");
    escaped(value, true);
    out_.put("\"");
    return *this;
  }
  template <typename I, std::enable_if_t<std::is_integral_v<I>, int> = 0>
  xml_writer &attribute(string_view name, I value) noexcept RELOCO_LIFETIMEBOUND {
    digits room{};
    return attribute(name, written(value, room));
  }
  /** @brief Text in an element. */
  xml_writer &text(string_view value) noexcept RELOCO_LIFETIMEBOUND {
    if (allow(!open_.empty())) {
      close_tag();
      current().mixed = true;
      escaped(value, false);
    }
    return *this;
  }
  template <typename I, std::enable_if_t<std::is_integral_v<I>, int> = 0>
  xml_writer &text(I value) noexcept RELOCO_LIFETIMEBOUND {
    digits room{};
    return text(written(value, room));
  }
  /** @brief An element with nothing but @p value in it. */
  xml_writer &element(string_view name, string_view value) noexcept RELOCO_LIFETIMEBOUND {
    return begin(name).text(value).end();
  }
  template <typename I, std::enable_if_t<std::is_integral_v<I>, int> = 0>
  xml_writer &element(string_view name, I value) noexcept RELOCO_LIFETIMEBOUND {
    return begin(name).text(value).end();
  }
  /** @brief A comment, which has no `--` in it and does not end with `-`. */
  xml_writer &comment(string_view value) noexcept RELOCO_LIFETIMEBOUND {
    if (valid(!value.contains("--") && !value.ends_with('-') && is_text(value))) {
      before_item();
      out_.put("<!--");
      out_.put(value);
      out_.put("-->");
    }
    return *this;
  }
  /** @brief `<?name value?>` */
  xml_writer &instruction(string_view name, string_view value = {}) noexcept RELOCO_LIFETIMEBOUND {
    const bool is_xml = name.size() == 3 && (name[0] == 'x' || name[0] == 'X') && (name[1] == 'm' || name[1] == 'M') &&
                        (name[2] == 'l' || name[2] == 'L');
    if (valid(!is_xml && !name.empty() && detail::xml::name_length(name, 0) == name.size() && !value.contains("?>") &&
              is_text(value) && (value.empty() || !detail::xml::is_space(value[0])))) {
      before_item();
      out_.put("<?");
      out_.put(name);
      out_.put(value.empty() ? "" : " ");
      out_.put(value);
      out_.put("?>");
    }
    return *this;
  }
  /** @brief Ends the innermost element. */
  xml_writer &end() noexcept RELOCO_LIFETIMEBOUND {
    if (!allow(!open_.empty())) {
      return *this;
    }
    const level l = current();
    out_.check(open_.try_pop_back());
    if (tag_open_) {
      tag_open_ = false;
      out_.put("/>");
    } else {
      if (!l.mixed) {
        new_line();
      }
      out_.put("</");
      out_.put(names_.view().substr(l.name, l.name_end - l.name));
      out_.put(">");
    }
    out_.check(names_.try_resize(l.name));
    return *this;
  }

  /** @brief The first error, or `invalid_state` if an element is open or there was none. */
  [[nodiscard]] result<void> finish() const noexcept {
    if (out_.status() && (!open_.empty() || !had_root_)) {
      return reloco::unexpected(error::invalid_state);
    }
    return out_.status();
  }
  /** @brief The first error so far: `invalid_state` for what has no place there, `invalid_argument` for a wrong name or
   * a character that XML cannot have, such as most control characters, or what the sink or the allocator says. */
  [[nodiscard]] result<void> status() const noexcept { return out_.status(); }

private:
  /** @brief An element that is open. Its name and those of its attributes, with spaces between them, are in `names_`.
   */
  struct level {
    std::size_t name{0};
    std::size_t name_end{0};
    bool mixed{false}; // has text, so that white space would mean something
  };
  using digits = array<char, 20>;

  [[nodiscard]] level &current() noexcept RELOCO_LIFETIMEBOUND { return open_[open_.size() - 1]; }
  [[nodiscard]] bool allow(bool good) noexcept { return out_.allow(good, error::invalid_state); }
  [[nodiscard]] bool valid(bool good) noexcept { return out_.allow(good, error::invalid_argument); }
  void close_tag() noexcept {
    if (tag_open_) {
      tag_open_ = false;
      out_.put(">");
    }
  }
  void new_line() noexcept {
    if (indent_ < 0) {
      return;
    }
    out_.put("\n");
    const string_view spaces = "                ";
    for (std::size_t n = open_.size() * static_cast<std::size_t>(indent_); n != 0 && out_.status();) {
      const std::size_t some = std::min(n, spaces.size());
      out_.put(spaces.substr(0, some));
      n -= some;
    }
  }
  /** @brief Before an element, a comment or an instruction. */
  void before_item() noexcept {
    close_tag();
    if (begun_ && (open_.empty() || !current().mixed)) {
      new_line();
    }
    begun_ = true;
  }
  [[nodiscard]] bool is_there(string_view attribute) const noexcept {
    string_view rest = names_.view().substr(open_[open_.size() - 1].name_end);
    while (!rest.empty()) { // " a b c"
      rest = rest.substr(1);
      std::size_t n = 0;
      while (n < rest.size() && rest[n] != ' ') {
        ++n;
      }
      if (rest.substr(0, n) == attribute) {
        return true;
      }
      rest = rest.substr(n);
    }
    return false;
  }
  /** @brief Whether @p s may be in a document as it is. */
  [[nodiscard]] static bool is_text(string_view s) noexcept {
    for (std::size_t i = 0; i < s.size();) {
      const utf_decoded c = decode_utf8(s, i);
      if (!c.valid || !detail::xml::is_char(c.code_point) || c.code_point == U'\r') {
        return false;
      }
      i += c.length;
    }
    return true;
  }
  void escaped(string_view s, bool attribute) noexcept {
    std::size_t from = 0;
    for (std::size_t i = 0; i < s.size() && out_.status();) {
      const utf_decoded c = decode_utf8(s, i);
      if (!valid(c.valid && detail::xml::is_char(c.code_point))) {
        return;
      }
      const string_view instead = replacement(s[i], attribute);
      if (!instead.empty()) {
        out_.put(s.substr(from, i - from));
        out_.put(instead);
        from = i + 1;
      }
      i += c.length;
    }
    out_.put(s.substr(from));
  }
  /** @brief What to write for @p c, if it cannot be written as it is. */
  [[nodiscard]] static constexpr string_view replacement(char c, bool attribute) noexcept {
    switch (c) {
    case '<':
      return "&lt;";
    case '>':
      return "&gt;"; // because of `]]>`
    case '&':
      return "&amp;";
    case '\r':
      return "&#13;"; // else it is read as the end of a line
    case '"':
      return attribute ? string_view("&quot;") : string_view();
    case '\n':
      return attribute ? string_view("&#10;") : string_view();
    case '\t':
      return attribute ? string_view("&#9;") : string_view();
    default:
      return {};
    }
  }
  template <typename I> [[nodiscard]] static string_view written(I value, digits &room RELOCO_LIFETIMEBOUND) noexcept {
    if constexpr (std::is_same_v<I, bool>) {
      return value ? "true" : "false";
    } else {
      const bool negative = value < I{0};
      auto rest = static_cast<std::uint64_t>(value);
      rest = negative ? std::uint64_t{0} - rest : rest;
      std::size_t at = room.size();
      do {
        --at;
        room[at] = static_cast<char>('0' + static_cast<int>(rest % 10U));
        rest /= 10U;
      } while (rest != 0);
      if (negative) {
        --at;
        room[at] = '-';
      }
      return string_view(room.as_span().subspan(at));
    }
  }

  detail::xml::output out_;
  string names_;
  vector<level> open_;
  int indent_;
  bool begun_{false}; // something was written
  bool had_root_{false};
  bool tag_open_{false}; // the `>` is missing
};

} // namespace reloco
