// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file wasm_check.hpp
 * @brief For `wasm.hpp`: looks at a whole module before any of it runs, and makes the tables for running it.
 *
 * The check is that of the specification (appendix, "Validation Algorithm"): a stack of the types that the values will
 * have, and one of the blocks that are open. WebAssembly says for a jump only how many blocks it leaves, and not where
 * the block ends, so the place, and what happens with the values, is noted for each jump, in the order of the code.
 * Whoever runs the code goes along that list with a second counter ("A fast in-place interpreter for WebAssembly", Ben
 * L. Titzer, 2022).
 *
 * In the words of the caller the tables grow from the front, and both stacks, as one, from the back. Nothing recurses.
 * Blocks can be as deep as there is room: a block knows the one around it and one further out, so that finding the one
 * that a jump leaves takes a number of steps like the logarithm of the depth (Eugene W. Myers, "An applicative
 * random-access stack", 1983). So all that a module can cost is a small number of steps for each of its bytes.
 */

#include "../array.hpp"
#include "../error.hpp"
#include "../int_ops.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../span.hpp"
#include "../string_view.hpp"
#include "wasm_code.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco::wasm {

/** @brief Why a module is refused, and the byte in it. */
struct problem {
  /** @brief `bad_message`: no such module can be. `unsupported_operation`: this one cannot run it. `no_space`: it needs
   * more words. */
  error code{error::bad_message};
  std::size_t at{0};
  string_view what{};
};

namespace detail {

enum class block_kind : std::uint8_t { function, block, loop, when, otherwise };

/** @brief A block that is open. */
struct block_frame {
  static constexpr std::size_t words = 4;
  std::uint32_t outer{0};   // where the one around it is
  std::uint32_t further{0}; // and one further out
  std::uint32_t pending{0}; // the last jump to its end, plus 1
  std::uint32_t depth{0};
  std::uint32_t pc{0};   // where a loop begins
  std::uint32_t side{0}; // and its jumps; or the jump of an `if` to its `else`
  std::uint32_t height{0};
  block_kind kind{block_kind::function};
  bool over{false}; // the rest up to its end is never run
  bool live{true};  // it is run at all
  signature types{};

  [[nodiscard]] type_list label() const noexcept {
    return kind == block_kind::loop ? types.parameters() : types.results();
  }
  [[nodiscard]] array<std::uint64_t, words> packed() const noexcept {
    return {{outer | std::uint64_t{further} << 32U, pending | std::uint64_t{depth} << 32U,
             pc | std::uint64_t{side} << 20U | std::uint64_t{height} << 40U |
                 std::uint64_t{static_cast<std::uint8_t>(kind)} << 54U | std::uint64_t{over ? 1U : 0U} << 57U |
                 std::uint64_t{live ? 1U : 0U} << 58U,
             types.packed()}};
  }
  [[nodiscard]] static block_frame from(span<const std::uint64_t> w) noexcept {
    return {field(w[0], 0, 32),      field(w[0], 32, 32),
            field(w[1], 0, 32),      field(w[1], 32, 32),
            field(w[2], 0, 20),      field(w[2], 20, 20),
            field(w[2], 40, 14),     static_cast<block_kind>(field(w[2], 54, 3)),
            field(w[2], 57, 1) != 0, field(w[2], 58, 1) != 0,
            signature::from(w[3])};
  }
};

/** @brief What a simple instruction takes and gives. */
struct simple_types {
  type in{type::i32};
  unsigned takes{0};
  type out{type::i32};
};
/** @brief For the instructions from 0x45 to 0xC4. */
[[nodiscard]] constexpr simple_types types_of(unsigned op) noexcept {
  constexpr type i32 = type::i32;
  constexpr type i64 = type::i64;
  constexpr type f32 = type::f32;
  constexpr type f64 = type::f64;
  if (op <= 0x66) { // comparisons
    const bool zero = op == 0x45 || op == 0x50;
    const type in = op < 0x50 ? i32 : op < 0x5B ? i64 : op < 0x61 ? f32 : f64;
    return {in, zero ? 1U : 2U, i32};
  }
  if (op <= 0x8A) {
    const type t = op < 0x79 ? i32 : i64;
    const bool one = op < 0x6A || (op >= 0x79 && op < 0x7C);
    return {t, one ? 1U : 2U, t};
  }
  if (op <= 0xA6) {
    const type t = op < 0x99 ? f32 : f64;
    const unsigned which = op - (op < 0x99 ? 0x8BU : 0x99U);
    return {t, which < 7 ? 1U : 2U, t};
  }
  constexpr array<simple_types, 30> conversions{{
      {i64, 1, i32}, {f32, 1, i32}, {f32, 1, i32}, {f64, 1, i32}, {f64, 1, i32}, {i32, 1, i64},
      {i32, 1, i64}, {f32, 1, i64}, {f32, 1, i64}, {f64, 1, i64}, {f64, 1, i64}, {i32, 1, f32},
      {i32, 1, f32}, {i64, 1, f32}, {i64, 1, f32}, {f64, 1, f32}, {i32, 1, f64}, {i32, 1, f64},
      {i64, 1, f64}, {i64, 1, f64}, {f32, 1, f64}, {f32, 1, i32}, {f64, 1, i64}, {i32, 1, f32},
      {i64, 1, f64}, {i32, 1, i32}, {i32, 1, i32}, {i64, 1, i64}, {i64, 1, i64}, {i64, 1, i64},
  }};
  return conversions[op - 0xA7U];
}
/** @brief Loads (0x28 to 0x35) and stores (to 0x3E): the type, and the logarithm of the number of bytes. */
struct access_types {
  type value;
  std::uint8_t size;
};
[[nodiscard]] constexpr access_types access_of(unsigned op) noexcept {
  constexpr type i32 = type::i32;
  constexpr type i64 = type::i64;
  constexpr array<access_types, 23> all{
      {{i32, 2},       {i64, 3},       {type::f32, 2}, {type::f64, 3}, {i32, 0}, {i32, 0}, {i32, 1}, {i32, 1},
       {i64, 0},       {i64, 0},       {i64, 1},       {i64, 1},       {i64, 2}, {i64, 2}, {i32, 2}, {i64, 3},
       {type::f32, 2}, {type::f64, 3}, {i32, 0},       {i32, 1},       {i64, 0}, {i64, 1}, {i64, 2}}};
  return all[op - 0x28U];
}

/** @brief Nobody looks at what the checker finds on its way. */
struct no_look {
  static constexpr bool looks = false;
};

/** @brief Looks at one module. All functions give false after they have noted what is wrong. */
class RELOCO_POINTER checker {
public:
  checker(span<const std::byte> code RELOCO_LIFETIMEBOUND, span<std::uint64_t> words RELOCO_LIFETIMEBOUND) noexcept
      : code_(code), words_(words), r_(code.first(std::min<std::size_t>(code.size(), 0xFFFFFFFFU)), 0),
        low_(std::min<std::size_t>(words.size(), 0xFFFFFFFFU)) {}

  [[nodiscard]] bool run() noexcept {
    no_look nobody;
    return run(nobody);
  }
  /** @brief The same, and `look.look(*this)` is asked before each instruction if it goes on. */
  template <typename Look> [[nodiscard]] bool run(Look &look) noexcept {
    return survey() && types() && imports() && functions() && tables() && memory() && globals() && exports() &&
           start() && elements() && bodies(look) && data();
  }

  // ---- For whoever looks
  // ---------------------------------------------------------------------------------------------

  /** @brief The place in the module of the next instruction, and its function. */
  [[nodiscard]] std::uint32_t place() const noexcept { return r_.at(); }
  [[nodiscard]] std::uint32_t function() const noexcept { return index_; }
  /** @brief The next jump, as a word of the module. */
  [[nodiscard]] std::size_t next_jump() const noexcept { return top_; }
  /** @brief The type of the local @p i, which is there: that of the first group that ends after it. */
  [[nodiscard]] type local_type(std::uint32_t i) const noexcept {
    std::uint32_t from = 0;
    std::uint32_t end = groups_;
    while (end - from > 1U) {
      const std::uint32_t middle = from + (end - from) / 2U;
      if (field(words_[local_top_ - middle], 0, 32) > i) {
        end = middle;
      } else {
        from = middle;
      }
    }
    return static_cast<type>(field(words_[local_top_ - 1U - from], 32, 8));
  }
  [[nodiscard]] type type_of(const type_list &all, std::uint32_t i) const noexcept { return type_at(code_, all, i); }
  /** @brief Whether the instruction before this place is ever run, and can have called the function @p i. */
  [[nodiscard]] bool has_called(std::uint32_t i) const noexcept {
    return is_run() && called_at_ == r_.at() && i < out_.functions.count &&
           (called_by_type_ ? same_types(code_, called_type_, signature_of(i)) : called_ == i);
  }
  /** @brief Calls @p f(type) for the values that there are here, from the last one on, while it returns true; whether
   * it always did. False, too, if nothing ever gets here. */
  template <typename F> [[nodiscard]] bool each_value(F f) const noexcept {
    if (!is_run()) {
      // But a jump out of the function goes to its last instruction.
      const type_list all = whole_.results();
      bool goes_on = r_.left() == 1;
      for (std::uint32_t i = all.count; goes_on && i != 0; --i) {
        goes_on = f(type_at(code_, all, i - 1U));
      }
      return goes_on;
    }
    std::size_t at = low_;
    std::uint32_t left = height_;
    block_frame b = block_;
    for (bool saved = false;; saved = true) {
      for (; left != b.height; --left, ++at) {
        if (!f(static_cast<type>(words_[at]))) {
          return false;
        }
      }
      if (b.depth == 0) {
        return true;
      }
      // Blocks without values of their own begin at the same height, and are left out, many at once.
      const bool skips = saved && frame_at(b.further).height == left;
      const std::uint32_t to = skips ? b.further : b.outer;
      b = frame_at(to);
      at = std::size_t{to} + block_frame::words;
    }
  }
  [[nodiscard]] const layout &found() const noexcept RELOCO_LIFETIMEBOUND { return out_; }
  [[nodiscard]] const problem &why() const noexcept RELOCO_LIFETIMEBOUND { return why_; }

private:
  enum section : unsigned {
    custom,
    type_section,
    import_section,
    function_section,
    table_section,
    memory_section,
    global_section,
    export_section,
    start_section,
    element_section,
    code_section,
    data_section,
    count_section
  };
  struct bounds {
    std::uint32_t at{0};
    std::uint32_t end{0};
    bool there{false};
  };
  struct import_entry {
    extern_kind kind{extern_kind::function};
    std::uint32_t type{0};
    global_entry global{};
    table_entry table{};
    memory_entry memory{};
  };

  bool fail(string_view what RELOCO_LIFETIME_CAPTURE_BY_THIS, error code = error::bad_message) noexcept {
    if (why_.what.empty()) {
      why_ = {code, r_.at(), what};
    }
    return false;
  }
  bool no_room() noexcept { return fail("it needs more words", error::no_space); }
  bool unsupported(string_view what RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    return fail(what, error::unsupported_operation);
  }
  /** @brief Whether all numbers so far were good. */
  bool good() noexcept { return !r_.bad() || fail("a number is not one, or the end comes too early"); }

  // ---- The sections
  // --------------------------------------------------------------------------------------------------

  /** @brief A place in the words, of which fewer than 2^32 are used. */
  [[nodiscard]] static std::uint32_t narrow(std::size_t at) noexcept { return static_cast<std::uint32_t>(at); }
  /** @brief How many jumps the function has until now. */
  [[nodiscard]] std::uint32_t jumps() const noexcept { return narrow(top_ - side_); }

  /** @brief A name, which has to be UTF-8. */
  bool name() noexcept {
    const std::uint32_t size = r_.u32();
    const auto bytes = r_.bytes(size);
    return good() && (as_text(bytes).is_valid_utf8() || fail("a name is not UTF-8"));
  }
  [[nodiscard]] static string_view as_text(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept {
    return string_view::from_bytes(bytes);
  }
  /** @brief Goes to a section, and reads how many things there are. */
  [[nodiscard]] std::uint32_t enter(section s) noexcept {
    const bounds &b = sections_[s];
    r_.within(b.at, b.end);
    return b.there ? r_.u32() : 0;
  }
  bool done(section s) noexcept {
    return good() && (!sections_[s].there || r_.at() == sections_[s].end || fail("a section has another size"));
  }
  /** @brief Takes @p count things of @p each words from the front; none if there is no room, which `why_` notes. */
  [[nodiscard]] part take(std::uint32_t count, std::uint64_t each) noexcept {
    const std::uint64_t need = saturating_product(std::uint64_t{count}, each);
    if (need > low_ - top_) {
      (void)no_room();
      return {};
    }
    const part p{top_, count};
    top_ += static_cast<std::size_t>(need);
    return p;
  }

  /** @brief Finds the sections, counts what is in them, and takes the words for it. */
  bool survey() noexcept {
    if (code_.size() > 0xFFFFFFFEU) {
      return unsupported("it is too long");
    }
    if (r_.fixed(4) != 0x6D736100U || r_.bad()) {
      return fail("it is not WebAssembly");
    }
    if (r_.fixed(4) != 1 || r_.bad()) {
      return unsupported("another version of WebAssembly");
    }
    constexpr array<std::uint8_t, 13> order{{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 10}};
    unsigned last = 0;
    const auto whole = static_cast<std::uint32_t>(code_.size());
    for (r_.within(8, whole); r_.left() != 0;) {
      const unsigned id = r_.byte();
      const std::uint32_t size = r_.u32();
      if (!good()) {
        return false;
      }
      if (size > r_.left()) {
        return fail("the end comes too early");
      }
      const std::uint32_t at = r_.at();
      if (id == custom) {
        r_.within(at, at + size);
        if (!name()) {
          return false;
        }
      } else if (id > count_section) {
        return fail("no such section");
      } else if (order[id] <= last) {
        return fail("the sections are not in order");
      } else {
        last = order[id];
        sections_[id] = {at, at + size, true};
      }
      r_.within(at + size, whole);
    }
    array<std::uint32_t, 13> counts{};
    for (const section s : {type_section, function_section, table_section, global_section, export_section,
                            element_section, code_section, data_section}) {
      counts[s] = enter(s);
      if (!good()) {
        return false;
      }
      if (counts[s] > r_.left()) {
        return fail("there cannot be so many");
      }
    }
    out_.imports.count = enter(import_section);
    out_.imports.first = r_.at();
    array<std::uint32_t, 4> imported{};
    for (std::uint32_t i = 0; i < out_.imports.count; ++i) {
      import_entry e;
      if (!import(e)) {
        return false;
      }
      ++imported[static_cast<std::uint8_t>(e.kind)];
    }
    if (!done(import_section)) {
      return false;
    }
    if (counts[type_section] > most_types) {
      return unsupported("so many types");
    }
    if (counts[function_section] != counts[code_section]) {
      return fail("functions and their code are not the same number");
    }
    const std::uint64_t all = std::uint64_t{imported[1]} + counts[table_section];
    if (all > most_tables) {
      return unsupported("so many tables");
    }
    out_.imported_functions = imported[0];
    out_.imported_globals = imported[3];
    // No sum is too large: each thing has at least one byte of a module of less than 4 GiB.
    out_.types = take(counts[type_section], 1);
    out_.functions = take(imported[0] + counts[function_section], function_entry::words);
    out_.globals = take(imported[3] + counts[global_section], 1);
    out_.tables = take(static_cast<std::uint32_t>(all), table_entry::words);
    out_.elements = take(counts[element_section], segment_entry::words);
    out_.data = take(counts[data_section], segment_entry::words);
    out_.exports = take(counts[export_section], 1);
    declared_ = take(out_.functions.count / 64U + 1U, 1);
    std::fill_n(words_.subspan(declared_.first).begin(), declared_.count, std::uint64_t{0});
    return why_.what.empty();
  }

  bool value_type(type &out) noexcept {
    const std::uint8_t b = r_.byte();
    out = static_cast<type>(b);
    return good() && (is_type(b) || (b == 0x7B ? unsupported("vectors (SIMD)") : fail("no such type")));
  }
  bool reference_type(type &out) noexcept {
    return value_type(out) && (is_reference(out) || fail("this must be a reference"));
  }
  /** @brief How many types follow. */
  bool row_size(std::uint32_t &n) noexcept {
    n = r_.u32();
    return good() && (n <= most_values || unsupported("so many parameters or results"));
  }
  bool row(std::uint32_t n) noexcept {
    for (std::uint32_t k = 0; k < n; ++k) {
      if (type t{}; !value_type(t)) {
        return false;
      }
    }
    return true;
  }
  bool types() noexcept {
    const std::uint32_t count = enter(type_section);
    for (std::uint32_t i = 0; i < count; ++i) {
      if (r_.byte() != 0x60) {
        return good() && fail("no such kind of type");
      }
      signature s;
      if (!row_size(s.takes)) {
        return false;
      }
      s.at = r_.at();
      if (!row(s.takes)) {
        return false;
      }
      const std::uint32_t before = r_.at();
      if (!row_size(s.gives)) {
        return false;
      }
      s.gap = r_.at() - before;
      if (!row(s.gives)) {
        return false;
      }
      words_[out_.types.first + i] = s.packed();
    }
    return done(type_section);
  }

  /** @brief How many there are at least and at most. For a memory the size of pages can follow. */
  bool limits(memory_entry &m, bool is_memory) noexcept {
    const std::uint8_t flags = r_.byte();
    if (!good()) {
      return false;
    }
    const unsigned known = is_memory ? 9U : 1U;
    if ((flags & ~known) != 0) {
      return flags < 0x20U ? unsupported("shared memory, or addresses of 64 bits") : fail("no such limits");
    }
    const bool limited = (flags & 1U) != 0;
    m.least = r_.u32();
    m.most = limited ? r_.u32() : is_memory ? most_pages : 0xFFFFFFFFU;
    if (!good()) {
      return false;
    }
    if ((flags & 8U) != 0) {
      m.shift = r_.u32();
      if (!good()) {
        return false;
      }
      if (m.shift != 0 && m.shift != 16) {
        return fail("no such size of pages");
      }
      m.most = m.shift == 0 && !limited ? 0xFFFFFFFFU : m.most;
    }
    if (is_memory && m.shift == 16U && (m.least > most_pages || m.most > most_pages)) {
      return fail("more memory than 4 GiB");
    }
    return m.least <= m.most || fail("the least is more than the most");
  }
  bool table_type(table_entry &t) noexcept {
    memory_entry m;
    if (!reference_type(t.kind) || !limits(m, false)) {
      return false;
    }
    t.least = m.least;
    t.most = m.most;
    return true;
  }
  bool memory_type(memory_entry &m) noexcept { return limits(m, true); }
  bool global_type(global_entry &g) noexcept {
    if (!value_type(g.kind)) {
      return false;
    }
    const std::uint8_t b = r_.byte();
    g.changes = b == 1;
    return good() && (b <= 1 || fail("it changes or not"));
  }
  /** @brief One thing that the host gives. */
  bool import(import_entry &e) noexcept {
    if (!name() || !name()) {
      return false;
    }
    const std::uint8_t kind = r_.byte();
    if (!good()) {
      return false;
    }
    if (kind > 3) {
      return fail("no such kind of import");
    }
    e.kind = static_cast<extern_kind>(kind);
    switch (e.kind) {
    case extern_kind::function:
      e.type = r_.u32();
      return good();
    case extern_kind::table:
      return table_type(e.table);
    case extern_kind::memory:
      return memory_type(e.memory);
    default:
      return global_type(e.global);
    }
  }
  bool one_memory(const memory_entry &m) noexcept {
    if (out_.memory) {
      return unsupported("more than one memory");
    }
    out_.memory = m;
    return true;
  }
  void note_table(const table_entry &t) noexcept {
    const std::size_t at = out_.tables.first + table_entry::words * tables_++;
    words_[at] = t.first();
    words_[at + 1U] = t.second();
  }
  void note_function(std::uint32_t i, const function_entry &f) noexcept {
    const std::size_t at = out_.functions.first + function_entry::words * i;
    words_[at] = f.first();
    words_[at + 1U] = f.second();
  }
  bool function_type(std::uint32_t t) noexcept {
    return good() && (t < out_.types.count || fail("no such type of functions"));
  }
  bool imports() noexcept {
    (void)enter(import_section);
    for (std::uint32_t i = 0; i < out_.imports.count; ++i) {
      import_entry e;
      if (!import(e)) {
        return false;
      }
      if (e.kind == extern_kind::function) {
        if (!function_type(e.type)) {
          return false;
        }
        function_entry f;
        f.type = e.type;
        note_function(functions_, f);
        ++functions_;
      } else if (e.kind == extern_kind::table) {
        note_table(e.table);
      } else if (e.kind == extern_kind::global) {
        words_[out_.globals.first + globals_++] = e.global.packed();
      } else if (!one_memory(e.memory)) {
        return false;
      }
    }
    return true;
  }
  bool functions() noexcept {
    const std::uint32_t count = enter(function_section);
    for (std::uint32_t i = 0; i < count; ++i) {
      function_entry f;
      f.type = r_.u32();
      if (!function_type(f.type)) {
        return false;
      }
      note_function(out_.imported_functions + i, f);
    }
    return done(function_section);
  }
  bool tables() noexcept {
    const std::uint32_t count = enter(table_section);
    for (std::uint32_t i = 0; i < count; ++i) {
      table_entry t;
      if (!table_type(t)) {
        return false;
      }
      note_table(t);
    }
    return done(table_section);
  }
  bool memory() noexcept {
    const std::uint32_t count = enter(memory_section);
    for (std::uint32_t i = 0; i < count; ++i) {
      memory_entry m;
      if (!memory_type(m) || !one_memory(m)) {
        return false;
      }
    }
    return done(memory_section);
  }
  bool globals() noexcept {
    const std::uint32_t count = enter(global_section);
    for (std::uint32_t i = 0; i < count; ++i) {
      global_entry g;
      if (!global_type(g) || !constant(g.kind, g.at)) {
        return false;
      }
      words_[out_.globals.first + globals_++] = g.packed();
    }
    return done(global_section);
  }
  /** @brief A value that is known before anything runs: one instruction, and the end. */
  bool constant(type want, std::uint32_t &at) noexcept {
    at = r_.at();
    type is{};
    switch (r_.byte()) {
    case 0x41:
      (void)r_.s32();
      is = type::i32;
      break;
    case 0x42:
      (void)r_.s64();
      is = type::i64;
      break;
    case 0x43:
      r_.skip(4);
      is = type::f32;
      break;
    case 0x44:
      r_.skip(8);
      is = type::f64;
      break;
    case 0x23: {
      const std::uint32_t i = r_.u32();
      if (!good()) {
        return false;
      }
      if (i >= out_.imported_globals) {
        return fail("only values of the host are known here");
      }
      const auto g = global_entry::from(words_[out_.globals.first + i]);
      if (g.changes) {
        return fail("this value can change");
      }
      is = g.kind;
      break;
    }
    case 0xD0:
      if (!reference_type(is)) {
        return false;
      }
      break;
    case 0xD2:
      if (!declare_next()) {
        return false;
      }
      is = type::function;
      break;
    default:
      return good() && fail("this cannot be known before it runs");
    }
    if (!good()) {
      return false;
    }
    if (is != want) {
      return fail("a value of another type");
    }
    return (r_.byte() == 0x0B || fail("more than one value")) && good();
  }
  bool declare_next() noexcept {
    const std::uint32_t i = r_.u32();
    return declare(i);
  }
  /** @brief Notes that there can be references to a function. */
  bool declare(std::uint32_t i) noexcept {
    if (!good()) {
      return false;
    }
    if (i >= out_.functions.count) {
      return fail("no such function");
    }
    words_[declared_.first + i / 64U] |= std::uint64_t{1} << i % 64U;
    return true;
  }

  /** @brief The name of the export that begins at @p at. */
  [[nodiscard]] string_view export_name(std::uint64_t at) const noexcept {
    reader r(code_, static_cast<std::uint32_t>(at));
    const std::uint32_t size = r.u32();
    return as_text(code_.subspan(r.at(), size));
  }
  bool exports() noexcept {
    const std::uint32_t count = enter(export_section);
    const auto all = words_.subspan(out_.exports.first, count);
    for (std::uint32_t i = 0; i < count; ++i) {
      all[i] = r_.at();
      if (!name()) {
        return false;
      }
      const std::uint8_t kind = r_.byte();
      const std::uint32_t which = r_.u32();
      if (!good()) {
        return false;
      }
      const array<std::uint32_t, 4> counts{
          {out_.functions.count, out_.tables.count, out_.memory ? 1U : 0U, out_.globals.count}};
      if (kind > 3 || which >= counts[kind]) {
        return fail("it exports what is not there");
      }
      if (kind == 0 && !declare(which)) {
        return false;
      }
    }
    if (!done(export_section)) {
      return false;
    }
    // By name: that finds equal ones, and any one later, without looking at each pair.
    const auto before = [this](std::uint64_t a, std::uint64_t b) noexcept { return export_name(a) < export_name(b); };
    std::make_heap(all.begin(), all.end(), before);
    std::sort_heap(all.begin(), all.end(), before);
    for (std::uint32_t i = 1; i < count; ++i) {
      if (export_name(all[i - 1U]) == export_name(all[i])) {
        return fail("two exports have the same name");
      }
    }
    return true;
  }
  bool start() noexcept {
    if (!sections_[start_section].there) {
      return true;
    }
    const std::uint32_t i = enter(start_section);
    if (!good()) {
      return false;
    }
    if (i >= out_.functions.count) {
      return fail("no such function");
    }
    const signature s = signature_of(i);
    if (s.takes != 0 || s.gives != 0) {
      return fail("the first function takes or gives something");
    }
    out_.start = i;
    return done(start_section);
  }
  [[nodiscard]] signature type_number(std::uint32_t t) const noexcept {
    return signature::from(words_[out_.types.first + t]);
  }
  [[nodiscard]] signature signature_of(std::uint32_t function) const noexcept {
    const std::size_t at = out_.functions.first + function_entry::words * function;
    return type_number(function_entry::from(words_[at], words_[at + 1U]).type);
  }
  [[nodiscard]] table_entry table_number(std::uint32_t t) const noexcept {
    const std::size_t at = out_.tables.first + table_entry::words * t;
    return table_entry::from(words_[at], words_[at + 1U]);
  }
  void note_segment(part p, std::uint32_t i, const segment_entry &s) noexcept {
    const std::size_t at = p.first + segment_entry::words * i;
    words_[at] = s.first();
    words_[at + 1U] = s.second();
  }
  bool table_there(std::uint32_t t) noexcept { return good() && (t < out_.tables.count || fail("no such table")); }
  bool elements() noexcept {
    const std::uint32_t count = enter(element_section);
    for (std::uint32_t i = 0; i < count; ++i) {
      const std::uint32_t flags = r_.u32();
      if (!good()) {
        return false;
      }
      if (flags > 7) {
        return fail("no such kind of elements");
      }
      segment_entry s;
      s.expressions = (flags & 4U) != 0;
      s.mode = (flags & 1U) == 0   ? segment_mode::active
               : (flags & 2U) == 0 ? segment_mode::passive
                                   : segment_mode::declared;
      if (s.mode == segment_mode::active) {
        s.table = (flags & 2U) != 0 ? r_.u32() : 0;
        if (!table_there(s.table) || !constant(type::i32, s.offset)) {
          return false;
        }
      }
      if ((flags & 3U) != 0) {
        if (s.expressions) {
          if (!reference_type(s.kind)) {
            return false;
          }
        } else if (r_.byte() != 0) {
          return good() && fail("no such kind of elements");
        }
      }
      if (s.mode == segment_mode::active && table_number(s.table).kind != s.kind) {
        return fail("the table has other references");
      }
      s.count = r_.u32();
      s.at = r_.at();
      for (std::uint32_t k = 0; k < s.count; ++k) {
        std::uint32_t at = 0;
        if (s.expressions ? !constant(s.kind, at) : !declare_next()) {
          return false;
        }
      }
      if (!good()) {
        return false;
      }
      note_segment(out_.elements, i, s);
    }
    return done(element_section);
  }
  bool data() noexcept {
    const std::uint32_t count = enter(data_section);
    if (counted_ && *counted_ != count) {
      return fail("there is another number of data");
    }
    for (std::uint32_t i = 0; i < count; ++i) {
      const std::uint32_t flags = r_.u32();
      if (!good()) {
        return false;
      }
      if (flags > 2) {
        return fail("no such kind of data");
      }
      segment_entry s;
      s.mode = flags == 1 ? segment_mode::passive : segment_mode::active;
      if (s.mode == segment_mode::active) {
        const std::uint32_t which = flags == 2 ? r_.u32() : 0;
        if (!good()) {
          return false;
        }
        if (which != 0 || !out_.memory) {
          return fail("no such memory");
        }
        if (!constant(type::i32, s.offset)) {
          return false;
        }
      }
      s.count = r_.u32();
      s.at = r_.at();
      r_.skip(s.count);
      if (!good()) {
        return false;
      }
      note_segment(out_.data, i, s);
    }
    return done(data_section);
  }

  // ---- The code
  // ------------------------------------------------------------------------------------------------------

  template <typename Look> bool bodies(Look &look) noexcept {
    if (sections_[count_section].there) {
      counted_ = enter(count_section);
      if (!done(count_section)) {
        return false;
      }
    }
    const std::uint32_t count = enter(code_section);
    out_.jumps.first = top_;
    for (std::uint32_t i = 0; i < count; ++i) {
      const std::uint32_t size = r_.u32();
      if (!good()) {
        return false;
      }
      if (size > r_.left()) {
        return fail("the end comes too early");
      }
      if (size >= most_bytes) {
        return unsupported("so long a function");
      }
      const std::uint32_t at = r_.at();
      r_.within(at, at + size);
      if (!body(out_.imported_functions + i, look)) {
        return false;
      }
      r_.within(at + size, sections_[code_section].end);
    }
    out_.jumps.count = narrow(top_ - out_.jumps.first);
    out_.used = narrow(top_);
    return done(code_section);
  }
  template <typename Look> bool body(std::uint32_t index, Look &look) noexcept {
    index_ = index;
    called_at_ = 0;
    const std::size_t floor = low_;
    const std::size_t words_at = out_.functions.first + function_entry::words * index;
    function_entry f = function_entry::from(words_[words_at], words_[words_at + 1U]);
    const signature s = type_number(f.type);
    const std::uint32_t groups = r_.u32();
    if (!good()) {
      return false;
    }
    // The locals: where each group ends, and its type, the first at the highest place.
    local_top_ = low_;
    locals_ = 0;
    groups_ = 0;
    for (std::uint32_t i = 0; i < s.takes; ++i) {
      if (!add_locals(1, type_at(code_, s.parameters(), i))) {
        return false;
      }
    }
    for (std::uint32_t i = 0; i < groups; ++i) {
      const std::uint32_t n = r_.u32();
      type t{};
      if (!value_type(t) || !add_locals(n, t)) {
        return false;
      }
    }
    f.start = r_.at();
    f.side = narrow(top_ - out_.jumps.first);
    f.size = r_.left();
    f.locals = locals_;
    start_ = f.start;
    side_ = top_;
    height_ = 0;
    highest_ = 0;
    block_ = {};
    block_.types = s;
    whole_ = s;
    base_ = low_;
    inside_ = low_;
    open_ = true;
    while (open_) {
      if constexpr (Look::looks) {
        if (!look.look(*this)) {
          return fail("the state is not one of this module");
        }
      }
      if (!instruction()) {
        return false;
      }
    }
    if (r_.left() != 0) {
      return fail("something follows the end of a function");
    }
    f.height = highest_;
    low_ = floor;
    note_function(index, f);
    return true;
  }
  /** @brief Notes @p count more locals of one type: in one word, however many they are. */
  bool add_locals(std::uint32_t count, type t) noexcept {
    if (count > most_height - locals_) {
      return unsupported("so many locals");
    }
    locals_ += count;
    const bool same = groups_ != 0 && field(words_[low_], 32, 8) == static_cast<std::uint8_t>(t);
    if (count == 0) {
      return true;
    }
    if (!same) {
      if (low_ == top_) {
        return no_room();
      }
      --low_;
      ++groups_;
    }
    words_[low_] = locals_ | std::uint64_t{static_cast<std::uint8_t>(t)} << 32U;
    return true;
  }

  // The types of values. 0 is one that is not known, as nothing gets there.
  static constexpr type any_type = static_cast<type>(0);

  bool push(type t) noexcept {
    if (low_ == top_) {
      return no_room();
    }
    if (height_ == most_height) {
      return unsupported("so many values at once");
    }
    words_[--low_] = static_cast<std::uint8_t>(t);
    highest_ = std::max(highest_, ++height_);
    return true;
  }
  /** @brief Takes one value off, of any type, which it notes in @p t. */
  bool pop_any(type &t) noexcept {
    if (low_ == inside_) {
      t = any_type;
      return block_.over || fail("a value is missing");
    }
    t = static_cast<type>(words_[low_++]);
    --height_;
    return true;
  }
  bool pop(type want) noexcept {
    type t{};
    return pop_any(t) && (t == want || t == any_type || fail("a value of another type"));
  }
  bool pop(type_list all) noexcept {
    for (std::uint32_t i = all.count; i > 0; --i) {
      if (!pop(type_at(code_, all, i - 1U))) {
        return false;
      }
    }
    return true;
  }
  bool push(type_list all) noexcept {
    for (std::uint32_t i = 0; i < all.count; ++i) {
      if (!push(type_at(code_, all, i))) {
        return false;
      }
    }
    return true;
  }
  /** @brief Nothing that follows in this block is run. */
  bool end_here() noexcept {
    low_ = inside_;
    height_ = block_.height;
    block_.over = true;
    return true;
  }
  [[nodiscard]] bool is_run() const noexcept { return block_.live && !block_.over; }

  // Blocks.

  [[nodiscard]] block_frame frame_at(std::uint32_t at) const noexcept {
    return block_frame::from(words_.subspan(at, block_frame::words));
  }
  void save(const block_frame &f, std::uint32_t at) noexcept {
    const auto w = f.packed();
    words_.subspan(at, block_frame::words).copy_from(w);
  }
  bool enter_block(block_kind kind, const signature &types) noexcept {
    const bool live = is_run();
    const std::uint32_t pc = r_.at() - start_;
    const std::uint32_t side = jumps();
    if (!pop(types.parameters())) {
      return false;
    }
    if (low_ - top_ < block_frame::words) {
      return no_room();
    }
    low_ -= block_frame::words;
    block_.further = narrow(low_);
    if (block_.depth != 0) { // the further one is as far out as makes both halves of the way the same
      const block_frame outer = frame_at(block_.outer);
      const block_frame next = frame_at(outer.further);
      const bool even = outer.depth - next.depth == next.depth - frame_at(next.further).depth;
      block_.further = even ? next.further : block_.outer;
    }
    const block_frame outside = block_;
    save(outside, narrow(low_));
    block_frame inner;
    inner.outer = narrow(low_);
    inner.depth = block_.depth + 1U;
    inner.pc = pc;
    inner.side = side;
    inner.height = height_;
    inner.kind = kind;
    inner.live = live;
    inner.types = types;
    block_ = inner;
    inside_ = low_;
    return push(types.parameters());
  }
  /** @brief What a block takes and gives: nothing, one value, or as a type of functions. */
  bool block_types(signature &s) noexcept {
    const std::uint32_t at = r_.at();
    const std::int64_t t = r_.s33();
    if (!good()) {
      return false;
    }
    if (t >= 0) {
      if (t >= out_.types.count) {
        return fail("no such type of functions");
      }
      s = type_number(static_cast<std::uint32_t>(t));
      return true;
    }
    s.at = at;
    if (r_.at() != at + 1U) {
      return fail("no such type");
    }
    s.gives = t == -64 ? 0 : 1;
    return s.gives == 0 || is_type(static_cast<std::uint8_t>(t & 0x7F)) ||
           (t == -5 ? unsupported("vectors (SIMD)") : fail("no such type"));
  }
  /** @brief Notes a jump, whose target is known later. */
  bool add_jump(const jump_entry &j) noexcept {
    if (low_ == top_) {
      return no_room();
    }
    words_[top_++] = j.packed();
    return true;
  }
  /** @brief The jump to the block @p f: to the beginning of a loop, or to the end of another. */
  [[nodiscard]] static jump_entry jump_to(const block_frame &f) noexcept {
    jump_entry j;
    j.keep = f.label().count;
    j.height = f.height;
    const bool back = f.kind == block_kind::loop;
    j.pc = back ? f.pc : f.pending & (most_bytes - 1U);
    j.side = back ? f.side : f.pending >> 20U;
    return j;
  }
  /** @brief The last jump to the end of @p f, plus 1, after one more. */
  [[nodiscard]] std::uint32_t pending_after(const block_frame &f) const noexcept {
    return f.kind == block_kind::loop ? f.pending : jumps() + 1U;
  }
  /** @brief Notes a jump out of the block that is open, if it is ever run. */
  bool jump_here() noexcept {
    if (!is_run()) {
      return true;
    }
    const jump_entry j = jump_to(block_);
    block_.pending = pending_after(block_);
    return add_jump(j);
  }
  void set_target(std::uint32_t jump, std::uint32_t pc) noexcept {
    std::uint64_t &w = words_[side_ + jump];
    jump_entry j = jump_entry::from(w);
    j.pc = pc;
    j.side = jumps();
    w = j.packed();
  }
  /** @brief A jump out of @p depth blocks: gives their label, and notes it if it is ever run. */
  bool jump(std::uint32_t depth, type_list &label) noexcept {
    if (!good()) {
      return false;
    }
    if (depth > block_.depth) {
      return fail("a jump out of more blocks than there are");
    }
    if (depth == 0) {
      label = block_.label();
      return jump_here();
    }
    const std::uint32_t want = block_.depth - depth;
    std::uint32_t at = block_.outer;
    block_frame f = frame_at(at);
    while (f.depth != want) {
      const block_frame further = frame_at(f.further);
      at = further.depth >= want ? f.further : f.outer;
      f = frame_at(at);
    }
    label = f.label();
    if (is_run()) {
      const jump_entry j = jump_to(f);
      f.pending = pending_after(f);
      save(f, at);
      return add_jump(j);
    }
    return true;
  }
  bool jump_table() noexcept {
    const std::uint32_t count = r_.u32();
    if (!pop(type::i32) || !good()) {
      return false;
    }
    if (count >= r_.left()) {
      return fail("there cannot be so many");
    }
    optional<type_list> first;
    for (std::uint32_t i = 0; i <= count; ++i) {
      type_list label;
      const std::uint32_t depth = r_.u32();
      if (!jump(depth, label)) {
        return false;
      }
      if (first && first->count != label.count) {
        return fail("the jumps of a table take different values");
      }
      if (!first || first->at != label.at) {
        // All of them have to fit, and none takes the values away.
        const std::size_t low = low_;
        const std::uint32_t height = height_;
        if (!pop(label)) {
          return false;
        }
        low_ = low;
        height_ = height;
      }
      first = label;
    }
    return end_here();
  }
  bool otherwise() noexcept {
    if (block_.kind != block_kind::when) {
      return fail("an `else` without its `if`");
    }
    if (!pop(block_.types.results())) {
      return false;
    }
    if (low_ != inside_) {
      return fail("values are left over");
    }
    if (!jump_here()) {
      return false;
    }
    if (block_.live) {
      set_target(block_.side, r_.at() - start_);
    }
    block_.kind = block_kind::otherwise;
    block_.over = false;
    return push(block_.types.parameters());
  }
  bool end() noexcept {
    const signature types = block_.types;
    if (!pop(types.results())) {
      return false;
    }
    if (low_ != inside_) {
      return fail("values are left over");
    }
    const bool whole = block_.kind == block_kind::function;
    const std::uint32_t pc = r_.at() - start_ - (whole ? 1U : 0U); // the last one is run: it returns
    if (block_.kind == block_kind::when) {
      if (!same_types(code_, types.parameters(), types.results())) {
        return fail("an `if` that gives something has no `else`");
      }
      if (block_.live) {
        set_target(block_.side, pc);
      }
    }
    for (std::uint32_t next = block_.pending; next != 0;) {
      const std::uint32_t at = next - 1U;
      const jump_entry j = jump_entry::from(words_[side_ + at]);
      next = j.pc | j.side << 20U;
      set_target(at, pc);
    }
    if (whole) {
      open_ = false;
      return true;
    }
    low_ += block_frame::words;
    const std::uint32_t outer = block_.outer;
    block_ = frame_at(outer);
    inside_ = block_.depth == 0 ? base_ : block_.outer;
    return push(types.results());
  }
  // Instructions.

  bool local(type &t) noexcept {
    const std::uint32_t i = r_.u32();
    if (!good()) {
      return false;
    }
    if (i >= locals_) {
      return fail("no such local");
    }
    t = local_type(i);
    return true;
  }
  bool global(global_entry &g) noexcept {
    const std::uint32_t i = r_.u32();
    if (!good()) {
      return false;
    }
    if (i >= out_.globals.count) {
      return fail("no such global");
    }
    g = global_entry::from(words_[out_.globals.first + i]);
    return true;
  }
  bool table(table_entry &t) noexcept {
    const std::uint32_t i = r_.u32();
    if (!table_there(i)) {
      return false;
    }
    t = table_number(i);
    return true;
  }
  bool has_memory() noexcept { return good() && (out_.memory.has_value() || fail("there is no memory")); }
  /** @brief A byte that says which memory. */
  bool first_memory() noexcept { return (r_.byte() == 0 || fail("no such memory")) && has_memory(); }
  bool place(unsigned most) noexcept {
    const std::uint32_t align = r_.u32();
    (void)r_.u32();
    return has_memory() && (align <= most || fail("it is not aligned like that"));
  }
  bool takes_gives(type in, unsigned takes, type out) noexcept {
    for (unsigned i = 0; i < takes; ++i) {
      if (!pop(in)) {
        return false;
      }
    }
    return push(out);
  }
  bool call(const signature &s) noexcept { return pop(s.parameters()) && push(s.results()); }
  bool element_segment(segment_entry &s) noexcept {
    const std::uint32_t i = r_.u32();
    if (!good()) {
      return false;
    }
    if (i >= out_.elements.count) {
      return fail("no such elements");
    }
    const std::size_t at = out_.elements.first + segment_entry::words * i;
    s = segment_entry::from(words_[at], words_[at + 1U]);
    return true;
  }
  bool data_segment() noexcept {
    const std::uint32_t i = r_.u32();
    if (!good()) {
      return false;
    }
    if (!counted_) {
      return fail("the number of data is missing");
    }
    return i < *counted_ || fail("no such data");
  }

  bool instruction() noexcept {
    const unsigned op = r_.byte();
    if (!good()) {
      return false;
    }
    if (op >= 0x45 && op <= 0xC4) {
      const simple_types t = types_of(op);
      return takes_gives(t.in, t.takes, t.out);
    }
    if (op >= 0x28 && op <= 0x3E) {
      const access_types a = access_of(op);
      if (!place(a.size)) {
        return false;
      }
      return op < 0x36 ? takes_gives(type::i32, 1, a.value) : pop(a.value) && pop(type::i32);
    }
    return op < 0x20 ? control(op) : other(op);
  }
  bool control(unsigned op) noexcept {
    switch (op) {
    case 0x00:
      return end_here();
    case 0x01:
      return true;
    case 0x02:
    case 0x03:
    case 0x04: {
      signature s;
      if (!block_types(s)) {
        return false;
      }
      if (op != 0x04) {
        return enter_block(op == 0x02 ? block_kind::block : block_kind::loop, s);
      }
      if (!pop(type::i32)) {
        return false;
      }
      // Its jump to the `else` leaves the values where they are.
      const bool run = is_run();
      const std::uint32_t jump = jumps();
      if (!enter_block(block_kind::when, s)) {
        return false;
      }
      block_.side = jump;
      jump_entry j;
      j.keep = s.takes;
      j.height = block_.height;
      return !run || add_jump(j);
    }
    case 0x05:
      return otherwise();
    case 0x0B:
      return end();
    case 0x0C: {
      type_list label;
      const std::uint32_t depth = r_.u32();
      return jump(depth, label) && pop(label) && end_here();
    }
    case 0x0D: {
      type_list label;
      const std::uint32_t depth = r_.u32();
      return pop(type::i32) && jump(depth, label) && pop(label) && push(label);
    }
    case 0x0E:
      return jump_table();
    case 0x0F:
      return pop(whole_.results()) && end_here();
    case 0x10: {
      const std::uint32_t i = r_.u32();
      if (!good()) {
        return false;
      }
      called_at_ = r_.at();
      called_ = i;
      called_by_type_ = false;
      return i < out_.functions.count ? call(signature_of(i)) : fail("no such function");
    }
    case 0x11: {
      const std::uint32_t t = r_.u32();
      table_entry from;
      if (!function_type(t) || !table(from)) {
        return false;
      }
      if (from.kind != type::function) {
        return fail("there are no functions in this table");
      }
      called_at_ = r_.at();
      const signature s = type_number(t);
      called_type_ = s;
      called_by_type_ = true;
      return pop(type::i32) && call(s);
    }
    case 0x1A: {
      type t{};
      return pop_any(t);
    }
    case 0x1B: {
      type a{};
      type b{};
      if (!pop(type::i32) || !pop_any(a) || !pop_any(b)) {
        return false;
      }
      if (is_reference(a) || is_reference(b)) {
        return fail("it has to say the type of references");
      }
      if (a != b && a != any_type && b != any_type) {
        return fail("values of two types");
      }
      return push(a == any_type ? b : a);
    }
    case 0x1C: {
      type t{};
      if (r_.u32() != 1) {
        return good() && fail("one value is selected");
      }
      return value_type(t) && pop(type::i32) && pop(t) && pop(t) && push(t);
    }
    case 0x12:
    case 0x13:
      return unsupported("calls that never come back");
    case 0x06:
    case 0x07:
    case 0x08:
    case 0x09:
    case 0x0A:
    case 0x18:
    case 0x19:
    case 0x1F:
      return unsupported("exceptions");
    default:
      return fail("no such instruction");
    }
  }
  bool other(unsigned op) noexcept {
    type t{};
    global_entry g;
    table_entry from;
    switch (op) {
    case 0x20:
      return local(t) && push(t);
    case 0x21:
      return local(t) && pop(t);
    case 0x22:
      return local(t) && pop(t) && push(t);
    case 0x23:
      return global(g) && push(g.kind);
    case 0x24:
      return global(g) && (g.changes || fail("this value never changes")) && pop(g.kind);
    case 0x25:
      return table(from) && pop(type::i32) && push(from.kind);
    case 0x26:
      return table(from) && pop(from.kind) && pop(type::i32);
    case 0x3F:
      return first_memory() && push(type::i32);
    case 0x40:
      return first_memory() && pop(type::i32) && push(type::i32);
    case 0x41:
      (void)r_.s32();
      return good() && push(type::i32);
    case 0x42:
      (void)r_.s64();
      return good() && push(type::i64);
    case 0x43:
      r_.skip(4);
      return good() && push(type::f32);
    case 0x44:
      r_.skip(8);
      return good() && push(type::f64);
    case 0xD0:
      return reference_type(t) && push(t);
    case 0xD1:
      return pop_any(t) && (t == any_type || is_reference(t) || fail("this is no reference")) && push(type::i32);
    case 0xD2: {
      const std::uint32_t i = r_.u32();
      if (!good()) {
        return false;
      }
      if (i >= out_.functions.count) {
        return fail("no such function");
      }
      const bool known = (words_[declared_.first + i / 64U] >> i % 64U & 1U) != 0;
      return known ? push(type::function) : fail("nothing says that there are references to this function");
    }
    case 0xFC:
      return longer();
    case 0xFD:
      return unsupported("vectors (SIMD)");
    case 0xFE:
      return unsupported("threads");
    default:
      return fail("no such instruction");
    }
  }
  /** @brief Takes three values that are places or numbers of bytes. */
  bool three() noexcept { return pop(type::i32) && pop(type::i32) && pop(type::i32); }
  bool longer() noexcept {
    const std::uint32_t op = r_.u32();
    if (!good()) {
      return false;
    }
    table_entry a;
    table_entry b;
    segment_entry s;
    switch (op) {
    case 0:
    case 1:
    case 2:
    case 3:
    case 4:
    case 5:
    case 6:
    case 7:
      return takes_gives((op & 2U) == 0 ? type::f32 : type::f64, 1, op < 4 ? type::i32 : type::i64);
    case 8:
      return data_segment() && first_memory() && three();
    case 9:
      return data_segment();
    case 10:
      return first_memory() && first_memory() && three();
    case 11:
      return first_memory() && three();
    case 12:
      return element_segment(s) && table(a) && (a.kind == s.kind || fail("the table has other references")) && three();
    case 13:
      return element_segment(s);
    case 14:
      return table(a) && table(b) && (a.kind == b.kind || fail("the tables have different references")) && three();
    case 15:
      out_.grows_tables = true;
      return table(a) && pop(type::i32) && pop(a.kind) && push(type::i32);
    case 16:
      return table(a) && push(type::i32);
    case 17:
      return table(a) && pop(type::i32) && pop(a.kind) && pop(type::i32);
    default:
      return fail("no such instruction");
    }
  }

  span<const std::byte> code_;
  span<std::uint64_t> words_;
  reader r_;
  layout out_{};
  problem why_{};
  array<bounds, 13> sections_{};
  part declared_{};
  optional<std::uint32_t> counted_{}; // data, as the code may use them
  std::size_t top_{0};                // the first word that is free
  std::size_t low_;                   // and the end of those
  std::uint32_t functions_{0};
  std::uint32_t tables_{0};
  std::uint32_t globals_{0};
  // Of the function that is looked at.
  signature whole_{};
  block_frame block_{};
  std::size_t base_{0};   // where its values begin
  std::size_t inside_{0}; // where the values of the block begin
  std::uint32_t start_{0};
  std::size_t side_{0}; // its first jump
  std::size_t local_top_{0};
  std::uint32_t locals_{0};
  std::uint32_t groups_{0}; // of locals of one type
  std::uint32_t height_{0};
  std::uint32_t highest_{0};
  bool open_{false};
  std::uint32_t index_{0};     // its number
  std::uint32_t called_at_{0}; // the place after the last call
  std::uint32_t called_{0};    // what that calls
  bool called_by_type_{false}; // or any function of this type
  signature called_type_{};
};

} // namespace detail
} // namespace reloco::wasm
