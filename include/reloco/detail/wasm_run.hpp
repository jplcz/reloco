// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file wasm_run.hpp
 * @brief For `wasm.hpp`: runs code that `wasm_check.hpp` has found good.
 *
 * The stack is words of the caller. A function has there its locals, of which the parameters are the first ones, so
 * that they stay where whoever calls it has put them; then two words about who called it; then its values. Its most
 * values are known, so one look when it is called is enough to know that there is room for all it does.
 *
 * All of its state is in `registers`, so that it can stop after any instruction and go on later. Each access to the
 * code, the stack and the memory is checked, even where the checker has shown that it is good.
 */

#include "../bit_ops.hpp"
#include "../endian.hpp"
#include "../int_ops.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../span.hpp"
#include "assert.hpp"
#include "compat.hpp"
#include "wasm_code.hpp"
#include "wasm_float.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

namespace reloco::wasm {

/** @brief Why `instance::run` came back. */
enum class stop : std::uint8_t {
  done,         ///< The function has returned.
  host_call,    ///< It calls a function of the host. Answer with `give` or `refuse`, and go on.
  out_of_steps, ///< It did as many steps as it was allowed to, and can go on.
  trap,         ///< It is over: see `instance::why`.
};

namespace detail {

/** @brief Moves things that can overlap. */
template <typename T>
inline void move_within(span<T> all, std::size_t to, std::size_t from, std::size_t count) noexcept {
  const auto target = all.subspan(to, count);
  const auto source = all.subspan(from, count);
  if (count != 0) {
    RELOCO_UNSAFE("both parts are there, and are numbers or bytes") {
      std::memmove(target.data(), source.data(), count * sizeof(T));
    }
  }
}

/** @brief An unsigned number of the code, which is known to be good. Most have one byte. */
RELOCO_ALWAYS_INLINE inline std::uint32_t read_u32(span<const std::byte> code, std::uint32_t &pc) noexcept {
  std::uint32_t b = std::to_integer<std::uint32_t>(code[pc++]);
  if (b < 0x80U) {
    return b;
  }
  std::uint32_t v = b & 0x7FU;
  for (unsigned shift = 7; (b & 0x80U) != 0 && shift < 32U; shift += 7) {
    b = std::to_integer<std::uint32_t>(code[pc++]);
    v |= (b & 0x7FU) << shift;
  }
  return v;
}
/** @brief A signed one. */
RELOCO_ALWAYS_INLINE inline std::uint64_t read_signed(span<const std::byte> code, std::uint32_t &pc) noexcept {
  std::uint64_t b = std::to_integer<std::uint64_t>(code[pc++]);
  std::uint64_t v = b & 0x7FU;
  unsigned shift = 7;
  for (; (b & 0x80U) != 0 && shift < 64U; shift += 7) {
    b = std::to_integer<std::uint64_t>(code[pc++]);
    v |= (b & 0x7FU) << shift;
  }
  return (b & 0x40U) != 0 && shift < 64U ? v | ~std::uint64_t{0} << shift : v;
}

struct registers {
  std::uint32_t pc{0};       // the next instruction
  std::size_t jump{0};       // the next jump, in the words of the module
  std::size_t top{0};        // the first free word of the stack
  std::size_t locals{0};     // where the locals of the function begin
  std::size_t values{0};     // and its values
  std::uint32_t start{0};    // of its code
  std::uint32_t last{0};     // its last instruction
  std::size_t jumps{0};      // its first jump
  std::uint32_t function{0}; // its number, plus 1; 0: none runs
};

/** @brief A table: its words, of which some are for growing. */
struct table_head {
  std::uint32_t size{0};
  std::uint32_t room{0};
  [[nodiscard]] constexpr std::uint64_t packed() const noexcept { return size | std::uint64_t{room} << 32U; }
  [[nodiscard]] static constexpr table_head from(std::uint64_t w) noexcept {
    return {field(w, 0, 32), field(w, 32, 32)};
  }
};

/** @brief A module with its values, and how far it is. */
class RELOCO_POINTER machine {
public:
  machine(span<const std::byte> code RELOCO_LIFETIMEBOUND, span<const std::uint64_t> tables RELOCO_LIFETIMEBOUND,
          const layout &where, span<std::uint64_t> words RELOCO_LIFETIMEBOUND,
          span<std::byte> memory RELOCO_LIFETIMEBOUND) noexcept
      : code_(code), known_(tables), where_(where), words_(words), memory_(memory) {}

  // ---- What the tables of the module say
  // -----------------------------------------------------------------------------

  [[nodiscard]] function_entry function(std::uint32_t i) const noexcept {
    const std::size_t at = where_.functions.first + function_entry::words * i;
    return function_entry::from(known_[at], known_[at + 1U]);
  }
  [[nodiscard]] signature type_number(std::uint32_t t) const noexcept {
    return signature::from(known_[where_.types.first + t]);
  }
  [[nodiscard]] global_entry global(std::uint32_t i) const noexcept {
    return global_entry::from(known_[where_.globals.first + i]);
  }
  [[nodiscard]] table_entry table(std::uint32_t i) const noexcept {
    const std::size_t at = where_.tables.first + table_entry::words * i;
    return table_entry::from(known_[at], known_[at + 1U]);
  }
  [[nodiscard]] segment_entry segment(const part &p, std::uint32_t i) const noexcept {
    const std::size_t at = p.first + segment_entry::words * i;
    return segment_entry::from(known_[at], known_[at + 1U]);
  }

  // ---- The words of the instance: functions of the host, globals, tables, segments that are gone, and the stack
  // ------

  [[nodiscard]] std::uint64_t &host_function(std::uint32_t i) const noexcept { return words_[i]; }
  [[nodiscard]] std::uint64_t &value_of_global(std::uint32_t i) const noexcept {
    return words_[std::size_t{where_.imported_functions} + i];
  }
  [[nodiscard]] std::uint64_t &table_word(std::uint32_t i) const noexcept {
    return words_[std::size_t{where_.imported_functions} + where_.globals.count + i];
  }
  /** @brief The references in the table @p i. */
  [[nodiscard]] span<std::uint64_t> references(std::uint32_t i, bool with_room = false) const noexcept {
    std::size_t at = first_table();
    for (std::uint32_t k = 0; k < i; ++k) {
      at += table_head::from(table_word(k)).room;
    }
    const table_head h = table_head::from(table_word(i));
    return words_.subspan(at, with_room ? h.room : h.size);
  }
  [[nodiscard]] std::size_t first_table() const noexcept {
    return std::size_t{where_.imported_functions} + where_.globals.count + where_.tables.count;
  }
  /** @brief How many words come before the stack, besides those of the tables. */
  [[nodiscard]] static std::uint64_t fixed_words(const layout &w) noexcept {
    return saturating_sum(std::uint64_t{w.imported_functions}, w.globals.count, w.tables.count, w.elements.count / 64U,
                          w.data.count / 64U, 2U);
  }
  void set_stack(std::size_t at) noexcept {
    gone_ = at - (where_.elements.count / 64U + where_.data.count / 64U + 2U);
    stack_ = words_.subspan(at, std::min<std::size_t>(words_.size() - at, 0xFFFFFFFFU));
  }
  [[nodiscard]] bool is_gone(bool element, std::uint32_t i) const noexcept {
    return (words_[gone_word(element, i)] >> i % 64U & 1U) != 0;
  }
  void set_gone(bool element, std::uint32_t i, bool gone = true) noexcept {
    std::uint64_t &w = words_[gone_word(element, i)];
    const std::uint64_t bit = std::uint64_t{1} << i % 64U;
    w = gone ? w | bit : w & ~bit;
  }

  [[nodiscard]] span<std::byte> memory() const noexcept { return memory_.first(bytes_); }
  void set_pages(std::uint32_t pages) noexcept {
    bytes_ = static_cast<std::size_t>(std::uint64_t{pages} << where_.memory.value_or(memory_entry{}).shift);
  }

  /** @brief A value that is known before anything runs. */
  [[nodiscard]] std::uint64_t constant(std::uint32_t at) const noexcept {
    std::uint32_t pc = at + 1U;
    switch (std::to_integer<unsigned>(code_[at])) {
    case 0x41:
      return static_cast<std::uint32_t>(read_signed(code_, pc));
    case 0x42:
      return read_signed(code_, pc);
    case 0x43:
      return load<std::uint32_t>(code_, pc);
    case 0x44:
      return load<std::uint64_t>(code_, pc);
    case 0x23:
      return value_of_global(read_u32(code_, pc));
    case 0xD2:
      return std::uint64_t{read_u32(code_, pc)} + 1U;
    default:
      return 0;
    }
  }
  /** @brief Writes @p count references of the elements @p s, from @p from, into @p out. They have to be there. */
  void copy_elements(const segment_entry &s, std::uint32_t from, span<std::uint64_t> out) const noexcept {
    std::uint32_t pc = s.at;
    for (std::uint32_t i = 0; i < from + out.size(); ++i) {
      std::uint64_t v = 0;
      if (s.expressions) {
        v = constant(pc);
        const unsigned op = std::to_integer<unsigned>(code_[pc++]);
        if (op == 0xD0) {
          ++pc;
        } else {
          (void)read_u32(code_, pc);
        }
        ++pc; // the end of it
      } else {
        v = std::uint64_t{read_u32(code_, pc)} + 1U;
      }
      if (i >= from) {
        out[i - from] = v;
      }
    }
  }

  // ---- Running
  // -------------------------------------------------------------------------------------------------------

  [[nodiscard]] span<std::uint64_t> stack() const noexcept { return stack_; }
  [[nodiscard]] registers &state() noexcept RELOCO_LIFETIMEBOUND { return now_; }
  [[nodiscard]] const registers &state() const noexcept RELOCO_LIFETIMEBOUND { return now_; }
  [[nodiscard]] std::uint32_t called() const noexcept { return called_; }
  [[nodiscard]] trap why() const noexcept { return why_; }

  /** @brief Goes into a function of the module, whose parameters are on the stack. False if there is no room. */
  [[nodiscard]] bool enter(registers &r, std::uint32_t i) const noexcept {
    const function_entry f = function(i);
    const std::uint32_t takes = type_number(f.type).takes;
    const std::size_t locals = r.top - takes;
    const std::size_t record = saturating_sum(locals, f.locals);
    if (saturating_sum(record, frame_words, f.height) > stack_.size()) {
      return false;
    }
    for (std::size_t k = r.top; k < record; ++k) {
      stack_[k] = 0;
    }
    stack_[record] = r.pc | static_cast<std::uint64_t>(r.jump) << 32U;
    stack_[record + 1U] = r.locals | std::uint64_t{r.function} << 32U;
    be_in(r, i, f);
    r.pc = r.start;
    r.jump = r.jumps;
    r.locals = locals;
    r.values = record + frame_words;
    r.top = r.values;
    return true;
  }
  /** @brief Is in the function that `state` has the number of, whose locals, place and next jump are right. */
  void be_back() noexcept {
    registers r = now_;
    const std::uint32_t i = r.function - 1U;
    const function_entry f = function(i);
    be_in(r, i, f);
    r.values = r.locals + f.locals + frame_words;
    now_ = r;
  }
  /** @brief How many pages the memory has. */
  [[nodiscard]] std::uint32_t pages() const noexcept {
    return static_cast<std::uint32_t>(std::uint64_t{bytes_} >> where_.memory.value_or(memory_entry{}).shift);
  }
  /** @brief A function of the host is called that no function of the module has asked for. */
  void call_host(std::uint32_t i) noexcept { called_ = i; }
  /** @brief Goes on for at most @p steps instructions, which it counts down. */
  [[nodiscard]] stop run(std::uint64_t &steps) noexcept {
    registers r = now_;
    const stop s = work(r, steps);
    now_ = r;
    return s;
  }

private:
  [[nodiscard]] std::size_t gone_word(bool element, std::uint32_t i) const noexcept {
    return gone_ + (element ? 0U : where_.elements.count / 64U + 1U) + i / 64U;
  }
  void be_in(registers &r, std::uint32_t i, const function_entry &f) const noexcept {
    r.function = i + 1U;
    r.start = f.start;
    r.last = f.start + f.size - 1U;
    r.jumps = where_.jumps.first + f.side;
  }
  /** @brief Gives the results to whoever called, and goes on there. */
  void leave(registers &r) const noexcept {
    const function_entry f = function(r.function - 1U);
    const std::uint32_t gives = type_number(f.type).gives;
    const std::uint64_t a = stack_[r.values - 2U];
    const std::uint64_t b = stack_[r.values - 1U];
    if (gives == 1) {
      stack_[r.locals] = stack_[r.top - 1U];
    } else {
      move_within(stack_, r.locals, r.top - gives, gives);
    }
    r.top = r.locals + gives;
    r.pc = field(a, 0, 32);
    r.jump = field(a, 32, 32);
    r.locals = field(b, 0, 32);
    r.function = field(b, 32, 32);
    if (r.function != 0) {
      const function_entry outer = function(r.function - 1U);
      be_in(r, r.function - 1U, outer);
      r.values = r.locals + outer.locals + frame_words;
    }
  }
  /** @brief Takes the jump @p at. */
  RELOCO_ALWAYS_INLINE void take(registers &r, std::uint32_t &pc, std::size_t &top, std::size_t at) const noexcept {
    const jump_entry j = jump_entry::from(known_[at]);
    const std::size_t to = r.values + j.height;
    if (to + j.keep != top) {
      if (j.keep == 1) {
        stack_[to] = stack_[top - 1U];
      } else if (j.keep != 0) {
        move_within(stack_, to, top - j.keep, j.keep);
      }
      top = to + j.keep;
    }
    pc = r.start + j.pc;
    r.jump = r.jumps + j.side;
  }

  // GCC stops putting small functions into one as large as `work` unless it is told to.
  template <typename T>
  [[nodiscard]] RELOCO_ALWAYS_INLINE static T load(span<const std::byte> bytes, std::size_t at) noexcept {
    RELOCO_ASSERT(at <= bytes.size() && bytes.size() - at >= sizeof(T), "wasm: a read beyond the end");
    RELOCO_UNSAFE("there are as many bytes from at on") {
      return unsafe_load<T, byte_order::little>(span<const std::byte>(bytes.data() + at, sizeof(T)));
    }
  }
  [[nodiscard]] RELOCO_ALWAYS_INLINE static std::uint32_t low(span<const std::uint64_t> stack,
                                                              std::size_t at) noexcept {
    return static_cast<std::uint32_t>(stack[at]);
  }
  // What `work` has in variables of its own goes to the others, and comes back. These get values and no lambda that
  // holds the variables, whose addresses would else be known outside of `work`.
  RELOCO_ALWAYS_INLINE static void keep(registers &r, std::uint64_t &kept_steps, std::uint32_t pc, std::size_t top,
                                        std::uint64_t steps) noexcept {
    r.pc = pc;
    r.top = top;
    kept_steps = steps;
  }
  RELOCO_ALWAYS_INLINE static void again(const registers &r, std::uint64_t kept_steps, std::uint32_t &pc,
                                         std::size_t &top, std::uint64_t &steps) noexcept {
    pc = r.pc;
    top = r.top;
    steps = kept_steps;
  }
  /**
   * @brief Whether the next instruction is @p next, and may be done at once, without going round the loop for it: that
   * costs more than most of them do. It is a step as any other. Which ones follow each other most was counted in Doom.
   */
  [[nodiscard]] RELOCO_ALWAYS_INLINE static bool follows(span<const std::byte> code, std::uint32_t &pc,
                                                         std::uint64_t &steps, unsigned next) noexcept {
    if (steps == 0 || code[pc] != static_cast<std::byte>(next)) {
      return false;
    }
    --steps;
    ++pc;
    return true;
  }
  /** @brief The place of @p size bytes at @p base and the offset in the code, if the memory has them. */
  RELOCO_ALWAYS_INLINE optional<std::size_t> place(std::uint32_t &pc, std::uint64_t base,
                                                   std::size_t size) const noexcept {
    (void)read_u32(code_, pc); // how it is aligned says nothing
    const std::uint64_t at = (base & 0xFFFFFFFFU) + read_u32(code_, pc);
    return at > bytes_ || bytes_ - static_cast<std::size_t>(at) < size
               ? nullopt
               : optional<std::size_t>(static_cast<std::size_t>(at));
  }
  /** @brief Reads a number, and makes it as wide as @p To says. */
  template <typename T, typename To> RELOCO_ALWAYS_INLINE bool read(std::uint32_t &pc, std::size_t top) const noexcept {
    std::uint64_t &v = stack_[top - 1U];
    const auto at = place(pc, v, sizeof(T));
    if (at) {
      const auto raw = load<std::make_unsigned_t<T>>(memory_, *at);
      v = extend<T, To>(raw);
    }
    return at.has_value();
  }
  template <typename T> RELOCO_ALWAYS_INLINE bool write(std::uint32_t &pc, std::size_t &top) const noexcept {
    const std::uint64_t v = stack_[--top];
    const std::uint64_t base = stack_[--top];
    const auto at = place(pc, base, sizeof(T));
    if (at) {
      RELOCO_ASSERT(*at <= memory_.size() && memory_.size() - *at >= sizeof(T), "wasm: a write beyond the end");
      RELOCO_UNSAFE("there are as many bytes from at on") {
        unsafe_store<byte_order::little>(span<std::byte>(memory_.data() + *at, sizeof(T)), static_cast<T>(v));
      }
    }
    return at.has_value();
  }

  [[nodiscard]] stop trapped(trap t) noexcept {
    why_ = t;
    return stop::trap;
  }

  /** @brief What does a lot at once counts as more steps: one for 64 bytes, or for 8 words. */
  static void pay(std::uint64_t &steps, std::uint64_t bytes) noexcept { steps -= std::min(steps, bytes / 64U); }
  /** @brief A call of the function @p i: nothing if it goes on at once. */
  RELOCO_ALWAYS_INLINE optional<stop> call(registers &r, std::uint32_t i, std::uint64_t &steps) noexcept {
    if (i < where_.imported_functions) {
      called_ = i;
      return stop::host_call;
    }
    if (!enter(r, i)) {
      return trapped(trap::stack_exhausted);
    }
    pay(steps, std::uint64_t{8} * (r.values - r.locals));
    return nullopt;
  }

  /** @brief The sign of a small number goes up to the size of @p To. */
  template <typename T, typename To> [[nodiscard]] static std::uint64_t extend(std::uint64_t v) noexcept {
    const auto wide = static_cast<std::make_unsigned_t<To>>(static_cast<To>(static_cast<T>(v)));
    return std::uint64_t{wide};
  }
  template <typename I> [[nodiscard]] static optional<trap> divide(unsigned which, std::uint64_t &a, I b) noexcept {
    using S = std::make_signed_t<I>;
    const I x = static_cast<I>(a);
    if (b == 0) {
      return trap::division_by_zero;
    }
    const bool minus = b == static_cast<I>(~I{0});
    switch (which) {
    case 0:
      if (minus && x == static_cast<I>(I{1} << (std::numeric_limits<I>::digits - 1))) {
        return trap::integer_overflow;
      }
      a = static_cast<I>(static_cast<S>(x) / static_cast<S>(b));
      break;
    case 1:
      a = static_cast<I>(x / b);
      break;
    case 2:
      a = minus ? I{0} : static_cast<I>(static_cast<S>(x) % static_cast<S>(b));
      break;
    default:
      a = static_cast<I>(x % b);
      break;
    }
    return nullopt;
  }
  /** @brief Comparisons: equal, not equal, and less, greater, less or equal, greater or equal, each signed and not. */
  template <typename I> [[nodiscard]] static bool compare(unsigned which, I a, I b) noexcept {
    using S = std::make_signed_t<I>;
    const S x = static_cast<S>(a);
    const S y = static_cast<S>(b);
    switch (which) {
    case 0:
      return a == b;
    case 1:
      return a != b;
    case 2:
      return x < y;
    case 3:
      return a < b;
    case 4:
      return x > y;
    case 5:
      return a > b;
    case 6:
      return x <= y;
    case 7:
      return a <= b;
    case 8:
      return x >= y;
    default:
      return a >= b;
    }
  }
  /** @brief From `clz` to `rotr`, but for divisions, as they follow each other for both sizes. */
  template <typename I> RELOCO_ALWAYS_INLINE static I calculate(unsigned which, I a, I b) noexcept {
    using S = std::make_signed_t<I>;
    const unsigned shift = static_cast<unsigned>(b) & (std::numeric_limits<I>::digits - 1U);
    switch (which) {
    case 0:
      return leading_zeros(a);
    case 1:
      return trailing_zeros(a);
    case 2:
      return count_ones(a);
    case 3:
      return a + b;
    case 4:
      return a - b;
    case 5:
      return a * b;
    case 10:
      return a & b;
    case 11:
      return a | b;
    case 12:
      return a ^ b;
    case 13:
      return a << shift;
    case 14:
      return static_cast<I>(static_cast<S>(a) >> shift);
    case 15:
      return a >> shift;
    case 16:
      return rotate_left(a, shift);
    default:
      return rotate_right(a, shift);
    }
  }

  // The instructions for many bytes or references at once: nothing if they went well.

  /** @brief The last value, as 32 bits. */
  [[nodiscard]] RELOCO_ALWAYS_INLINE std::uint32_t pop(registers &r) const noexcept {
    return static_cast<std::uint32_t>(stack_[--r.top]);
  }
  [[nodiscard]] static bool is_within(std::uint64_t at, std::uint64_t count, std::uint64_t size) noexcept {
    return at <= size && count <= size - at;
  }
  RELOCO_NOINLINE optional<trap> many(registers &r, std::uint32_t op, std::uint64_t &steps) noexcept {
    switch (op) {
    case 8: { // the memory, from data
      const std::uint32_t i = read_u32(code_, r.pc);
      ++r.pc;
      const std::uint32_t count = pop(r);
      const std::uint32_t from = pop(r);
      const std::uint32_t to = pop(r);
      const segment_entry s = segment(where_.data, i);
      if (!is_within(from, count, is_gone(false, i) ? 0 : s.count) || !is_within(to, count, bytes_)) {
        return trap::memory_bounds;
      }
      pay(steps, count);
      if (count != 0) {
        memory_.subspan(to, count).copy_from(code_.subspan(s.at, s.count).subspan(from, count));
      }
      return nullopt;
    }
    case 9:
      set_gone(false, read_u32(code_, r.pc));
      return nullopt;
    case 10: {
      r.pc += 2;
      const std::uint32_t count = pop(r);
      const std::uint32_t from = pop(r);
      const std::uint32_t to = pop(r);
      if (!is_within(from, count, bytes_) || !is_within(to, count, bytes_)) {
        return trap::memory_bounds;
      }
      pay(steps, count);
      move_within(memory_, to, from, count);
      return nullopt;
    }
    case 11: {
      ++r.pc;
      const std::uint32_t count = pop(r);
      const auto value = static_cast<std::byte>(pop(r));
      const std::uint32_t to = pop(r);
      if (!is_within(to, count, bytes_)) {
        return trap::memory_bounds;
      }
      pay(steps, count);
      std::fill_n(memory_.subspan(to).begin(), count, value);
      return nullopt;
    }
    case 12: { // a table, from elements
      const std::uint32_t i = read_u32(code_, r.pc);
      const auto all = references(read_u32(code_, r.pc));
      const std::uint32_t count = pop(r);
      const std::uint32_t from = pop(r);
      const std::uint32_t to = pop(r);
      const segment_entry s = segment(where_.elements, i);
      if (!is_within(from, count, is_gone(true, i) ? 0 : s.count) || !is_within(to, count, all.size())) {
        return trap::table_bounds;
      }
      pay(steps, std::uint64_t{8} * (std::uint64_t{from} + count)); // it has to read those before, too
      if (count != 0) {
        copy_elements(s, from, all.subspan(to, count));
      }
      return nullopt;
    }
    case 13:
      set_gone(true, read_u32(code_, r.pc));
      return nullopt;
    case 14: {
      const std::uint32_t target = read_u32(code_, r.pc);
      const std::uint32_t source = read_u32(code_, r.pc);
      const auto to_all = references(target);
      const auto from_all = references(source);
      const std::uint32_t count = pop(r);
      const std::uint32_t from = pop(r);
      const std::uint32_t to = pop(r);
      if (!is_within(from, count, from_all.size()) || !is_within(to, count, to_all.size())) {
        return trap::table_bounds;
      }
      pay(steps, std::uint64_t{8} * count);
      if (target == source) {
        move_within(to_all, to, from, count);
      } else if (count != 0) {
        to_all.subspan(to, count).copy_from(from_all.subspan(from, count));
      }
      return nullopt;
    }
    case 15: {
      const std::uint32_t i = read_u32(code_, r.pc);
      const std::uint32_t count = pop(r);
      const std::uint64_t value = stack_[--r.top];
      table_head h = table_head::from(table_word(i));
      const bool grows = count <= h.room - h.size;
      stack_[r.top++] = grows ? h.size : 0xFFFFFFFFU;
      if (grows) {
        pay(steps, std::uint64_t{8} * count);
        std::fill_n(references(i, true).subspan(h.size).begin(), count, value);
        h.size += count;
        table_word(i) = h.packed();
      }
      return nullopt;
    }
    case 16:
      stack_[r.top++] = table_head::from(table_word(read_u32(code_, r.pc))).size;
      return nullopt;
    default: { // 17
      const auto all = references(read_u32(code_, r.pc));
      const std::uint32_t count = pop(r);
      const std::uint64_t value = stack_[--r.top];
      const std::uint32_t to = pop(r);
      if (!is_within(to, count, all.size())) {
        return trap::table_bounds;
      }
      pay(steps, std::uint64_t{8} * count);
      std::fill_n(all.subspan(to).begin(), count, value);
      return nullopt;
    }
    }
  }
  /** @brief Makes the memory larger, and gives the pages that it had, or -1. */
  [[nodiscard]] RELOCO_NOINLINE std::uint32_t grow(std::uint32_t pages) noexcept {
    const memory_entry m = where_.memory.value_or(memory_entry{});
    const auto had = static_cast<std::uint32_t>(std::uint64_t{bytes_} >> m.shift);
    const std::uint64_t most = std::min<std::uint64_t>(m.most, std::uint64_t{memory_.size()} >> m.shift);
    if (had > most || pages > most - had) {
      return 0xFFFFFFFFU;
    }
    const std::size_t before = bytes_;
    set_pages(had + pages);
    memory_.subspan(before, bytes_ - before).fill(std::byte{0});
    return had;
  }

  /** @brief All of it: one instruction after the other. */
  [[nodiscard]] stop work(registers &r, std::uint64_t &steps) noexcept;

  span<const std::byte> code_;
  span<const std::uint64_t> known_;
  layout where_;
  span<std::uint64_t> words_;
  span<std::byte> memory_;
  span<std::uint64_t> stack_{};
  std::size_t bytes_{0}; // of the memory, that the module has now
  std::size_t gone_{0};
  std::uint32_t called_{0};
  trap why_{trap::unreachable};
  registers now_{};
};

inline stop machine::work(registers &r, std::uint64_t &kept_steps) noexcept {
  if (r.function == 0) { // a function of the host was called, and has answered
    return stop::done;
  }
  // What changes with each instruction has variables of its own, which the compiler can keep in registers of the
  // processor: from memory, each instruction would wait for the one before it. `r` has them while others need them.
  std::uint32_t pc = r.pc;
  std::size_t top = r.top;
  std::uint64_t steps = kept_steps;
  const span<const std::byte> code = code_;
  const span<std::uint64_t> stack = stack_;
  for (;;) {
    if (steps == 0) {
      keep(r, kept_steps, pc, top, steps);
      return stop::out_of_steps;
    }
    --steps;
    const unsigned op = std::to_integer<unsigned>(code[pc++]);
    switch (op) {
    case 0x00:
      keep(r, kept_steps, pc, top, steps);
      return trapped(trap::unreachable);
    case 0x01:
      break;
    case 0x02:
    case 0x03:
      (void)read_signed(code, pc);
      break;
    case 0x04:
      if (low(stack, --top) != 0) {
        (void)read_signed(code, pc);
        ++r.jump;
      } else {
        take(r, pc, top, std::size_t{r.jump});
      }
      break;
    case 0x05: // the end of what comes before it
    case 0x0C:
      take(r, pc, top, std::size_t{r.jump});
      break;
    case 0x0B:
      if (pc <= r.last) {
        break;
      }
      [[fallthrough]];
    case 0x0F:
      keep(r, kept_steps, pc, top, steps);
      leave(r);
      again(r, kept_steps, pc, top, steps);
      if (r.function == 0) {
        return stop::done;
      }
      break;
    case 0x0D:
      if (low(stack, --top) != 0) {
        take(r, pc, top, std::size_t{r.jump});
      } else {
        (void)read_u32(code, pc);
        ++r.jump;
      }
      break;
    case 0x0E: {
      const std::uint32_t count = read_u32(code, pc);
      const std::size_t at = r.jump + std::min(low(stack, --top), count);
      take(r, pc, top, at);
      break;
    }
    case 0x10: {
      const std::uint32_t f = read_u32(code, pc);
      keep(r, kept_steps, pc, top, steps);
      if (const auto s = call(r, f, kept_steps)) {
        return *s;
      }
      again(r, kept_steps, pc, top, steps);
    } break;
    case 0x11: {
      const std::uint32_t type = read_u32(code, pc);
      const auto all = references(read_u32(code, pc));
      const std::uint32_t i = low(stack, --top);
      if (i >= all.size()) {
        keep(r, kept_steps, pc, top, steps);
        return trapped(trap::table_bounds);
      }
      if (all[i] == 0) {
        keep(r, kept_steps, pc, top, steps);
        return trapped(trap::no_function);
      }
      const auto f = static_cast<std::uint32_t>(all[i] - 1U);
      const std::uint32_t is = function(f).type;
      if (is != type && !same_types(code, type_number(is), type_number(type))) {
        keep(r, kept_steps, pc, top, steps);
        return trapped(trap::other_signature);
      }
      keep(r, kept_steps, pc, top, steps);
      if (const auto s = call(r, f, kept_steps)) {
        return *s;
      }
      again(r, kept_steps, pc, top, steps);
      break;
    }
    case 0x1A:
      --top;
      break;
    case 0x1C:
      pc += 2;
      [[fallthrough]];
    case 0x1B:
      top -= 2;
      if (low(stack, top + 1U) == 0) {
        stack[top - 1U] = stack[top];
      }
      break;
    case 0x6A: // i32.add
      --top;
      stack[top - 1U] = static_cast<std::uint32_t>(low(stack, top - 1U) + low(stack, top));
      if (!follows(code, pc, steps, 0x21)) {
        break;
      }
      [[fallthrough]];
    case 0x21: // local.set
      stack[r.locals + read_u32(code, pc)] = stack[--top];
      if (!follows(code, pc, steps, 0x20)) {
        break;
      }
      [[fallthrough]];
    case 0x20: // local.get
      stack[top++] = stack[r.locals + read_u32(code, pc)];
      if (!follows(code, pc, steps, 0x41)) {
        break;
      }
      [[fallthrough]];
    case 0x41: { // i32.const
      const auto v = static_cast<std::uint32_t>(read_signed(code, pc));
      if (follows(code, pc, steps, 0x6A)) {
        stack[top - 1U] = static_cast<std::uint32_t>(low(stack, top - 1U) + v);
        break;
      }
      stack[top++] = v;
      if (follows(code, pc, steps, 0x28) && !read<std::uint32_t, std::uint32_t>(pc, top)) {
        keep(r, kept_steps, pc, top, steps);
        return trapped(trap::memory_bounds);
      }
      break;
    }
    case 0x22:
      stack[r.locals + read_u32(code, pc)] = stack[top - 1U];
      break;
    case 0x23:
      stack[top++] = value_of_global(read_u32(code, pc));
      break;
    case 0x24:
      value_of_global(read_u32(code, pc)) = stack[--top];
      break;
    case 0x25: {
      const auto all = references(read_u32(code, pc));
      const std::uint32_t i = low(stack, top - 1U);
      if (i >= all.size()) {
        keep(r, kept_steps, pc, top, steps);
        return trapped(trap::table_bounds);
      }
      stack[top - 1U] = all[i];
      break;
    }
    case 0x26: {
      const auto all = references(read_u32(code, pc));
      top -= 2;
      const std::uint32_t i = low(stack, top);
      if (i >= all.size()) {
        keep(r, kept_steps, pc, top, steps);
        return trapped(trap::table_bounds);
      }
      all[i] = stack[top + 1U];
      break;
    }
#define RELOCO_WASM_ACCESS(number, ...)                                                                                \
  case number:                                                                                                         \
    if (!__VA_ARGS__(pc, top)) {                                                                                       \
      keep(r, kept_steps, pc, top, steps);                                                                             \
      return trapped(trap::memory_bounds);                                                                             \
    }                                                                                                                  \
    break;
      RELOCO_WASM_ACCESS(0x28, read<std::uint32_t, std::uint32_t>)
      RELOCO_WASM_ACCESS(0x29, read<std::uint64_t, std::uint64_t>)
      RELOCO_WASM_ACCESS(0x2A, read<std::uint32_t, std::uint32_t>)
      RELOCO_WASM_ACCESS(0x2B, read<std::uint64_t, std::uint64_t>)
      RELOCO_WASM_ACCESS(0x2C, read<std::int8_t, std::int32_t>)
      RELOCO_WASM_ACCESS(0x2D, read<std::uint8_t, std::uint32_t>)
      RELOCO_WASM_ACCESS(0x2E, read<std::int16_t, std::int32_t>)
      RELOCO_WASM_ACCESS(0x2F, read<std::uint16_t, std::uint32_t>)
      RELOCO_WASM_ACCESS(0x30, read<std::int8_t, std::int64_t>)
      RELOCO_WASM_ACCESS(0x31, read<std::uint8_t, std::uint64_t>)
      RELOCO_WASM_ACCESS(0x32, read<std::int16_t, std::int64_t>)
      RELOCO_WASM_ACCESS(0x33, read<std::uint16_t, std::uint64_t>)
      RELOCO_WASM_ACCESS(0x34, read<std::int32_t, std::int64_t>)
      RELOCO_WASM_ACCESS(0x35, read<std::uint32_t, std::uint64_t>)
      RELOCO_WASM_ACCESS(0x36, write<std::uint32_t>)
      RELOCO_WASM_ACCESS(0x37, write<std::uint64_t>)
      RELOCO_WASM_ACCESS(0x38, write<std::uint32_t>)
      RELOCO_WASM_ACCESS(0x39, write<std::uint64_t>)
      RELOCO_WASM_ACCESS(0x3A, write<std::uint8_t>)
      RELOCO_WASM_ACCESS(0x3B, write<std::uint16_t>)
      RELOCO_WASM_ACCESS(0x3C, write<std::uint8_t>)
      RELOCO_WASM_ACCESS(0x3D, write<std::uint16_t>)
      RELOCO_WASM_ACCESS(0x3E, write<std::uint32_t>)
#undef RELOCO_WASM_ACCESS
    case 0x3F:
      ++pc;
      stack[top++] = std::uint64_t{bytes_} >> where_.memory.value_or(memory_entry{}).shift;
      break;
    case 0x40:
      ++pc;
      {
        const std::size_t had = bytes_;
        stack[top - 1U] = grow(low(stack, top - 1U));
        pay(steps, bytes_ - had);
      }
      break;
    case 0x42:
      stack[top++] = read_signed(code, pc);
      break;
    case 0x43:
      stack[top++] = load<std::uint32_t>(code, pc);
      pc += 4;
      break;
    case 0x44:
      stack[top++] = load<std::uint64_t>(code, pc);
      pc += 8;
      break;
    case 0x45:
      stack[top - 1U] = low(stack, top - 1U) == 0 ? 1U : 0U;
      break;
    case 0x50:
      stack[top - 1U] = stack[top - 1U] == 0 ? 1U : 0U;
      break;
#define RELOCO_WASM_COMPARE(number, first, I)                                                                          \
  case number:                                                                                                         \
    --top;                                                                                                             \
    stack[top - 1U] =                                                                                                  \
        compare<I>((number) - (first), static_cast<I>(stack[top - 1U]), static_cast<I>(stack[top])) ? 1U : 0U;         \
    break;
#define RELOCO_WASM_COMPARISONS(first, I)                                                                              \
  RELOCO_WASM_COMPARE((first) + 0U, first, I)                                                                          \
  RELOCO_WASM_COMPARE((first) + 1U, first, I)                                                                          \
  RELOCO_WASM_COMPARE((first) + 2U, first, I)                                                                          \
  RELOCO_WASM_COMPARE((first) + 3U, first, I)                                                                          \
  RELOCO_WASM_COMPARE((first) + 4U, first, I)                                                                          \
  RELOCO_WASM_COMPARE((first) + 5U, first, I)                                                                          \
  RELOCO_WASM_COMPARE((first) + 6U, first, I)                                                                          \
  RELOCO_WASM_COMPARE((first) + 7U, first, I)                                                                          \
  RELOCO_WASM_COMPARE((first) + 8U, first, I)                                                                          \
  RELOCO_WASM_COMPARE((first) + 9U, first, I)
      RELOCO_WASM_COMPARISONS(0x46U, std::uint32_t)
      RELOCO_WASM_COMPARISONS(0x51U, std::uint64_t)
#undef RELOCO_WASM_COMPARISONS
#undef RELOCO_WASM_COMPARE
#define RELOCO_WASM_ONE(number, first, I)                                                                              \
  case number:                                                                                                         \
    stack[top - 1U] = calculate<I>((number) - (first), static_cast<I>(stack[top - 1U]), I{0});                         \
    break;
#define RELOCO_WASM_TWO(number, first, I)                                                                              \
  case number:                                                                                                         \
    --top;                                                                                                             \
    stack[top - 1U] = calculate<I>((number) - (first), static_cast<I>(stack[top - 1U]), static_cast<I>(stack[top]));   \
    break;
#define RELOCO_WASM_DIVIDE(number, first, I)                                                                           \
  case number:                                                                                                         \
    --top;                                                                                                             \
    if (const auto t = divide<I>((number) - (first), stack[top - 1U], static_cast<I>(stack[top]))) {                   \
      keep(r, kept_steps, pc, top, steps);                                                                             \
      return trapped(*t);                                                                                              \
    }                                                                                                                  \
    break;
#define RELOCO_WASM_CALCULATIONS(first, I)                                                                             \
  RELOCO_WASM_ONE((first) + 0U, first, I)                                                                              \
  RELOCO_WASM_ONE((first) + 1U, first, I)                                                                              \
  RELOCO_WASM_ONE((first) + 2U, first, I)                                                                              \
  RELOCO_WASM_TWO((first) + 4U, first, I)                                                                              \
  RELOCO_WASM_TWO((first) + 5U, first, I)                                                                              \
  RELOCO_WASM_DIVIDE((first) + 6U, (first) + 6U, I)                                                                    \
  RELOCO_WASM_DIVIDE((first) + 7U, (first) + 6U, I)                                                                    \
  RELOCO_WASM_DIVIDE((first) + 8U, (first) + 6U, I)                                                                    \
  RELOCO_WASM_DIVIDE((first) + 9U, (first) + 6U, I)                                                                    \
  RELOCO_WASM_TWO((first) + 10U, first, I)                                                                             \
  RELOCO_WASM_TWO((first) + 11U, first, I)                                                                             \
  RELOCO_WASM_TWO((first) + 12U, first, I)                                                                             \
  RELOCO_WASM_TWO((first) + 13U, first, I)                                                                             \
  RELOCO_WASM_TWO((first) + 14U, first, I)                                                                             \
  RELOCO_WASM_TWO((first) + 15U, first, I)                                                                             \
  RELOCO_WASM_TWO((first) + 16U, first, I)                                                                             \
  RELOCO_WASM_TWO((first) + 17U, first, I)
      RELOCO_WASM_CALCULATIONS(0x67U, std::uint32_t)
      RELOCO_WASM_CALCULATIONS(0x79U, std::uint64_t)
      RELOCO_WASM_TWO(0x7CU, 0x79U, std::uint64_t) // the add of 32 bits is above
#undef RELOCO_WASM_CALCULATIONS
#undef RELOCO_WASM_DIVIDE
#undef RELOCO_WASM_TWO
#undef RELOCO_WASM_ONE
    case 0x8B: // floats without calculating: abs, neg, copysign
      stack[top - 1U] &= 0x7FFFFFFFU;
      break;
    case 0x8C:
      stack[top - 1U] ^= 0x80000000U;
      break;
    case 0x98:
      --top;
      stack[top - 1U] = (stack[top - 1U] & 0x7FFFFFFFU) | (stack[top] & 0x80000000U);
      break;
    case 0x99:
      stack[top - 1U] &= ~(std::uint64_t{1} << 63U);
      break;
    case 0x9A:
      stack[top - 1U] ^= std::uint64_t{1} << 63U;
      break;
    case 0xA6: {
      constexpr std::uint64_t sign = std::uint64_t{1} << 63U;
      --top;
      stack[top - 1U] = (stack[top - 1U] & ~sign) | (stack[top] & sign);
      break;
    }
    case 0xA7:
    case 0xAD: // the upper half of a small one is always 0
    case 0xBC:
    case 0xBD:
    case 0xBE:
    case 0xBF:
      stack[top - 1U] = op == 0xA7 ? low(stack, top - 1U) : stack[top - 1U];
      break;
    case 0xAC:
    case 0xC4:
      stack[top - 1U] = extend<std::int32_t, std::int64_t>(low(stack, top - 1U));
      break;
    case 0xC0:
      stack[top - 1U] = extend<std::int8_t, std::int32_t>(low(stack, top - 1U));
      break;
    case 0xC1:
      stack[top - 1U] = extend<std::int16_t, std::int32_t>(low(stack, top - 1U));
      break;
    case 0xC2:
      stack[top - 1U] = extend<std::int8_t, std::int64_t>(low(stack, top - 1U));
      break;
    case 0xC3:
      stack[top - 1U] = extend<std::int16_t, std::int64_t>(low(stack, top - 1U));
      break;
    case 0xD0:
      ++pc;
      stack[top++] = 0;
      break;
    case 0xD1:
      stack[top - 1U] = stack[top - 1U] == 0 ? 1U : 0U;
      break;
    case 0xD2:
      stack[top++] = std::uint64_t{read_u32(code, pc)} + 1U;
      break;
    case 0xFC: {
      const std::uint32_t which = read_u32(code, pc);
      if (which < 8) {
        truncate_near_instruction(which, stack[top - 1U]);
        break;
      }
      keep(r, kept_steps, pc, top, steps);
      if (const auto t = many(r, which, kept_steps)) {
        return trapped(*t);
      }
      again(r, kept_steps, pc, top, steps);
      break;
    }
    default:
      keep(r, kept_steps, pc, top, steps);
      if (const auto t = float_instruction(op, stack, r.top)) {
        return trapped(*t);
      }
      again(r, kept_steps, pc, top, steps);
      break;
    }
  }
  return stop::done;
}

} // namespace detail
} // namespace reloco::wasm
