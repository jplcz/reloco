// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file toml.ipp
 * @brief Out-of-line bodies for `toml.hpp`. Included from it inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail {

/** @brief Fills a `toml_document` from its text. */
class RELOCO_OWNER toml_parser {
public:
  toml_parser(toml_document &doc RELOCO_LIFETIMEBOUND, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : text_(doc.text_), nodes_(doc.nodes_), pool_(doc.pool_), index_(alloc) {}

  [[nodiscard]] result<void> run() noexcept {
    if (text_.size() >= UINT32_MAX) {
      return fail(error::capacity_exceeded);
    }
    if (auto ok = check_characters(); !ok) {
      return ok;
    }
    toml_node root;
    root.origin = toml_origin::header;
    root.depth = 1;
    if (auto ok = nodes_.try_push_back(root); !ok) {
      return fail(ok.error());
    }
    if (starts("\xEF\xBB\xBF")) {
      pos_ += 3;
    }
    std::uint32_t table = 0;
    for (;;) {
      skip_blank();
      if (at_end()) {
        return {};
      }
      if (peek() == '\n') {
        ++pos_;
        continue;
      }
      if (peek() != '#') {
        if (peek() == '[') {
          auto t = header();
          if (!t) {
            return reloco::unexpected(t.error());
          }
          table = *t;
        } else if (auto ok = key_value(table); !ok) {
          return ok;
        }
        skip_blank();
      }
      skip_comment();
      if (!at_end() && peek() != '\n') {
        return fail();
      }
    }
  }

  /** @brief Where the text was found wrong. */
  [[nodiscard]] toml_location location() const noexcept {
    toml_location w{1, 1};
    for (std::size_t i = 0; i < pos_ && i < text_.size(); ++i) {
      if (text_[i] == '\n') {
        ++w.line;
        w.column = 1;
      } else {
        ++w.column;
      }
    }
    return w;
  }

private:
  using status = result<void>;
  static constexpr std::size_t no_date = 0;

  // ---- characters ----

  [[nodiscard]] unexpected<error> fail(error e = error::bad_message) const noexcept { return reloco::unexpected(e); }
  [[nodiscard]] unexpected<error> fail_at(std::size_t pos, error e = error::bad_message) noexcept {
    pos_ = pos;
    return reloco::unexpected(e);
  }
  [[nodiscard]] bool at_end() const noexcept { return pos_ >= text_.size(); }
  /** @brief The character @p ahead of here, 0 past the end (the text itself has none). */
  [[nodiscard]] char peek(std::size_t ahead = 0) const noexcept { return char_at(pos_ + ahead); }
  [[nodiscard]] char char_at(std::size_t i) const noexcept { return i < text_.size() ? text_[i] : '\0'; }
  [[nodiscard]] bool starts(string_view s) const noexcept { return text_.substr(pos_).starts_with(s); }
  [[nodiscard]] static bool digit(char c) noexcept { return c >= '0' && c <= '9'; }

  /** @brief UTF-8, and no control characters but tabs and line ends: true of comments and all strings alike. */
  [[nodiscard]] status check_characters() noexcept {
    for (std::size_t i = 0; i < text_.size();) {
      const auto c = static_cast<unsigned char>(text_[i]);
      if (c >= 0x80) {
        const auto d = decode_utf8(text_, i);
        if (!d.valid) {
          return fail_at(i);
        }
        i += d.length;
      } else if ((c < 0x20 && c != '\t' && c != '\n' && !(c == '\r' && char_at(i + 1) == '\n')) || c == 0x7F) {
        return fail_at(i);
      } else {
        ++i;
      }
    }
    return {};
  }

  /** @brief Spaces, tabs, and the CR of a line end. */
  void skip_blank() noexcept {
    while (peek() == ' ' || peek() == '\t' || peek() == '\r') {
      ++pos_;
    }
  }
  void skip_comment() noexcept {
    if (peek() == '#') {
      while (!at_end() && peek() != '\n') {
        ++pos_;
      }
    }
  }
  void skip_lines() noexcept {
    for (;;) {
      skip_blank();
      skip_comment();
      if (peek() != '\n') {
        return;
      }
      ++pos_;
    }
  }

  // ---- strings ----

  [[nodiscard]] string_view view(const toml_text &t) const noexcept RELOCO_LIFETIMEBOUND {
    return (t.pooled ? pool_.view() : text_).substr(t.at, t.size);
  }
  [[nodiscard]] static toml_text in_source(std::size_t from, std::size_t to) noexcept {
    return {static_cast<std::uint32_t>(from), static_cast<std::uint32_t>(to - from), false};
  }
  /** @brief What was added to the pool since it had @p from characters; never more than the text is long. */
  [[nodiscard]] toml_text in_pool(std::size_t from) const noexcept {
    return {static_cast<std::uint32_t>(from), static_cast<std::uint32_t>(pool_.size() - from), true};
  }

  /** @brief At a quote. */
  [[nodiscard]] result<toml_text> quoted(bool may_span_lines) noexcept {
    const char quote = peek();
    if (peek(1) != quote || peek(2) != quote) {
      return line_string(quote);
    }
    if (!may_span_lines) {
      return fail();
    }
    return long_string(quote);
  }

  [[nodiscard]] result<toml_text> line_string(char quote) noexcept {
    const std::size_t begin = ++pos_;
    std::size_t plain = begin; // from here on, not yet in the pool
    const std::size_t pooled = pool_.size();
    bool decoded = false;
    for (;;) {
      const char c = peek();
      if (at_end() || c == '\n' || c == '\r') {
        return fail();
      }
      if (c == quote) {
        break;
      }
      if (c == '\\' && quote == '"') {
        decoded = true;
        if (auto ok = keep(plain, pos_); !ok) {
          return fail(ok.error());
        }
        if (auto ok = escape(); !ok) {
          return reloco::unexpected(ok.error());
        }
        plain = pos_;
        continue;
      }
      ++pos_;
    }
    const std::size_t end = pos_++;
    if (!decoded) {
      return in_source(begin, end);
    }
    if (auto ok = keep(plain, end); !ok) {
      return fail(ok.error());
    }
    return in_pool(pooled);
  }

  [[nodiscard]] result<toml_text> long_string(char quote) noexcept {
    pos_ += 3;
    if (peek() == '\r') {
      ++pos_;
    }
    if (peek() == '\n') {
      ++pos_;
    }
    const std::size_t begin = pos_;
    std::size_t plain = begin;
    const std::size_t pooled = pool_.size();
    bool decoded = false;
    for (;;) {
      if (at_end()) {
        return fail();
      }
      const char c = peek();
      if (c == quote && peek(1) == quote && peek(2) == quote) {
        break;
      }
      if (c != '\\' || quote != '"') {
        ++pos_;
        continue;
      }
      decoded = true;
      if (auto ok = keep(plain, pos_); !ok) {
        return fail(ok.error());
      }
      if (!skip_line_break()) {
        if (auto ok = escape(); !ok) {
          return reloco::unexpected(ok.error());
        }
      }
      plain = pos_;
    }
    // One or two quotes may stand right before the closing three.
    for (int i = 0; i < 2 && peek(3) == quote; ++i) {
      ++pos_;
    }
    const std::size_t end = pos_;
    pos_ += 3;
    if (!decoded) {
      return in_source(begin, end);
    }
    if (auto ok = keep(plain, end); !ok) {
      return fail(ok.error());
    }
    return in_pool(pooled);
  }

  [[nodiscard]] status keep(std::size_t from, std::size_t to) noexcept {
    return pool_.try_append(text_.substr(from, to - from));
  }

  /** @brief At a backslash: if nothing but blanks follows on its line, skips to the next character that is not blank.
   */
  [[nodiscard]] bool skip_line_break() noexcept {
    std::size_t i = pos_ + 1;
    while (char_at(i) == ' ' || char_at(i) == '\t' || char_at(i) == '\r') {
      ++i;
    }
    if (char_at(i) != '\n') {
      return false;
    }
    while (char_at(i) == ' ' || char_at(i) == '\t' || char_at(i) == '\r' || char_at(i) == '\n') {
      ++i;
    }
    pos_ = i;
    return true;
  }

  /** @brief At a backslash: adds the character it stands for to the pool. */
  [[nodiscard]] status escape() noexcept {
    const char c = peek(1);
    std::size_t digits = 0;
    char simple = 0;
    switch (c) {
    case 'x':
      digits = 2;
      break;
    case 'u':
      digits = 4;
      break;
    case 'U':
      digits = 8;
      break;
    case 'e':
      simple = '\x1B';
      break;
    case '/':
      return fail(); // JSON only
    default:
      simple = json_simple_escape(c);
      if (simple == 0) {
        return fail();
      }
    }
    if (digits == 0) {
      pos_ += 2;
      if (auto ok = pool_.try_push_back(simple); !ok) {
        return fail(ok.error());
      }
      return {};
    }
    std::uint32_t code = 0;
    for (std::size_t i = 0; i < digits; ++i) {
      const int d = digit_of(peek(2 + i));
      if (d >= 16) {
        return fail();
      }
      code = code * 16 + static_cast<std::uint32_t>(d);
    }
    const utf8_encoded e = encode_utf8(static_cast<char32_t>(code));
    if (e.length == 0) {
      return fail();
    }
    pos_ += 2 + digits;
    if (auto ok = pool_.try_append(e.view()); !ok) {
      return fail(ok.error());
    }
    return {};
  }

  /** @brief The value of a digit in any base up to 16, or 16. */
  [[nodiscard]] static int digit_of(char c) noexcept {
    if (digit(c)) {
      return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
      return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
      return c - 'A' + 10;
    }
    return 16;
  }

  // ---- keys and tables ----

  [[nodiscard]] result<toml_text> simple_key() noexcept {
    if (peek() == '"' || peek() == '\'') {
      return quoted(false);
    }
    const std::size_t begin = pos_;
    while (digit(peek()) || (peek() >= 'a' && peek() <= 'z') || (peek() >= 'A' && peek() <= 'Z') || peek() == '_' ||
           peek() == '-') {
      ++pos_;
    }
    if (pos_ == begin) {
      return fail();
    }
    return in_source(begin, pos_);
  }

  /** @brief After a part of a key: whether another follows, which is then next. */
  [[nodiscard]] bool dot() noexcept {
    skip_blank();
    if (peek() != '.') {
      return false;
    }
    ++pos_;
    skip_blank();
    return true;
  }

  [[nodiscard]] static std::uint32_t hash_of(std::uint32_t table, string_view key) noexcept {
    return xxh32(key.as_bytes(), table);
  }
  /** @brief The entry @p key of @p table, or 0. */
  [[nodiscard]] std::uint32_t find(std::uint32_t table, string_view key, std::uint32_t hash) const noexcept {
    if (index_.empty()) {
      return 0;
    }
    std::uint32_t i = index_[hash & (index_.size() - 1)];
    while (i != 0 && !(nodes_[i].hash == hash && nodes_[i].parent == table && view(nodes_[i].key) == key)) {
      i = nodes_[i].same_slot;
    }
    return i;
  }

  [[nodiscard]] status grow_index() noexcept {
    const std::size_t slots = index_.empty() ? 16 : index_.size() * 2;
    index_.clear();
    if (auto ok = index_.try_resize(slots); !ok) {
      return ok;
    }
    for (std::size_t i = 1; i < nodes_.size(); ++i) {
      if (nodes_[nodes_[i].parent].kind == data_kind::begin_object) {
        enter(static_cast<std::uint32_t>(i));
      }
    }
    return {};
  }
  void enter(std::uint32_t node) noexcept {
    std::uint32_t &slot = index_[nodes_[node].hash & (index_.size() - 1)];
    nodes_[node].same_slot = slot;
    slot = node;
  }

  /** @brief Adds @p n to the end of @p parent; if that is a table, under n.key, which it does not have. */
  [[nodiscard]] result<std::uint32_t> add(std::uint32_t parent, toml_node n) noexcept {
    const bool container = n.kind == data_kind::begin_object || n.kind == data_kind::begin_array;
    n.parent = parent;
    n.depth = static_cast<std::uint8_t>(nodes_[parent].depth + (container ? 1 : 0));
    if (n.depth > data_max_depth) {
      return fail(error::capacity_exceeded);
    }
    const auto at = static_cast<std::uint32_t>(nodes_.size()); // each node takes a character of the text at least
    if (auto ok = nodes_.try_push_back(n); !ok) {
      return fail(ok.error());
    }
    if (const std::uint32_t last = std::exchange(nodes_[parent].last, at); last != 0) {
      nodes_[last].next = at;
    } else {
      nodes_[parent].first = at;
    }
    if (nodes_.size() > index_.size()) {
      if (auto ok = grow_index(); !ok) { // enters the new one too
        return fail(ok.error());
      }
    } else if (nodes_[parent].kind == data_kind::begin_object) {
      enter(at);
    }
    return at;
  }

  [[nodiscard]] result<std::uint32_t> add_container(std::uint32_t parent, const toml_text &key, std::uint32_t hash,
                                                    data_kind kind, toml_origin origin) noexcept {
    toml_node n;
    n.kind = kind;
    n.origin = origin;
    n.key = key;
    n.hash = hash;
    return add(parent, n);
  }

  /** @brief `[a.b]` or `[[a.b]]`: the table that the next lines fill. */
  [[nodiscard]] result<std::uint32_t> header() noexcept {
    const bool element = peek(1) == '[';
    pos_ += element ? 2 : 1;
    skip_blank();
    std::uint32_t table = 0;
    for (;;) {
      const std::size_t begin = pos_;
      auto key = simple_key();
      if (!key) {
        return reloco::unexpected(key.error());
      }
      const std::uint32_t hash = hash_of(table, view(*key));
      const std::uint32_t found = find(table, view(*key), hash);
      if (dot()) {
        auto t = found == 0 ? add_container(table, *key, hash, data_kind::begin_object, toml_origin::implied)
                            : enter_table(found, begin);
        if (!t) {
          return t;
        }
        table = *t;
        continue;
      }
      if (peek() != ']' || (element && peek(1) != ']')) {
        return fail();
      }
      pos_ += element ? 2 : 1;
      return element ? add_element(table, *key, hash, found, begin) : define(table, *key, hash, found, begin);
    }
  }

  /** @brief The table a header goes through at @p node. */
  [[nodiscard]] result<std::uint32_t> enter_table(std::uint32_t node, std::size_t where) noexcept {
    const toml_node &n = nodes_[node];
    if (n.origin == toml_origin::tables) {
      return n.last;
    }
    if (n.kind != data_kind::begin_object || n.origin == toml_origin::closed) {
      return fail_at(where, error::already_exists);
    }
    return node;
  }

  [[nodiscard]] result<std::uint32_t> define(std::uint32_t parent, const toml_text &key, std::uint32_t hash,
                                             std::uint32_t found, std::size_t where) noexcept {
    if (found == 0) {
      return add_container(parent, key, hash, data_kind::begin_object, toml_origin::header);
    }
    if (nodes_[found].kind != data_kind::begin_object || nodes_[found].origin != toml_origin::implied) {
      return fail_at(where, error::already_exists);
    }
    nodes_[found].origin = toml_origin::header;
    return found;
  }

  [[nodiscard]] result<std::uint32_t> add_element(std::uint32_t parent, const toml_text &key, std::uint32_t hash,
                                                  std::uint32_t found, std::size_t where) noexcept {
    std::uint32_t array = found;
    if (array == 0) {
      auto a = add_container(parent, key, hash, data_kind::begin_array, toml_origin::tables);
      if (!a) {
        return a;
      }
      array = *a;
    } else if (nodes_[array].origin != toml_origin::tables) {
      return fail_at(where, error::already_exists);
    }
    return add_container(array, toml_text{}, 0, data_kind::begin_object, toml_origin::header);
  }

  // ---- values ----

  /** @brief `a.b = value` in @p table, up to the end of the value. Arrays and tables in it are read without recursion:
   * `in` is the innermost that is open. */
  [[nodiscard]] status key_value(std::uint32_t table) noexcept {
    auto in = keyed_item(table);
    if (!in) {
      return reloco::unexpected(in.error());
    }
    bool need_comma = false;
    while (*in != 0) {
      const std::uint32_t node = *in;
      const bool array = nodes_[node].kind == data_kind::begin_array;
      skip_lines();
      if (need_comma && peek() == ',') {
        ++pos_;
        need_comma = false;
        skip_lines();
      }
      if (peek() == (array ? ']' : '}')) {
        ++pos_;
        nodes_[node].open = false;
        in = enclosing(node);
        need_comma = true;
        continue;
      }
      if (need_comma) {
        return fail();
      }
      auto opened = array ? item(node, toml_node{}) : keyed_item(node);
      if (!opened) {
        return reloco::unexpected(opened.error());
      }
      need_comma = *opened == 0;
      if (*opened != 0) {
        in = *opened;
      }
    }
    return {};
  }

  /** @brief The open bracket around @p node, or 0. */
  [[nodiscard]] std::uint32_t enclosing(std::uint32_t node) const noexcept {
    std::uint32_t i = nodes_[node].parent;
    while (i != 0 && !nodes_[i].open) {
      i = nodes_[i].parent;
    }
    return i;
  }

  /** @brief `a.b = value` in @p table, as `item`. */
  [[nodiscard]] result<std::uint32_t> keyed_item(std::uint32_t table) noexcept {
    for (;;) {
      const std::size_t begin = pos_;
      auto key = simple_key();
      if (!key) {
        return reloco::unexpected(key.error());
      }
      const std::uint32_t hash = hash_of(table, view(*key));
      const std::uint32_t found = find(table, view(*key), hash);
      if (!dot()) {
        if (peek() != '=') {
          return fail();
        }
        if (found != 0) {
          return fail_at(begin, error::already_exists);
        }
        ++pos_;
        skip_blank();
        toml_node n;
        n.key = *key;
        n.hash = hash;
        return item(table, n);
      }
      if (found == 0) {
        auto t = add_container(table, *key, hash, data_kind::begin_object, toml_origin::dotted);
        if (!t) {
          return t;
        }
        table = *t;
        continue;
      }
      toml_node &n = nodes_[found];
      if (n.kind != data_kind::begin_object || n.origin == toml_origin::header || n.origin == toml_origin::closed) {
        return fail_at(begin, error::already_exists);
      }
      n.origin = toml_origin::dotted;
      table = found;
    }
  }

  /** @brief A value, added to @p parent as @p n. @return The array or table that it opens, or 0. */
  [[nodiscard]] result<std::uint32_t> item(std::uint32_t parent, toml_node n) noexcept {
    const char c = peek();
    if (c == '[' || c == '{') {
      n.kind = c == '[' ? data_kind::begin_array : data_kind::begin_object;
      n.origin = toml_origin::closed;
      n.open = true;
      auto at = add(parent, n);
      if (at) {
        ++pos_;
      }
      return at;
    }
    if (c == '"' || c == '\'') {
      auto s = quoted(true);
      if (!s) {
        return reloco::unexpected(s.error());
      }
      n.kind = data_kind::text;
      n.text = *s;
    } else if (auto ok = scalar(n); !ok) {
      return reloco::unexpected(ok.error());
    }
    if (auto at = add(parent, n); !at) {
      return at;
    }
    return 0U;
  }

  [[nodiscard]] status scalar(toml_node &n) noexcept {
    if (const std::size_t length = date_or_time(); length != no_date) {
      n.kind = data_kind::text;
      n.text = in_source(pos_, pos_ + length);
      pos_ += length;
      return {};
    }
    const std::size_t begin = pos_;
    std::size_t end = begin;
    while (digit(char_at(end)) || (char_at(end) >= 'a' && char_at(end) <= 'z') ||
           (char_at(end) >= 'A' && char_at(end) <= 'Z') || char_at(end) == '_' || char_at(end) == '+' ||
           char_at(end) == '-' || char_at(end) == '.' || char_at(end) == ':') {
      ++end;
    }
    const string_view word = text_.substr(begin, end - begin);
    if (word == "true" || word == "false") {
      n.kind = data_kind::boolean;
      n.value = word == "true" ? 1 : 0;
    } else if (auto ok = number(word, n); !ok) {
      return ok;
    }
    pos_ = end;
    return {};
  }

  [[nodiscard]] status number(string_view word, toml_node &n) noexcept {
    const bool sign = word.starts_with("+") || word.starts_with("-");
    const bool negative = word.starts_with("-");
    const string_view digits = word.substr(sign ? 1 : 0);
    if (digits == "inf" || digits == "nan") {
      n.kind = data_kind::float_bits;
      n.value = (digits == "inf" ? 0x7FF0000000000000ULL : 0x7FF8000000000000ULL) | (negative ? 1ULL << 63U : 0);
      return {};
    }
    unsigned base = 10;
    if (!sign && digits.size() > 2 && digits[0] == '0') {
      base = digits[1] == 'x' ? 16 : digits[1] == 'o' ? 8 : digits[1] == 'b' ? 2 : 10;
    }
    return base == 10 ? decimal(word, digits, negative, n) : integer(digits.substr(2), base, false, n);
  }

  [[nodiscard]] status integer(string_view digits, unsigned base, bool negative, toml_node &n) noexcept {
    std::uint64_t v = 0;
    bool after_digit = false;
    for (std::size_t i = 0; i < digits.size(); ++i) {
      if (digits[i] == '_' && after_digit) {
        after_digit = false;
        continue;
      }
      const auto d = static_cast<unsigned>(digit_of(digits[i]));
      if (d >= base) {
        return fail();
      }
      if (v > (UINT64_MAX - d) / base) {
        return fail(error::out_of_range);
      }
      v = v * base + d;
      after_digit = true;
    }
    if (!after_digit) {
      return fail();
    }
    if (negative && v > std::uint64_t{1} << 63U) {
      return fail(error::out_of_range);
    }
    n.kind = negative && v != 0 ? data_kind::integer : data_kind::unsigned_integer;
    n.value = negative ? 0 - v : v;
    return {};
  }

  /** @brief A decimal number: an integer, or the text of a float, without `_` and `+`, as JSON writes it. */
  [[nodiscard]] status decimal(string_view word, string_view digits, bool negative, toml_node &n) noexcept {
    std::size_t i = 0;
    if (!digit_run(digits, i) || (digits[0] == '0' && i > 1)) {
      return fail();
    }
    if (i == digits.size()) {
      return integer(digits, 10, negative, n);
    }
    if (digits[i] == '.') {
      ++i;
      if (!digit_run(digits, i)) {
        return fail();
      }
    }
    if (i < digits.size() && (digits[i] == 'e' || digits[i] == 'E')) {
      ++i;
      if (i < digits.size() && (digits[i] == '+' || digits[i] == '-')) {
        ++i;
      }
      if (!digit_run(digits, i)) {
        return fail();
      }
    }
    if (i != digits.size()) {
      return fail();
    }
    n.kind = data_kind::number_text;
    if (!word.starts_with("+") && !digits.contains('_')) {
      n.text = in_source(pos_, pos_ + word.size());
      return {};
    }
    const std::size_t pooled = pool_.size();
    for (std::size_t k = word.starts_with("+") ? 1 : 0; k < word.size(); ++k) {
      if (word[k] != '_') {
        if (auto ok = pool_.try_push_back(word[k]); !ok) {
          return fail(ok.error());
        }
      }
    }
    n.text = in_pool(pooled);
    return {};
  }

  /** @brief Passes digits from @p i on, with single `_` between them. @return Whether they are well formed. */
  [[nodiscard]] static bool digit_run(string_view s, std::size_t &i) noexcept {
    bool after_digit = false;
    while (i < s.size() && (digit(s[i]) || (s[i] == '_' && after_digit))) {
      after_digit = s[i] != '_';
      ++i;
    }
    return after_digit;
  }

  // ---- dates ----

  /** @brief The two digits at @p i if they are from @p low to @p high, else -1. */
  [[nodiscard]] int two_digits(std::size_t i, int low, int high) const noexcept {
    if (!digit(char_at(i)) || !digit(char_at(i + 1))) {
      return -1;
    }
    const int v = (char_at(i) - '0') * 10 + (char_at(i + 1) - '0');
    return v >= low && v <= high ? v : -1;
  }

  /** @brief The length of a time at @p i, or 0. */
  [[nodiscard]] std::size_t time_at(std::size_t i) const noexcept {
    if (two_digits(i, 0, 23) < 0 || char_at(i + 2) != ':' || two_digits(i + 3, 0, 59) < 0) {
      return 0;
    }
    if (char_at(i + 5) != ':') {
      return 5;
    }
    if (two_digits(i + 6, 0, 60) < 0) { // 60: a leap second
      return 0;
    }
    if (char_at(i + 8) != '.') {
      return 8;
    }
    std::size_t n = 9;
    while (digit(char_at(i + n))) {
      ++n;
    }
    return n == 9 ? 0 : n;
  }

  /** @brief The length of a date, a time or both here, or `no_date`. */
  [[nodiscard]] std::size_t date_or_time() const noexcept {
    std::size_t length = 0;
    if (peek(2) == ':') {
      length = time_at(pos_);
    } else {
      if (two_digits(pos_, 0, 99) < 0 || two_digits(pos_ + 2, 0, 99) < 0 || peek(4) != '-' || peek(7) != '-') {
        return no_date;
      }
      const int year = two_digits(pos_, 0, 99) * 100 + two_digits(pos_ + 2, 0, 99);
      const int month = two_digits(pos_ + 5, 1, 12);
      const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
      const int days = month == 2                                                ? (leap ? 29 : 28)
                       : (month == 4 || month == 6 || month == 9 || month == 11) ? 30
                                                                                 : 31;
      if (month < 0 || two_digits(pos_ + 8, 1, days) < 0) {
        return no_date;
      }
      length = 10;
      const char separator = peek(10);
      if (separator == 'T' || separator == 't' || (separator == ' ' && digit(peek(11)))) {
        const std::size_t time = time_at(pos_ + 11);
        if (time == 0) {
          return no_date;
        }
        length += 1 + time;
        const char zone = peek(length);
        if (zone == 'Z' || zone == 'z') {
          ++length;
        } else if (zone == '+' || zone == '-') {
          if (two_digits(pos_ + length + 1, 0, 23) < 0 || peek(length + 3) != ':' ||
              two_digits(pos_ + length + 4, 0, 59) < 0) {
            return no_date;
          }
          length += 6;
        }
      }
    }
    return length;
  }

  string_view text_;
  vector<toml_node> &nodes_;
  string &pool_;
  vector<std::uint32_t> index_; ///< Keys by hash: the first node of each slot. A power of two, or empty.
  std::size_t pos_{0};
};

} // namespace detail

RELOCO_API result<toml_document> toml_document::parse(string_view text, allocator_ref alloc,
                                                      toml_location &where) noexcept {
  toml_document doc(text, alloc);
  {
    detail::toml_parser parser(doc, alloc);
    if (auto ok = parser.run(); !ok) {
      where = parser.location();
      return reloco::unexpected(ok.error());
    }
  }
  return doc;
}

RELOCO_API data_event toml_reader::text_event(data_kind kind, const detail::toml_text &t) const noexcept {
  data_event e;
  e.kind = kind;
  e.encoded = t.pooled && kind == data_kind::text; // it is not in the text, and dies with the document
  e.value = t.size;
  e.raw = (t.pooled ? pool_ : source_).substr(t.at, t.size).as_bytes();
  return e;
}

RELOCO_API result<data_event> toml_reader::next() noexcept {
  data_event e;
  if (state_ == state::done) {
    return e;
  }
  if (state_ == state::start) {
    state_ = state::inside;
    at_ = nodes_[0].first;
    e.kind = data_kind::begin_object;
    return e;
  }
  const bool table = nodes_[in_].kind == data_kind::begin_object;
  if (at_ == 0) {
    e.kind = table ? data_kind::end_object : data_kind::end_array;
    if (in_ == 0) {
      state_ = state::done;
    }
    at_ = nodes_[in_].next;
    in_ = nodes_[in_].parent;
    return e;
  }
  const detail::toml_node &n = nodes_[at_];
  if (table && !key_given_) {
    key_given_ = true;
    return text_event(data_kind::text, n.key);
  }
  key_given_ = false;
  if (n.kind == data_kind::text || n.kind == data_kind::number_text) {
    e = text_event(n.kind, n.text);
  } else {
    e.kind = n.kind;
    e.boolean = n.kind == data_kind::boolean && n.value != 0;
    e.value = n.value;
  }
  if (n.kind == data_kind::begin_object || n.kind == data_kind::begin_array) {
    in_ = at_;
    at_ = n.first;
  } else {
    at_ = n.next;
  }
  return e;
}

RELOCO_API result<void> toml_reader::skip() noexcept {
  if (state_ == state::inside) {
    at_ = 0;
    key_given_ = false;
    if (auto e = next(); !e) {
      return reloco::unexpected(e.error());
    }
  }
  return {};
}

RELOCO_API result<std::size_t> toml_reader::decode_string(const data_event &e, span<char> out) noexcept {
  if (e.raw.size() > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  out.first(e.raw.size()).as_writable_bytes().copy_from(e.raw);
  return e.raw.size();
}

RELOCO_API result<json> toml_reader::read_json_value_with(const data_event &first, allocator_ref alloc,
                                                          detail::json_float_parser parse_float) noexcept {
  auto decode = [](const data_event &e, span<std::byte> out) noexcept -> result<std::size_t> {
    out.first(e.raw.size()).copy_from(e.raw); // the builder allocated what the event asked for
    return e.raw.size();
  };
  return detail::json_impl::build(*this, alloc, parse_float, json_cbor_tags::error, decode, &first);
}

// ---- writer -------------------------------------------------------------------------------------------------------

namespace detail {

/** @brief Writes a document from a `json` object. It walks the tree along its links, without recursion or a stack. */
class RELOCO_POINTER toml_printer {
public:
  toml_printer(data_sink out RELOCO_LIFETIMEBOUND, json_float_formatter format_float) noexcept
      : out_(out), format_float_(format_float) {}

  [[nodiscard]] result<void> document(const json &root) noexcept {
    body(root);
    // Where the walk is: a table whose own lines are written, or an array of tables.
    value_ptr<const json> at(std::addressof(root));
    RELOCO_UNSAFE("at is always root or an entry under it, none of which changes meanwhile") {
      while (status_) {
        value_ptr<const json> next(table_from(json_impl::first_in(*at)).as_ptr());
        while (!next && at.get() != std::addressof(root)) {
          next = table_from(json_impl::next_after(*at)).as_ptr();
          if (!next) {
            at = json_impl::container_of(*at);
          }
        }
        if (!next) {
          break;
        }
        at = next;
        if (at->is_object()) {
          header(root, *at);
          body(*at);
        }
      }
    }
    return status_;
  }

private:
  /** @brief An array that is written as `[[...]]`. */
  [[nodiscard]] static bool is_table_array(const json &v) noexcept {
    if (!v.is_array() || v.empty()) {
      return false;
    }
    for (const json &e : v) {
      if (!e.is_object()) {
        return false;
      }
    }
    return true;
  }
  /** @brief The first value from @p v on that gets a header of its own. */
  [[nodiscard]] static optional<const json &> table_from(optional<const json &> v RELOCO_LIFETIMEBOUND) noexcept {
    while (v && !v->is_object() && !is_table_array(*v)) {
      v = json_impl::next_after(*v);
    }
    return v;
  }
  [[nodiscard]] static bool in_array(const json &v) noexcept {
    RELOCO_UNSAFE("callers pass an entry of a live value") { return json_impl::container_of(v)->is_array(); }
  }

  void emit(string_view text) noexcept {
    if (status_) {
      status_ = out_(text.as_bytes());
    }
  }
  void fail(error e) noexcept {
    if (status_) {
      status_ = reloco::unexpected(e);
    }
  }

  /** @brief The lines of a table: all of it that has no header of its own. */
  void body(const json &table) noexcept {
    for (auto e = json_impl::first_in(table); e && status_; e = json_impl::next_after(*e)) {
      if (e->is_null() || e->is_object() || is_table_array(*e)) {
        continue;
      }
      key(json_impl::key_of(*e));
      emit(" = ");
      value(*e);
      emit("\n");
      empty_ = false;
    }
  }

  /** @brief `[a.b]` or `[[a.b]]`, unless the tables in it say all there is to say. */
  void header(const json &root, const json &table) noexcept {
    const bool element = in_array(table);
    if (!element) {
      bool lines = false;
      for (auto e = json_impl::first_in(table); e; e = json_impl::next_after(*e)) {
        lines = lines || !(e->is_null() || e->is_object() || is_table_array(*e));
      }
      if (!lines && table_from(json_impl::first_in(table))) {
        return;
      }
    }
    emit(empty_ ? "" : "\n");
    emit(element ? "[[" : "[");
    // The links lead upwards: count the keys, then climb again for each one.
    std::size_t depth = 0;
    RELOCO_UNSAFE("table is an entry under root, so the climb ends there") {
      for (value_ptr<const json> v(std::addressof(table)); v.get() != std::addressof(root);
           v = json_impl::container_of(*v)) {
        depth += in_array(*v) ? 0U : 1U;
      }
      for (std::size_t up = depth; up != 0; --up) {
        std::size_t left = up;
        value_ptr<const json> v(std::addressof(table));
        while (in_array(*v) || --left != 0) {
          v = json_impl::container_of(*v);
        }
        key(json_impl::key_of(*v));
        emit(up == 1 ? "" : ".");
      }
    }
    emit(element ? "]]\n" : "]\n");
    empty_ = false;
  }

  /** @brief @p top on one line. */
  void value(const json &top) noexcept {
    value_ptr<const json> at(std::addressof(top));
    RELOCO_UNSAFE("at is always top or an entry under it, none of which changes meanwhile") {
      for (;;) {
        begin(*at);
        value_ptr<const json> next(entry(json_impl::first_in(*at)).as_ptr());
        const bool first = static_cast<bool>(next);
        while (!next && status_) {
          end(*at);
          if (at.get() == std::addressof(top)) {
            return;
          }
          next = entry(json_impl::next_after(*at)).as_ptr();
          if (!next) {
            at = json_impl::container_of(*at);
          }
        }
        if (!status_) {
          return;
        }
        if (!first) {
          emit(", ");
        }
        at = next;
        if (!in_array(*at)) {
          key(json_impl::key_of(*at));
          emit(" = ");
        }
      }
    }
  }
  /** @brief The first entry from @p v on that can be written. */
  [[nodiscard]] optional<const json &> entry(optional<const json &> v RELOCO_LIFETIMEBOUND) noexcept {
    while (v && v->is_null()) {
      if (in_array(*v)) {
        fail(error::unsupported_operation);
        return nullopt;
      }
      v = json_impl::next_after(*v);
    }
    return v;
  }
  void begin(const json &v) noexcept {
    switch (v.type()) {
    case json_type::boolean:
      emit(v.get<bool>().value_or(false) ? "true" : "false");
      break;
    case json_type::number_integer:
    case json_type::number_unsigned:
      integer(v);
      break;
    case json_type::number_float:
      floating(v.float_bits().value_or(0));
      break;
    case json_type::text:
      quoted(v.get<string_view>().value_or(string_view()));
      break;
    case json_type::binary:
      bytes(v.get<span<const std::byte>>().value_or(span<const std::byte>()));
      break;
    case json_type::array:
      emit("[");
      break;
    case json_type::object:
      emit("{");
      break;
    default:
      break;
    }
  }
  void end(const json &v) noexcept { emit(v.is_array() ? "]" : v.is_object() ? "}" : ""); }

  void integer(const json &v) noexcept {
    const bool negative = !v.is_number_unsigned() && v.get<std::int64_t>().value_or(0) < 0;
    std::uint64_t left = negative ? 0U - static_cast<std::uint64_t>(v.get<std::int64_t>().value_or(0))
                                  : v.get<std::uint64_t>().value_or(0);
    array<char, 20> digits{};
    std::size_t at = digits.size();
    do {
      --at;
      digits[at] = static_cast<char>('0' + left % 10U);
      left /= 10U;
    } while (left != 0);
    emit(negative ? "-" : "");
    emit(string_view(digits.as_span().subspan(at)));
  }
  void floating(std::uint64_t bits) noexcept {
    constexpr std::uint64_t infinity = 0x7FF0000000000000ULL;
    if ((bits & infinity) == infinity) {
      emit(bits << 12U != 0 ? "nan" : bits >> 63U != 0 ? "-inf" : "inf");
      return;
    }
    array<char, json_int_float_chars> text{};
    const auto size = format_float_ == nullptr ? json_format_double_int(bits, text.as_span())
                                               : result<std::size_t>(format_float_(bits, text.as_span()));
    if (!size || *size == 0 || *size > text.size()) {
      fail(size ? error::capacity_exceeded : size.error());
      return;
    }
    emit(string_view(text.as_span().first(*size)));
  }
  void bytes(span<const std::byte> data) noexcept {
    emit("\"");
    array<char, 64> chunk{};
    while (!data.empty() && status_) {
      const span<const std::byte> piece = data.first(data.size() < 48 ? data.size() : 48);
      const auto written = base64_encode(piece, chunk.as_span(), base64_variant::url_unpadded);
      if (!written) {
        fail(written.error());
        return;
      }
      emit(string_view(chunk.as_span().first(*written)));
      data = data.subspan(piece.size());
    }
    emit("\"");
  }

  void key(string_view k) noexcept {
    bool bare = !k.empty();
    for (const char c : k) {
      bare = bare && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-');
    }
    if (bare) {
      emit(k);
    } else {
      quoted(k);
    }
  }
  void quoted(string_view s) noexcept {
    if (!s.is_valid_utf8()) {
      fail(error::invalid_argument);
      return;
    }
    emit("\"");
    std::size_t begin = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
      const auto c = static_cast<unsigned char>(s[i]);
      if (c >= 0x20 && c != 0x7F && c != '"' && c != '\\') {
        continue;
      }
      emit(s.substr(begin, i - begin));
      begin = i + 1U;
      escaped(c);
    }
    emit(s.substr(begin));
    emit("\"");
  }
  void escaped(unsigned char c) noexcept {
    constexpr string_view hex("0123456789abcdef");
    array<char, 6> out{'\\', 'u', '0', '0', hex[c >> 4U], hex[c & 15U]};
    std::size_t size = 2;
    switch (c) {
    case '"':
    case '\\':
      out[1] = static_cast<char>(c);
      break;
    case '\b':
      out[1] = 'b';
      break;
    case '\t':
      out[1] = 't';
      break;
    case '\n':
      out[1] = 'n';
      break;
    case '\f':
      out[1] = 'f';
      break;
    case '\r':
      out[1] = 'r';
      break;
    default:
      size = 6;
    }
    emit(string_view(out.as_span().first(size)));
  }

  data_sink out_;
  json_float_formatter format_float_;
  result<void> status_{};
  bool empty_{true}; ///< Nothing was written yet.
};

RELOCO_API result<void> write_toml_document(const json &root, data_sink out,
                                            json_float_formatter format_float) noexcept {
  if (!root.is_object()) {
    return reloco::unexpected(error::invalid_argument);
  }
  return toml_printer(out, format_float).document(root);
}

} // namespace detail
