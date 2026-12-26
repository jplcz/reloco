// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file command_options.hpp
 * @brief Options of a program declared once: checks a `command_line` against them, looks them up, and writes the text
 * of
 * `--help`.
 *
 * @code
 * constexpr reloco::array<reloco::command_option, 3> options{{
 *     {"--rows", "-r", "N", "How many rows to show (24)"},
 *     {"--verbose", "-v", "", "Say more"},          // no value: a switch
 *     {"--help", "-h", "", "Show this text"},
 * }};
 * const reloco::command_options opts(args, options.as_span());
 *
 * if (opts.has("--help")) print(opts.try_help("[options] <file>", "Shows a table.")->view());
 * if (auto wrong = opts.problem()) { print(wrong->try_message()->view()); return 2; }
 * const int rows = opts.integer_of<int>("--rows").value_or(24);      // -r 5, --rows 5 and --rows=5
 * const auto file = opts.positional(0);
 * @endcode
 *
 * A word is a flag as `command_line` has it: `-` first, until a lone `--`. `-5` is one too, so a negative number is
 * given as `--rows=-5`, or as the word after its option. Short options are not joined (`-rv`).
 */

#include "command_line.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <utility>

namespace reloco {

/** @brief One option of a program. */
struct RELOCO_POINTER command_option {
  string_view name;       ///< With its dashes: `--rows`.
  string_view short_name; ///< `-r`, or empty.
  string_view value;      ///< What the help calls its value, or empty for a switch.
  string_view help;       ///< One line, or several.
};

/** @brief The options that a command line gives, among those declared. Views both. */
class RELOCO_POINTER command_options {
public:
  enum class trouble : unsigned char {
    unknown_option,  ///< No such option.
    missing_value,   ///< The option needs a value.
    unexpected_value ///< The option takes none, but was given one with `=`.
  };
  /** @brief The first mistake of a command line. */
  struct RELOCO_POINTER mistake {
    trouble what;
    string_view word; ///< As the user wrote it.

    /** @brief For the user, such as "unknown option --colour". */
    [[nodiscard]] result<string>
    try_message(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) const noexcept {
      string out(alloc);
      RELOCO_RETURN_IF_ERROR(out.try_append(what == trouble::unknown_option  ? string_view("unknown option ")
                                            : what == trouble::missing_value ? string_view("missing value for ")
                                                                             : string_view("no value expected in ")));
      RELOCO_RETURN_IF_ERROR(out.try_append(word));
      return out;
    }
  };

  command_options(const command_line &line, span<const command_option> declared RELOCO_LIFETIMEBOUND) noexcept
      : line_(line), declared_(declared) {}

  /** @brief What is wrong with the command line, if anything. */
  [[nodiscard]] optional<mistake> problem() const noexcept {
    optional<mistake> found;
    walk([&found](word w) noexcept {
      if (w.is_flag && !w.option) {
        found = mistake{trouble::unknown_option, w.text};
      } else if (w.is_flag && w.option->value.empty() && w.value.has_value()) {
        found = mistake{trouble::unexpected_value, w.text};
      } else if (w.is_flag && !w.option->value.empty() && !w.value.has_value()) {
        found = mistake{trouble::missing_value, w.text};
      }
      return !found.has_value();
    });
    return found;
  }

  /** @brief Whether the option called @p name, long or short, is given. It must be declared. */
  [[nodiscard]] bool has(string_view name) const noexcept { return count(name) != 0; }
  /** @brief How often it is given, as in `-v -v`. */
  [[nodiscard]] std::size_t count(string_view name) const noexcept {
    const command_option &wanted = declared(name);
    std::size_t n = 0;
    walk([&](word w) noexcept {
      n += w.option && w.option->name == wanted.name ? 1U : 0U;
      return true;
    });
    return n;
  }
  /** @brief The value given to it; the first one wins. It must be declared. */
  [[nodiscard]] optional<string_view> value_of(string_view name) const noexcept {
    const command_option &wanted = declared(name);
    optional<string_view> value;
    walk([&](word w) noexcept {
      if (w.option && w.option->name == wanted.name) {
        value = w.value;
        return false;
      }
      return true;
    });
    return value;
  }
  /** @brief The value as an integer; the errors are those of `command_line::integer_of`. */
  template <typename T> [[nodiscard]] result<T> integer_of(string_view name) const noexcept {
    const optional<string_view> v = value_of(name);
    if (!v.has_value()) {
      return reloco::unexpected(error::not_found);
    }
    return command_line::parse_integer<T>(*v);
  }
  /** @brief The @p n-th word, from 0, that is neither an option nor the value of one. */
  [[nodiscard]] optional<string_view> positional(std::size_t n) const noexcept {
    optional<string_view> found;
    walk([&](word w) noexcept {
      if (w.is_flag || n-- != 0) {
        return true;
      }
      found = w.text;
      return false;
    });
    return found;
  }

  /**
   * @brief The text for `--help`: `Usage: program @p arguments`, @p about, and a line for each option with its help in
   * a column of its own.
   */
  [[nodiscard]] result<string> try_help(string_view arguments, string_view about = {},
                                        allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) const noexcept {
    string out(alloc);
    string_view program = line_.program();
    for (std::size_t slash = program.find_first_of(string_view("/\\")); slash != string_view::npos;
         slash = program.find_first_of(string_view("/\\"))) {
      program = program.substr(slash + 1);
    }
    RELOCO_RETURN_IF_ERROR(
        append(out, {string_view("Usage: "), program, string_view(" "), arguments, string_view("\n")}));
    if (!about.empty()) {
      RELOCO_RETURN_IF_ERROR(append(out, {string_view("\n"), about, string_view("\n")}));
    }
    std::size_t column = 0;
    for (const command_option &o : declared_) {
      column = std::max(column, width(o));
    }
    if (!declared_.empty()) {
      RELOCO_RETURN_IF_ERROR(out.try_append(string_view("\nOptions:\n")));
    }
    for (const command_option &o : declared_) {
      const bool has_short = !o.short_name.empty();
      RELOCO_RETURN_IF_ERROR(append(out, {string_view("  "), has_short ? o.short_name : string_view("  "),
                                          has_short ? string_view(", ") : string_view("  "), o.name,
                                          o.value.empty() ? string_view() : string_view(" "), o.value}));
      std::size_t gap = column - width(o) + 2;
      for (string_view help = o.help; !help.empty();) {
        for (; gap != 0; --gap) {
          RELOCO_RETURN_IF_ERROR(out.try_push_back(' '));
        }
        const std::size_t end = help.find('\n');
        RELOCO_RETURN_IF_ERROR(append(out, {help.substr(0, end), string_view("\n")}));
        help = end == string_view::npos ? string_view() : help.substr(end + 1);
        gap = column + 2;
      }
      if (o.help.empty()) {
        RELOCO_RETURN_IF_ERROR(out.try_push_back('\n'));
      }
    }
    return out;
  }

private:
  struct RELOCO_POINTER word {
    string_view text;
    bool is_flag;
    optional<const command_option &> option;
    optional<string_view> value;
  };

  /** @brief Calls @p visit for each argument, an option and its value being one, until it gives false. */
  template <typename Visit> void walk(Visit visit) const noexcept {
    bool flags = true;
    for (std::size_t i = 1; i < line_.size(); ++i) {
      const string_view text = line_[i];
      if (flags && text == string_view("--")) {
        flags = false;
        continue;
      }
      word w{text, flags && text.size() > 1 && text[0] == '-', {}, {}};
      if (w.is_flag) {
        const std::size_t eq = text.find('=');
        w.option = find(text.substr(0, eq));
        if (eq != string_view::npos) {
          w.value = text.substr(eq + 1);
        } else if (w.option && !w.option->value.empty() && i + 1 < line_.size()) {
          ++i;
          w.value = line_[i];
        }
      }
      if (!visit(std::move(w))) {
        return;
      }
    }
  }
  [[nodiscard]] optional<const command_option &> find(string_view name) const noexcept {
    for (const command_option &o : declared_) {
      if (!name.empty() && (o.name == name || o.short_name == name)) {
        return o;
      }
    }
    return nullopt;
  }
  [[nodiscard]] const command_option &declared(string_view name) const noexcept {
    const optional<const command_option &> o = find(name);
    RELOCO_ASSERT(o.has_value(), "command_options: asked for an option that is not declared");
    return *o;
  }
  /** @brief The characters before the gap to an option's help. */
  [[nodiscard]] static std::size_t width(const command_option &o) noexcept {
    return 4U + std::max<std::size_t>(o.short_name.size(), 2) + o.name.size() +
           (o.value.empty() ? 0U : 1U + o.value.size());
  }
  [[nodiscard]] static result<void> append(string &out, std::initializer_list<string_view> parts) noexcept {
    for (const string_view part : parts) {
      RELOCO_RETURN_IF_ERROR(out.try_append(part));
    }
    return {};
  }

  command_line line_;
  span<const command_option> declared_;
};

} // namespace reloco
