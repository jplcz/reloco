// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file yaml.ipp
 * @brief Out-of-line bodies for `yaml.hpp`. Included from it inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail {

/**
 * @brief Fills a `yaml_document` from its text.
 *
 * It goes from token to token. What is open is kept in the tree: an open mapping or sequence has its column in `value`,
 * and `slot_` is a value that is still to come, after a key or a dash.
 */
class RELOCO_OWNER yaml_parser : public document_builder {
public:
  yaml_parser(yaml_document &doc RELOCO_LIFETIMEBOUND, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : document_builder(doc.text_, doc.nodes_, doc.pool_, alloc), anchors_(alloc) {}

  /** @brief Where the text goes on after the document. */
  [[nodiscard]] result<std::size_t> run() noexcept {
    if (text_.size() >= UINT32_MAX) {
      return fail(error::capacity_exceeded);
    }
    RELOCO_RETURN_IF_ERROR(check_characters());
    RELOCO_RETURN_IF_ERROR(nodes_.try_push_back(document_node{}));
    nodes_[0].kind = data_kind::null;
    if (starts("\xEF\xBB\xBF")) {
      pos_ += 3;
      line_ = pos_;
    }
    RELOCO_RETURN_IF_ERROR(directives());
    slot_.wanted = true;
    for (;;) {
      skip_to_token();
      if (at_document_end()) {
        break;
      }
      RELOCO_RETURN_IF_ERROR(slot_.wanted ? value() : entry());
    }
    if (slot_.wanted) {
      RELOCO_RETURN_IF_ERROR(put_null());
    }
    while (open_) {
      close();
    }
    return finish();
  }

private:
  enum class tag : std::uint8_t { none, text, integer, number, boolean, null, mapping, sequence };

  /** @brief A value that is still to come. */
  struct slot {
    bool wanted{false};
    bool inside{false};  ///< Of `parent`; else it is the whole document.
    bool compact{false}; ///< In the line of a dash, where a mapping or sequence may begin; not in that of a key.
    std::uint32_t parent{0};
    int indent{-1}; ///< Its lines are further to the right than this.
    document_text key{};
    std::uint32_t hash{0};
    document_text anchor{};
    tag type{tag::none};
    std::size_t properties_line{SIZE_MAX}; ///< The line of its anchor or tag.
  };
  struct anchor {
    document_text name{};
    std::uint32_t node{0};
  };

  // ---- characters ----

  [[nodiscard]] static bool blank(char c) noexcept { return c == ' ' || c == '\t' || c == '\r'; }
  /** @brief A blank, a line end, or the end of the text. */
  [[nodiscard]] bool gap(std::size_t at) const noexcept {
    return at >= text_.size() || blank(text_[at]) || text_[at] == '\n';
  }
  [[nodiscard]] static bool bracket(char c) noexcept {
    return c == ',' || c == '[' || c == ']' || c == '{' || c == '}';
  }
  void skip_blank() noexcept {
    while (blank(peek())) {
      ++pos_;
    }
  }
  void next_line() noexcept {
    ++pos_;
    line_ = pos_;
    fresh_ = true;
  }
  /** @brief Passes blanks, comments and line ends. */
  void skip_to_token() noexcept {
    for (;;) {
      skip_blank();
      if (peek() == '#' && (pos_ == line_ || blank(text_[pos_ - 1]))) {
        while (!at_end() && peek() != '\n') {
          ++pos_;
        }
      }
      if (peek() != '\n') {
        return;
      }
      next_line();
    }
  }
  /** @brief The column of a token; for the first one in a line, how many spaces there are before it. */
  [[nodiscard]] int column() const noexcept {
    std::size_t at = pos_;
    if (fresh_) {
      at = line_;
      while (at < pos_ && text_[at] == ' ') {
        ++at;
      }
    }
    return static_cast<int>(std::min(at - line_, std::size_t{0x7FFFFFFF}));
  }
  /** @brief Whether there are tabs where a mapping or sequence begins. */
  [[nodiscard]] bool after_tab() const noexcept { return pos_ != line_ && text_[pos_ - 1] == '\t'; }
  [[nodiscard]] bool marker(std::size_t at) const noexcept {
    const string_view s = text_.substr(at, 3);
    return (s == "---" || s == "...") && gap(at + 3);
  }
  [[nodiscard]] bool at_document_end() const noexcept { return at_end() || (pos_ == line_ && marker(pos_)); }
  [[nodiscard]] bool dash() const noexcept { return peek() == '-' && gap(pos_ + 1); }

  // ---- the document ----

  [[nodiscard]] status directives() noexcept {
    bool any = false;
    for (;;) {
      skip_to_token();
      if (peek() != '%' || pos_ != line_) {
        break;
      }
      any = true;
      if (starts("%TAG")) {
        return fail(error::unsupported_operation);
      }
      if (starts("%YAML") && blank(char_at(pos_ + 5))) {
        RELOCO_RETURN_IF_ERROR(version());
      }
      while (!at_end() && peek() != '\n') {
        ++pos_;
      }
    }
    if (starts("---") && pos_ == line_ && gap(pos_ + 3)) {
      pos_ += 3;
      fresh_ = false;
      return {};
    }
    fresh_ = true;
    return any ? status(fail()) : status();
  }
  /** @brief `%YAML 1.2`, once. */
  [[nodiscard]] status version() noexcept {
    pos_ += 5;
    skip_blank();
    if (versioned_ || !digit(peek()) || peek(1) != '.' || !digit(peek(2))) {
      return fail();
    }
    if (peek() != '1') {
      return fail(error::unsupported_operation);
    }
    versioned_ = true;
    pos_ += 3;
    return end_of_line();
  }
  [[nodiscard]] result<std::size_t> finish() noexcept {
    while (starts("...") && marker(pos_)) {
      pos_ += 3;
      RELOCO_RETURN_IF_ERROR(end_of_line());
      skip_to_token();
    }
    return pos_;
  }
  /** @brief After a value: nothing but a comment may follow in its line. */
  [[nodiscard]] status end_of_line() noexcept {
    const std::size_t from = pos_;
    skip_blank();
    return at_end() || peek() == '\n' || (peek() == '#' && pos_ != from) ? status() : fail();
  }

  // ---- the tree ----

  /** @brief Puts @p n where a value was still to come. */
  [[nodiscard]] RELOCO_NOINLINE result<std::uint32_t> put(document_node n) noexcept {
    std::uint32_t at = 0;
    if (slot_.inside) {
      n.key = slot_.key;
      n.hash = slot_.hash;
      RELOCO_ASSIGN_OR_RETURN(at, add(slot_.parent, n));
    } else {
      n.depth = 1;
      nodes_[0] = n;
    }
    if (slot_.anchor.size != 0) {
      RELOCO_RETURN_IF_ERROR(anchors_.try_push_back(anchor{slot_.anchor, at}));
    }
    slot_ = {};
    return at;
  }
  [[nodiscard]] status put_null() noexcept { return put_plain({}); }
  /** @brief Opens a mapping or sequence whose entries begin in @p column. */
  [[nodiscard]] result<std::uint32_t> open(data_kind kind, int column) noexcept {
    const tag wanted = kind == data_kind::begin_object ? tag::mapping : tag::sequence;
    if (slot_.type != tag::none && slot_.type != wanted) {
      return fail();
    }
    document_node n;
    n.kind = kind;
    n.open = true;
    n.value = static_cast<std::uint64_t>(column);
    return put(n);
  }
  [[nodiscard]] status open_block(data_kind kind) noexcept {
    if (after_tab() || (!fresh_ && !slot_.compact)) {
      return fail();
    }
    if (slot_.properties_line == line_) {
      return fail(kind == data_kind::begin_object ? error::unsupported_operation : error::bad_message);
    }
    RELOCO_ASSIGN_OR_RETURN(innermost_, open(kind, column()));
    open_ = true;
    return {};
  }
  /** @brief Closes the innermost one. */
  void close() noexcept {
    document_node &n = nodes_[innermost_];
    n.open = false;
    n.value = 0;
    open_ = innermost_ != 0;
    innermost_ = n.parent;
  }

  // ---- by indentation ----

  /** @brief At an entry of one of the open mappings and sequences. */
  [[nodiscard]] status entry() noexcept {
    const int at = column();
    for (;; close()) {
      if (!open_ || !fresh_) {
        return fail(); // something after the whole, or after a value in its line
      }
      const document_node &n = nodes_[innermost_];
      const int indent = static_cast<int>(n.value);
      if (at > indent) {
        return fail();
      }
      if (at == indent && (n.kind == data_kind::begin_object || dash())) {
        break;
      }
    }
    if (after_tab()) {
      return fail();
    }
    return next_entry(at);
  }
  /** @brief Reads a dash, or a key: a value is to come. */
  [[nodiscard]] status next_entry(int at) noexcept {
    slot next;
    next.wanted = true;
    next.inside = true;
    next.parent = innermost_;
    next.indent = at;
    if (nodes_[innermost_].kind == data_kind::begin_array) {
      ++pos_;
      next.compact = true;
    } else {
      RELOCO_ASSIGN_OR_RETURN(next.key, key(false));
      skip_blank();
      if (peek() != ':' || !gap(pos_ + 1)) {
        return fail();
      }
      ++pos_;
      RELOCO_ASSIGN_OR_RETURN(next.hash, new_key(innermost_, next.key));
    }
    slot_ = next;
    fresh_ = false;
    return {};
  }
  /** @brief The hash of @p key, which is not yet in @p mapping. */
  [[nodiscard]] result<std::uint32_t> new_key(std::uint32_t mapping, document_text key) noexcept {
    const std::uint32_t hash = hash_of(mapping, view(key));
    if (find(mapping, view(key), hash) != 0) {
      return fail(error::already_exists);
    }
    return hash;
  }

  /** @brief At what may be the value of `slot_`. */
  [[nodiscard]] status value() noexcept {
    if (fresh_) {
      const int at = column();
      const bool in_mapping = slot_.inside && nodes_[slot_.parent].kind == data_kind::begin_object;
      if (at <= slot_.indent && !(at == slot_.indent && in_mapping && dash())) {
        return put_null(); // it belongs to something further out
      }
    }
    const char c = peek();
    if (c == '&' || c == '!') {
      return property();
    }
    if (dash()) {
      RELOCO_RETURN_IF_ERROR(open_block(data_kind::begin_array));
      return next_entry(column());
    }
    if ((c == '?' || c == ':') && gap(pos_ + 1)) {
      return fail(error::unsupported_operation);
    }
    if (c == '|' || c == '>') {
      RELOCO_ASSIGN_OR_RETURN(const document_text t, block_text());
      return put_text(t);
    }
    if (c == '[' || c == '{') {
      RELOCO_RETURN_IF_ERROR(brackets());
      return end_of_value();
    }
    if (c == '*') {
      RELOCO_RETURN_IF_ERROR(alias());
      return end_of_value();
    }
    if (key_ahead()) {
      RELOCO_RETURN_IF_ERROR(open_block(data_kind::begin_object));
      return next_entry(column());
    }
    if (c == '"' || c == '\'') {
      RELOCO_ASSIGN_OR_RETURN(const document_text t, quoted());
      RELOCO_RETURN_IF_ERROR(end_of_value());
      return put_text(t);
    }
    RELOCO_ASSIGN_OR_RETURN(const document_text t, plain(false, true));
    RELOCO_RETURN_IF_ERROR(end_of_value());
    return put_plain(t);
  }
  /** @brief `end_of_line`, and a hint if it was meant as a key. */
  [[nodiscard]] status end_of_value() noexcept {
    const auto ok = end_of_line();
    return !ok && peek() == ':' && gap(pos_ + 1) ? status(fail(error::unsupported_operation)) : ok;
  }
  /** @brief Whether there is a key here, with its colon in the same line. */
  [[nodiscard]] bool key_ahead() const noexcept {
    std::size_t at = pos_;
    const char quote = peek();
    if (quote == '"' || quote == '\'') {
      for (++at;; ++at) {
        const char c = char_at(at);
        if (at >= text_.size() || c == '\n') {
          return false;
        }
        if (c == '\\' && quote == '"') {
          ++at;
        } else if (c == quote) {
          if (quote == '"' || char_at(at + 1) != quote) {
            break;
          }
          ++at;
        }
      }
      for (++at; blank(char_at(at)); ++at) {
      }
      return char_at(at) == ':' && gap(at + 1);
    }
    for (; at < text_.size() && text_[at] != '\n'; ++at) {
      if (text_[at] == ':' && gap(at + 1)) {
        return true;
      }
      if (text_[at] == '#' && at != pos_ && blank(text_[at - 1])) {
        return false;
      }
    }
    return false;
  }

  /** @brief A key: a string in one line. */
  [[nodiscard]] result<document_text> key(bool in_brackets) noexcept {
    const char c = peek();
    if (c == '&' || c == '!' || c == '*' || c == '[' || c == '{' || ((c == '?' || c == ':') && gap(pos_ + 1))) {
      return fail(error::unsupported_operation);
    }
    if (c == '"' || c == '\'') {
      const std::size_t line = line_;
      const auto t = quoted();
      return t && line != line_ && !in_brackets ? result<document_text>(fail()) : t;
    }
    const auto t = plain(in_brackets, in_brackets);
    return t && view(*t) == "<<" ? result<document_text>(fail(error::unsupported_operation)) : t;
  }

  // ---- anchors, aliases and tags ----

  /** @brief Reads the characters of a name. */
  [[nodiscard]] document_text name() noexcept {
    const std::size_t from = pos_;
    while (!gap(pos_) && !bracket(peek())) {
      ++pos_;
    }
    return in_source(from, pos_);
  }
  /** @brief If the first is in a line before, the second is that of a key. */
  [[nodiscard]] unexpected<error> fail_twice() const noexcept {
    return fail(before_ != line_ ? error::unsupported_operation : error::bad_message);
  }
  [[nodiscard]] status property() noexcept {
    const bool is_anchor = peek() == '&';
    before_ = slot_.properties_line;
    slot_.properties_line = line_;
    if (is_anchor) {
      ++pos_;
      if (slot_.anchor.size != 0) {
        return fail_twice();
      }
      slot_.anchor = name();
      return slot_.anchor.size != 0 && (gap(pos_) || in_brackets_) ? status() : fail();
    }
    if (slot_.type != tag::none) {
      return fail_twice();
    }
    const document_text text = name();
    const string_view t = view(text);
    constexpr array<string_view, 8> names{{"!", "!!str", "!!int", "!!float", "!!bool", "!!null", "!!map", "!!seq"}};
    for (std::size_t i = 0; i < names.size(); ++i) {
      if (t == names[i]) {
        slot_.type = i == 0 ? tag::text : static_cast<tag>(i);
        return gap(pos_) || in_brackets_ ? status() : fail();
      }
    }
    return fail(error::unsupported_operation);
  }
  /** @brief Puts a copy of what has the anchor. */
  [[nodiscard]] status alias() noexcept {
    if (slot_.properties_line != SIZE_MAX) {
      before_ = slot_.properties_line;
      return fail_twice();
    }
    const std::size_t begin = pos_;
    ++pos_;
    const document_text t = name();
    std::size_t i = anchors_.size();
    while (i != 0 && view(anchors_[i - 1].name) != view(t)) {
      --i;
    }
    if (i == 0) {
      return fail_at(begin, t.size == 0 ? error::bad_message : error::not_found);
    }
    const std::uint32_t source = anchors_[i - 1].node;
    if (nodes_[source].open) {
      return fail_at(begin); // it would be in itself
    }
    return copy(source);
  }
  [[nodiscard]] document_node copy_of(std::uint32_t source) const noexcept {
    document_node n = nodes_[source];
    n.first = 0;
    n.last = 0;
    n.next = 0;
    n.same_slot = 0;
    return n;
  }
  /** @brief Adds a copy of @p from to @p to, without what is in there. */
  [[nodiscard]] RELOCO_NOINLINE result<std::uint32_t> copy_entry(std::uint32_t from, std::uint32_t to) noexcept {
    document_node n = copy_of(from);
    if (nodes_[to].kind == data_kind::begin_object) {
      n.hash = hash_of(to, view(n.key));
    }
    return add(to, n);
  }
  [[nodiscard]] status copy(const std::uint32_t source) noexcept {
    std::uint32_t from = source;
    const document_node top = copy_of(source);
    RELOCO_ASSIGN_OR_RETURN(std::uint32_t to, put(top));
    const std::uint32_t whole = to;
    const std::size_t limit = std::min(std::size_t{UINT32_MAX} - 1, 1000 + 20 * std::min(text_.size(), SIZE_MAX / 40));
    for (;;) {
      if (nodes_[from].first != 0) {
        from = nodes_[from].first; // `to` is the parent of its copy
      } else {
        while (from != source && nodes_[from].next == 0) {
          from = nodes_[from].parent;
          to = nodes_[to].parent;
        }
        if (from == source) {
          return {};
        }
        from = nodes_[from].next;
        to = nodes_[to].parent;
      }
      RELOCO_ASSERT(to >= whole, "yaml: copied outside of the copy");
      if (nodes_.size() >= limit) {
        return fail(error::capacity_exceeded);
      }
      RELOCO_ASSIGN_OR_RETURN(to, copy_entry(from, to));
    }
  }

  // ---- in brackets ----

  /** @brief To the next token in brackets; its lines are as far to the right as others of the value. */
  [[nodiscard]] status skip_in_brackets(int indent) noexcept {
    skip_to_token();
    if (at_document_end() || (fresh_ && column() <= indent)) {
      return fail();
    }
    return {};
  }
  /** @brief `[...]` or `{...}`, with all that is in there. */
  [[nodiscard]] status brackets() noexcept {
    in_brackets_ = true;
    const int indent = slot_.indent;
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t whole, open_bracket());
    std::uint32_t in = whole;
    bool need_comma = false;
    for (;;) {
      RELOCO_RETURN_IF_ERROR(skip_in_brackets(indent));
      const bool sequence = nodes_[in].kind == data_kind::begin_array;
      const char c = peek();
      if (c == (sequence ? ']' : '}')) {
        ++pos_;
        nodes_[in].open = false;
        nodes_[in].value = 0;
        if (in == whole) {
          break;
        }
        in = nodes_[in].parent;
        need_comma = true;
        continue;
      }
      if (need_comma) {
        if (c != ',') {
          return fail(sequence && c == ':' ? error::unsupported_operation : error::bad_message);
        }
        ++pos_;
        need_comma = false;
        continue;
      }
      slot_ = {};
      slot_.inside = true;
      slot_.parent = in;
      slot_.indent = indent;
      if (!sequence) {
        RELOCO_RETURN_IF_ERROR(key_in_brackets(in, indent));
      }
      RELOCO_RETURN_IF_ERROR(properties_in_brackets(indent));
      const char v = peek();
      if (v == '[' || v == '{') {
        RELOCO_ASSIGN_OR_RETURN(in, open_bracket());
        continue;
      }
      RELOCO_RETURN_IF_ERROR(value_in_brackets(sequence));
      need_comma = true;
    }
    in_brackets_ = false;
    fresh_ = false;
    return {};
  }
  [[nodiscard]] result<std::uint32_t> open_bracket() noexcept {
    const auto at = open(peek() == '[' ? data_kind::begin_array : data_kind::begin_object, 0);
    if (at) {
      ++pos_;
    }
    return at;
  }
  [[nodiscard]] status key_in_brackets(std::uint32_t in, int indent) noexcept {
    const bool is_quoted = peek() == '"' || peek() == '\'';
    RELOCO_ASSIGN_OR_RETURN(slot_.key, key(true));
    const document_text k = slot_.key;
    RELOCO_ASSIGN_OR_RETURN(slot_.hash, new_key(in, k));
    RELOCO_RETURN_IF_ERROR(skip_in_brackets(indent));
    if (peek() == ':' && (is_quoted || gap(pos_ + 1) || bracket(peek(1)))) {
      ++pos_;
      return skip_in_brackets(indent);
    }
    return peek() == ',' || peek() == '}' ? status() : fail();
  }
  [[nodiscard]] status properties_in_brackets(int indent) noexcept {
    while (peek() == '&' || peek() == '!') {
      RELOCO_RETURN_IF_ERROR(property());
      RELOCO_RETURN_IF_ERROR(skip_in_brackets(indent));
    }
    return {};
  }
  [[nodiscard]] status value_in_brackets(bool sequence) noexcept {
    const char c = peek();
    if (c == ',' || c == '}' || c == ']') {
      return sequence && slot_.properties_line == SIZE_MAX ? status(fail()) : put_null(); // [,] but {a: ,}
    }
    if (c == '*') {
      return alias();
    }
    if ((c == '?' || c == ':') && gap(pos_ + 1)) {
      return fail(error::unsupported_operation);
    }
    if (c == '"' || c == '\'') {
      RELOCO_ASSIGN_OR_RETURN(const document_text t, quoted());
      return put_text(t);
    }
    RELOCO_ASSIGN_OR_RETURN(const document_text t, plain(true, true));
    return put_plain(t);
  }

  // ---- strings ----

  /** @brief At a line end inside of a string: goes to where it goes on, and gives how many line ends there were. 0 if
   * the lines of the value end there, which leaves `pos_` where it was. */
  [[nodiscard]] std::size_t fold() noexcept {
    const std::size_t pos = pos_;
    const std::size_t line = line_;
    const bool fresh = fresh_;
    std::size_t lines = 0;
    while (peek() == '\n') {
      next_line();
      ++lines;
      skip_blank();
    }
    if (at_document_end() || column() <= slot_.indent) {
      pos_ = pos;
      line_ = line;
      fresh_ = fresh;
      return 0;
    }
    return lines;
  }
  /** @brief One line end becomes a space, and more of them one less. */
  [[nodiscard]] status keep_folds(std::size_t lines) noexcept {
    if (lines == 1) {
      return pool_.try_push_back(' ');
    }
    for (; lines > 1; --lines) {
      RELOCO_RETURN_IF_ERROR(pool_.try_push_back('\n'));
    }
    return {};
  }

  /** @brief The end of what is in this line of a plain string. */
  [[nodiscard]] std::size_t plain_end(bool in_brackets) const noexcept {
    std::size_t end = pos_;
    for (std::size_t at = pos_; at < text_.size() && text_[at] != '\n'; ++at) {
      const char c = text_[at];
      if ((in_brackets && bracket(c)) || (c == '#' && at != line_ && blank(text_[at - 1])) ||
          (c == ':' && (gap(at + 1) || (in_brackets && bracket(char_at(at + 1)))))) {
        break;
      }
      if (!blank(c)) {
        end = at + 1;
      }
    }
    return end;
  }
  [[nodiscard]] result<document_text> plain(bool in_brackets, bool may_span_lines) noexcept {
    const char c = peek();
    if (((c == '-' || c == '?' || c == ':') && (gap(pos_ + 1) || (in_brackets && bracket(peek(1))))) || bracket(c) ||
        string_view("#&*!|>'\"%@`").contains(c)) {
      return fail();
    }
    const std::size_t begin = pos_;
    const std::size_t pooled = pool_.size();
    std::size_t end = plain_end(in_brackets);
    pos_ = end;
    bool folded = false;
    while (may_span_lines) {
      const std::size_t line = line_;
      const bool fresh = fresh_;
      skip_blank();
      const std::size_t lines = peek() == '\n' ? fold() : 0;
      if (lines == 0 || peek() == '#' || (in_brackets && (bracket(peek()) || peek() == ':'))) {
        pos_ = end;
        line_ = line;
        fresh_ = fresh;
        break;
      }
      const std::size_t line_end = plain_end(in_brackets);
      if (line_end == pos_) {
        return fail(); // a colon
      }
      if (!folded) {
        RELOCO_RETURN_IF_ERROR(keep(begin, end));
        folded = true;
      }
      RELOCO_RETURN_IF_ERROR(keep_folds(lines));
      RELOCO_RETURN_IF_ERROR(keep(pos_, line_end));
      pos_ = line_end;
      end = line_end;
      skip_blank();
      if (!in_brackets && peek() == ':') {
        return fail(); // a key in the middle of a string
      }
      pos_ = line_end;
      fresh_ = false;
    }
    return folded ? in_pool(pooled) : in_source(begin, end);
  }

  [[nodiscard]] result<document_text> quoted() noexcept {
    const char quote = peek();
    ++pos_;
    const std::size_t begin = pos_;
    const std::size_t pooled = pool_.size();
    std::size_t from = begin;  // from here on, not yet in the pool
    std::size_t solid = begin; // after the last character that is not a blank
    bool decoded = false;
    for (;;) {
      const char c = peek();
      if (at_end()) {
        return fail();
      }
      if (c == '\n') {
        decoded = true;
        RELOCO_RETURN_IF_ERROR(keep(from, solid));
        const std::size_t lines = fold();
        if (lines == 0) {
          return fail();
        }
        RELOCO_RETURN_IF_ERROR(keep_folds(lines));
        from = pos_;
        solid = pos_;
        continue;
      }
      if (c == quote && !(quote == '\'' && peek(1) == quote)) {
        break;
      }
      if (c == quote || (c == '\\' && quote == '"')) {
        decoded = true;
        RELOCO_RETURN_IF_ERROR(keep(from, pos_));
        RELOCO_RETURN_IF_ERROR(c == quote ? quote_twice() : escape());
        from = pos_;
        solid = pos_;
        continue;
      }
      ++pos_;
      solid = blank(c) ? solid : pos_;
    }
    fresh_ = false;
    const std::size_t end = pos_;
    ++pos_;
    if (!decoded) {
      return in_source(begin, end);
    }
    RELOCO_RETURN_IF_ERROR(keep(from, end));
    return in_pool(pooled);
  }
  [[nodiscard]] status quote_twice() noexcept {
    pos_ += 2;
    return pool_.try_push_back('\'');
  }
  /** @brief The number in @p digits hexadecimal digits after @p at. */
  [[nodiscard]] optional<std::uint32_t> hexadecimal(std::size_t at, std::size_t digits) const noexcept {
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < digits; ++i) {
      const int d = digit_of(char_at(at + i));
      if (d >= 16) {
        return nullopt;
      }
      v = v * 16 + static_cast<std::uint32_t>(d);
    }
    return v;
  }
  /** @brief At a backslash: adds what it stands for to the pool. */
  [[nodiscard]] status escape() noexcept {
    const char c = peek(1);
    if (c == '\n' || (c == '\r' && peek(2) == '\n')) {
      pos_ += c == '\n' ? 1 : 2;
      const std::size_t lines = fold();
      if (lines == 0) {
        return fail();
      }
      return lines == 1 ? status() : keep_folds(lines);
    }
    std::size_t length = 2;
    std::uint32_t code = 0;
    switch (c) {
    case '0':
      break;
    case 'a':
      code = 7;
      break;
    case 'b':
      code = 8;
      break;
    case 't':
    case '\t':
      code = 9;
      break;
    case 'n':
      code = 10;
      break;
    case 'v':
      code = 11;
      break;
    case 'f':
      code = 12;
      break;
    case 'r':
      code = 13;
      break;
    case 'e':
      code = 27;
      break;
    case ' ':
    case '"':
    case '/':
    case '\\':
      code = static_cast<std::uint32_t>(c);
      break;
    case 'N':
      code = 0x85;
      break;
    case '_':
      code = 0xA0;
      break;
    case 'L':
      code = 0x2028;
      break;
    case 'P':
      code = 0x2029;
      break;
    case 'x':
    case 'u':
    case 'U': {
      const std::size_t digits = c == 'x' ? 2 : c == 'u' ? 4 : 8;
      const auto v = hexadecimal(pos_ + 2, digits);
      if (!v) {
        return fail();
      }
      code = *v;
      length += digits;
      // Two for one character, as JSON has them.
      if (const auto low =
              code >> 10U == 0x36 && peek(6) == '\\' && peek(7) == 'u' ? hexadecimal(pos_ + 8, 4) : nullopt;
          low && *low >> 10U == 0x37) {
        code = 0x10000 + ((code & 0x3FFU) << 10U | (*low & 0x3FFU));
        length += 6;
      }
      break;
    }
    default:
      return fail();
    }
    const utf8_encoded e = encode_utf8(static_cast<char32_t>(code));
    if (e.length == 0) {
      return fail();
    }
    pos_ += length;
    return pool_.try_append(e.view());
  }

  /** @brief `|` or `>`, and the lines after it. */
  [[nodiscard]] result<document_text> block_text() noexcept {
    const bool folded = peek() == '>';
    ++pos_;
    char ending = 0; // `-`: without the last line end; `+`: with all of them
    int indent = -1;
    for (int i = 0; i < 2; ++i) {
      const char c = peek();
      if ((c == '-' || c == '+') && ending == 0) {
        ending = c;
        ++pos_;
      } else if (c >= '1' && c <= '9' && indent < 0) {
        indent = std::max(slot_.indent, 0) + (c - '0');
        ++pos_;
      }
    }
    RELOCO_RETURN_IF_ERROR(end_of_line());
    while (!at_end() && peek() != '\n') {
      ++pos_;
    }
    if (!at_end()) {
      next_line();
    }
    const std::size_t pooled = pool_.size();
    std::size_t breaks = 0;     // line ends that are not yet in the pool
    bool any = false;           // lines that are not empty
    bool last_indented = false; // more than the others
    int widest = 0;             // of the empty lines at first
    while (!at_end()) {
      std::size_t at = pos_;
      while (char_at(at) == ' ' && (indent < 0 || at - pos_ < static_cast<std::size_t>(indent))) {
        ++at;
      }
      const auto spaces = static_cast<int>(std::min(at - pos_, std::size_t{0x7FFFFFFF}));
      const std::size_t content = char_at(at) == '\r' && char_at(at + 1) == '\n' ? at + 1 : at;
      if (char_at(content) == '\n' && at < text_.size()) {
        widest = std::max(widest, spaces);
        pos_ = content;
        next_line();
        ++breaks;
        continue;
      }
      if (at >= text_.size()) {
        breaks += at != pos_ ? 1U : 0U;
        pos_ = at;
        break;
      }
      if (text_[at] == '\t' && spaces <= slot_.indent) {
        return fail();
      }
      if (spaces <= slot_.indent || (indent >= 0 && spaces < indent) || (at == pos_ && marker(at))) {
        break;
      }
      if (indent < 0) {
        if (widest > spaces) {
          return fail(); // an empty line further to the right than the first
        }
        indent = spaces;
      }
      const bool indented = blank(text_[at]);
      if (folded && any && !indented && !last_indented) {
        RELOCO_RETURN_IF_ERROR(keep_folds(breaks));
      } else {
        RELOCO_RETURN_IF_ERROR(keep_breaks(breaks));
      }
      breaks = 0;
      any = true;
      last_indented = indented;
      pos_ = at;
      while (!at_end() && peek() != '\n') {
        ++pos_;
      }
      const std::size_t end = !at_end() && text_[pos_ - 1] == '\r' && pos_ != at ? pos_ - 1 : pos_;
      RELOCO_RETURN_IF_ERROR(keep(at, end));
      if (!at_end()) {
        next_line();
      }
      breaks = 1; // also at the end of the text
    }
    if (ending == '+') {
      RELOCO_RETURN_IF_ERROR(keep_breaks(breaks));
    } else if (ending == 0 && any && breaks != 0) {
      RELOCO_RETURN_IF_ERROR(keep_breaks(1));
    }
    fresh_ = true;
    return in_pool(pooled);
  }
  [[nodiscard]] status keep_breaks(std::size_t count) noexcept {
    for (; count != 0; --count) {
      RELOCO_RETURN_IF_ERROR(pool_.try_push_back('\n'));
    }
    return {};
  }

  // ---- scalars ----

  /** @brief A string that was marked as one. */
  [[nodiscard]] status put_text(const document_text &t) noexcept {
    if (slot_.type != tag::none && slot_.type != tag::text) {
      return put_plain(t); // !!int "7"
    }
    document_node n;
    n.kind = data_kind::text;
    n.text = t;
    RELOCO_RETURN_IF_ERROR(put(n));
    return {};
  }
  /** @brief What a plain string stands for. */
  [[nodiscard]] status put_plain(const document_text &t) noexcept {
    document_node n;
    n.kind = data_kind::text;
    n.text = t;
    if (slot_.type != tag::text) {
      RELOCO_RETURN_IF_ERROR(resolve(n));
    }
    const data_kind k = n.kind;
    const bool integer = k == data_kind::integer || k == data_kind::unsigned_integer;
    bool good = true;
    switch (slot_.type) {
    case tag::none:
    case tag::text:
      break;
    case tag::integer:
      good = integer;
      break;
    case tag::number:
      good = integer || k == data_kind::number_text || k == data_kind::float_bits;
      break;
    case tag::boolean:
      good = k == data_kind::boolean;
      break;
    case tag::null:
      good = k == data_kind::null;
      break;
    case tag::mapping:
    case tag::sequence:
      good = false;
      break;
    }
    if (!good) {
      return fail();
    }
    RELOCO_RETURN_IF_ERROR(put(n));
    return {};
  }
  /** @brief Whether @p s is @p word in lower case, in upper case, or with one capital letter. */
  [[nodiscard]] static bool is_word(string_view s, string_view word) noexcept {
    if (s.size() != word.size()) {
      return false;
    }
    bool lower = true;
    bool upper = true;
    bool capital = true;
    for (std::size_t i = 0; i < s.size(); ++i) {
      const char big = static_cast<char>(word[i] - 'a' + 'A');
      lower = lower && s[i] == word[i];
      upper = upper && s[i] == big;
      capital = capital && s[i] == (i == 0 ? big : word[i]);
    }
    return lower || upper || capital;
  }
  [[nodiscard]] status resolve(document_node &n) noexcept {
    const string_view s = view(n.text);
    if (s.empty() || s == "~" || is_word(s, "null")) {
      n.kind = data_kind::null;
      return {};
    }
    if (is_word(s, "true") || is_word(s, "false")) {
      n.kind = data_kind::boolean;
      n.value = s.size() == 4 ? 1 : 0;
      return {};
    }
    const bool negative = s[0] == '-';
    const std::size_t sign = negative || s[0] == '+' ? 1 : 0;
    const string_view rest = s.substr(sign);
    if (rest.size() == 4 && rest[0] == '.' &&
        (is_word(rest.substr(1), "inf") || (sign == 0 && (is_word(rest.substr(1), "nan") || rest == ".NaN")))) {
      n.kind = data_kind::float_bits;
      const bool infinite = is_word(rest.substr(1), "inf");
      n.value = (infinite ? 0x7FF0000000000000ULL : 0x7FF8000000000000ULL) | (negative ? 1ULL << 63U : 0);
      return {};
    }
    if (sign == 0 && rest.size() > 2 && rest[0] == '0' && (rest[1] == 'x' || rest[1] == 'o')) {
      return integer(rest.substr(2), rest[1] == 'x' ? 16 : 8, false, n) ? status() : fail(error::out_of_range);
    }
    const auto run = [&](std::size_t &at) noexcept {
      const std::size_t from = at;
      while (at < rest.size() && digit(rest[at])) {
        ++at;
      }
      return at - from;
    };
    std::size_t at = 0;
    const std::size_t whole = run(at);
    if (whole == rest.size()) {
      return integer(rest, 10, negative, n) ? status() : fail(error::out_of_range);
    }
    std::size_t fraction = 0;
    if (rest[at] == '.') {
      ++at;
      fraction = run(at);
    }
    if (whole + fraction == 0) {
      return {};
    }
    const std::size_t mantissa = at;
    if (at < rest.size() && (rest[at] == 'e' || rest[at] == 'E')) {
      ++at;
      at += at < rest.size() && (rest[at] == '+' || rest[at] == '-') ? 1U : 0U;
      if (run(at) == 0) {
        return {};
      }
    }
    if (at != rest.size()) {
      return {};
    }
    return number(sign, whole, fraction, mantissa, n);
  }
  /** @brief Leaves it a string if there is anything but digits. False if it has more than 64 bits. */
  [[nodiscard]] static bool integer(string_view digits, unsigned base, bool negative, document_node &n) noexcept {
    std::uint64_t v = 0;
    bool fits = true;
    for (const char c : digits) {
      const auto d = static_cast<unsigned>(digit_of(c));
      if (d >= base) {
        return true;
      }
      fits = fits && v <= (UINT64_MAX - d) / base;
      v = v * base + d;
    }
    if (!fits || (negative && v > std::uint64_t{1} << 63U)) {
      return false;
    }
    n.kind = negative && v != 0 ? data_kind::integer : data_kind::unsigned_integer;
    n.value = negative ? 0 - v : v;
    return true;
  }
  /** @brief A number that is not whole, as JSON writes it: `.5`, `5.` and `05.5` are not. */
  [[nodiscard]] status number(std::size_t sign, std::size_t whole, std::size_t fraction, std::size_t mantissa,
                              document_node &n) noexcept {
    n.kind = data_kind::number_text;
    // The pool may move while it grows: from the text by position.
    const document_text t = n.text;
    std::size_t zeros = 0;
    while (zeros + 1 < whole && view(t)[sign + zeros] == '0') {
      ++zeros;
    }
    const char first = view(t)[0];
    if (whole != 0 && zeros == 0 && (fraction != 0 || mantissa == whole) && first != '+') {
      return {}; // it is already
    }
    const std::size_t pooled = pool_.size();
    if (first == '-') {
      RELOCO_RETURN_IF_ERROR(pool_.try_push_back('-'));
    }
    if (whole == 0) {
      RELOCO_RETURN_IF_ERROR(pool_.try_push_back('0'));
    }
    for (std::size_t i = sign + zeros; i < t.size; ++i) {
      if (fraction != 0 || i != sign + whole || mantissa == whole) {
        const char c = view(t)[i];
        RELOCO_RETURN_IF_ERROR(pool_.try_push_back(c));
      }
    }
    n.text = in_pool(pooled);
    return {};
  }

  slot slot_{};
  std::size_t line_{0}; ///< Where the line begins.
  bool fresh_{true};    ///< There was no token yet in this line.
  bool open_{false};    ///< Whether anything is open, by indentation.
  bool in_brackets_{false};
  bool versioned_{false};
  std::size_t before_{0}; ///< The line of the anchor or tag before.
  std::uint32_t innermost_{0};
  vector<anchor> anchors_;
};

} // namespace detail

RELOCO_API result<yaml_document> yaml_document::parse(string_view text, allocator_ref alloc,
                                                      text_location &where) noexcept {
  yaml_document doc(text, alloc);
  std::size_t end = 0;
  {
    detail::yaml_parser parser(doc, alloc);
    const auto ok = parser.run();
    if (!ok) {
      where = parser.location();
      return reloco::unexpected(ok.error());
    }
    end = *ok;
  }
  doc.end_ = end;
  return doc;
}
