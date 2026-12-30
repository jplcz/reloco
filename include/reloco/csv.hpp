// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file csv.hpp
 * @brief Reads tables as text (CSV, RFC 4180), without allocating.
 *
 * @code
 * reloco::csv_reader table(text);
 * for (;;) {
 *   auto row = table.next();                                 // result<optional<csv_row>>
 *   if (!row) return complain(table.line(), row.error());    // bad_message: a quote where none may be
 *   if (!row->has_value()) break;                            // the end
 *   auto fields = (*row)->fields();
 *   while (auto f = fields.next()) use(*f->text(room));      // room is for fields with "" in them
 * }
 * @endcode
 *
 * - A field in quotes may hold separators and line breaks, and `""` is one quote. Spaces belong to the field.
 * - Rows end with CR LF, LF or CR. Empty lines are left out, and so is a byte order mark at the beginning.
 * - Rows may have different numbers of fields; it is up to you whether that is wrong.
 * - To write a field, microfmt has `csv_field`.
 */

#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>

namespace reloco {

struct csv_options {
  char separator{','}; ///< Or ';', '\t' and so on; not a quote or a line break.
};

/** @brief One field, as it is in the text. */
class RELOCO_POINTER csv_field {
public:
  /** @brief Whether it was in quotes, as some tell an empty text from none that way. */
  [[nodiscard]] constexpr bool quoted() const noexcept { return quoted_; }
  /** @brief What is between the quotes, if any; with every quote in it still doubled. */
  [[nodiscard]] constexpr string_view raw() const noexcept { return raw_; }
  /** @brief The text. It is in @p room, of up to `raw().size()` characters, if there are quotes in it, else in the
   * table. `capacity_exceeded` if @p room is too small. */
  [[nodiscard]] result<string_view> text(span<char> room RELOCO_LIFETIMEBOUND = {}) const noexcept {
    if (!quoted_ || raw_.find('"') == string_view::npos) {
      return raw_;
    }
    std::size_t n = 0;
    for (std::size_t i = 0; i < raw_.size(); ++i, ++n) {
      if (n == room.size()) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      room[n] = raw_[i];
      i += raw_[i] == '"' ? 1U : 0U;
    }
    return string_view(span<const char>(room.first(n)));
  }

private:
  friend class csv_row;
  constexpr csv_field(string_view raw RELOCO_LIFETIMEBOUND, bool quoted) noexcept : raw_(raw), quoted_(quoted) {}
  string_view raw_;
  bool quoted_;
};

/** @brief One row, whose quotes are known to be right. */
class RELOCO_POINTER csv_row {
public:
  /** @brief The fields one after the other. */
  class RELOCO_POINTER field_iterator {
  public:
    [[nodiscard]] optional<csv_field> next() noexcept {
      if (done_) {
        return nullopt;
      }
      const std::size_t end = end_of_field(rest_, separator_);
      const string_view all = rest_.substr(0, end);
      done_ = end == rest_.size();
      rest_ = done_ ? string_view() : rest_.substr(end).substr(1);
      const bool quoted = all.starts_with('"');
      return csv_field(quoted ? all.substr(1, all.size() - 2) : all, quoted);
    }

  private:
    friend class csv_row;
    constexpr field_iterator(string_view row RELOCO_LIFETIMEBOUND, char separator) noexcept
        : rest_(row), separator_(separator) {}
    string_view rest_;
    char separator_;
    bool done_{false};
  };

  [[nodiscard]] constexpr field_iterator fields() const noexcept { return field_iterator(raw_, separator_); }
  /** @brief How many fields there are: one at least. */
  [[nodiscard]] std::size_t size() const noexcept {
    std::size_t n = 0;
    for (auto f = fields(); f.next().has_value();) {
      ++n;
    }
    return n;
  }
  /** @brief The field at @p index, from 0; it is looked for from the beginning. */
  [[nodiscard]] optional<csv_field> at(std::size_t index) const noexcept {
    auto f = fields();
    for (; index != 0; --index) {
      if (!f.next().has_value()) {
        return nullopt;
      }
    }
    return f.next();
  }
  /** @brief The row as it is in the text, without its end. */
  [[nodiscard]] constexpr string_view raw() const noexcept { return raw_; }

private:
  friend class csv_reader;
  constexpr csv_row(string_view raw RELOCO_LIFETIMEBOUND, char separator) noexcept : raw_(raw), separator_(separator) {}

  [[nodiscard]] static constexpr bool ends_row(char c) noexcept { return c == '\n' || c == '\r'; }
  /** @brief Where the field at the beginning of @p s ends; `npos` if its quotes are wrong. */
  [[nodiscard]] static constexpr std::size_t end_of_field(string_view s, char separator) noexcept {
    std::size_t i = 0;
    if (s.starts_with('"')) {
      for (i = 1;; i += 2) {
        while (i < s.size() && s[i] != '"') {
          ++i;
        }
        if (i == s.size()) {
          return string_view::npos;
        }
        if (i + 1 == s.size() || s[i + 1] != '"') {
          break;
        }
      }
      ++i;
      return i == s.size() || s[i] == separator || ends_row(s[i]) ? i : string_view::npos;
    }
    for (; i < s.size() && s[i] != separator && !ends_row(s[i]); ++i) {
      if (s[i] == '"') {
        return string_view::npos;
      }
    }
    return i;
  }

  string_view raw_;
  char separator_;
};

/** @brief The rows of a table one after the other. */
class RELOCO_POINTER csv_reader {
public:
  constexpr explicit csv_reader(string_view text RELOCO_LIFETIMEBOUND, csv_options options = {}) noexcept
      : rest_(text), options_(options) {
    if (rest_.starts_with("\xEF\xBB\xBF")) {
      rest_ = rest_.substr(3);
    }
  }

  /** @brief The next row; nothing at the end. `bad_message`, now and from then on, for a quote within a field without
   * quotes, for anything but a separator after one, or if the last one is missing. */
  [[nodiscard]] result<optional<csv_row>> next() noexcept {
    line_ = next_line_;
    while (!rest_.empty() && csv_row::ends_row(rest_[0])) {
      end_row();
      line_ = next_line_;
    }
    if (rest_.empty()) {
      return optional<csv_row>();
    }
    std::size_t end = 0;
    for (;; ++end) {
      const std::size_t n = csv_row::end_of_field(rest_.substr(end), options_.separator);
      if (n == string_view::npos) {
        return reloco::unexpected(error::bad_message);
      }
      end += n;
      if (end >= rest_.size() || csv_row::ends_row(rest_[end])) {
        break;
      }
    }
    const string_view row = rest_.substr(0, end);
    for (std::size_t i = 0; i < row.size(); ++i) {
      const bool pair = row[i] == '\r' && i + 1 < row.size() && row[i + 1] == '\n';
      next_line_ += csv_row::ends_row(row[i]) && !pair ? 1U : 0U;
    }
    rest_ = rest_.substr(end);
    end_row();
    return optional<csv_row>(csv_row(row, options_.separator));
  }
  /** @brief The line, from 1, on which the row that `next` gave or refused begins. */
  [[nodiscard]] constexpr std::size_t line() const noexcept { return line_; }

private:
  constexpr void end_row() noexcept {
    if (!rest_.empty()) {
      rest_ = rest_.substr(rest_.starts_with("\r\n") ? 2 : 1);
      ++next_line_;
    }
  }

  string_view rest_;
  std::size_t line_{0};
  std::size_t next_line_{1};
  csv_options options_;
};

} // namespace reloco
