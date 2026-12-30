// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file bpf.ipp
 * @brief Out-of-line bodies for `bpf.hpp`. Included from there inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail::bpf {

// The lowest three bits of a code.
enum : unsigned { ld = 0, ldx = 1, st = 2, stx = 3, alu32 = 4, jmp64 = 5, jmp32 = 6, alu64 = 7 };
// Calculations, by the highest four bits; `end` turns bytes around.
enum : unsigned { add, sub, mul, divide, bit_or, bit_and, lsh, rsh, neg, modulo, bit_xor, mov, arsh, end };
// Jumps, by the highest four bits.
enum : unsigned { ja, jeq, jgt, jge, jset, jne, jsgt, jsge, call, leave, jlt, jle, jslt, jsle };
enum : unsigned { mode_imm = 0x00, mode_mem = 0x60, mode_signed = 0x80, mode_atomic = 0xC0 };
inline constexpr unsigned by_register = 8;
inline constexpr unsigned wide_constant = 0x18;

/** @brief The instruction @p at, which is there. */
[[nodiscard]] RELOCO_UNSAFE("callers pass the number of an instruction of the program") inline instruction
    load(span<const std::byte> code, std::size_t at) noexcept {
  RELOCO_UNSAFE("the eight bytes are there, by the contract") {
    const auto byte = [&](std::size_t i) noexcept {
      return std::to_integer<std::uint32_t>(code.unchecked_at(at * 8 + i));
    };
    instruction i;
    i.code = static_cast<std::uint8_t>(byte(0));
    i.to = static_cast<std::uint8_t>(byte(1) & 15U);
    i.from = static_cast<std::uint8_t>(byte(1) >> 4U);
    i.offset = static_cast<std::int16_t>(static_cast<std::uint16_t>(byte(2) | byte(3) << 8U));
    i.value = static_cast<std::int32_t>(byte(4) | byte(5) << 8U | byte(6) << 16U | byte(7) << 24U);
    return i;
  }
}
[[nodiscard]] constexpr std::size_t access_size(unsigned code) noexcept {
  constexpr array<std::uint8_t, 4> sizes{{4, 2, 1, 8}};
  return sizes[code >> 3U & 3U];
}

/** @brief What is wrong with an instruction by itself; empty if nothing is. */
[[nodiscard]] RELOCO_NOINLINE inline string_view check_calculation(const instruction &i) noexcept {
  const unsigned kind = i.code & 7U;
  const unsigned operation = i.code >> 4U;
  const bool from_register = (i.code & by_register) != 0;
  if (operation > end) {
    return "no such instruction";
  }
  if (operation == end) {
    if (i.value != 16 && i.value != 32 && i.value != 64) {
      return "bytes of a number of no such size";
    }
    return i.from != 0 || i.offset != 0 || (kind == alu64 && from_register) ? "no such instruction" : "";
  }
  if (operation == neg) {
    return i.from != 0 || i.offset != 0 || i.value != 0 || from_register ? "no such instruction" : "";
  }
  if (from_register ? i.value != 0 : i.from != 0) {
    return "a field is used that has no meaning here";
  }
  if (operation == mov) {
    const bool extends = from_register && (i.offset == 8 || i.offset == 16 || (kind == alu64 && i.offset == 32));
    return i.offset != 0 && !extends ? "no such instruction" : "";
  }
  if ((operation == divide || operation == modulo) ? i.offset != 0 && i.offset != 1 : i.offset != 0) {
    return "no such instruction";
  }
  if (!from_register) {
    if ((operation == divide || operation == modulo) && i.value == 0) {
      return "division by 0";
    }
    if ((operation == lsh || operation == rsh || operation == arsh) &&
        (i.value < 0 || i.value >= (kind == alu64 ? 64 : 32))) {
      return "a shift by more bits than there are";
    }
  }
  return "";
}
[[nodiscard]] RELOCO_NOINLINE inline string_view check_access(const instruction &i) noexcept {
  const unsigned kind = i.code & 7U;
  const unsigned mode = i.code & 0xE0U;
  const std::size_t size = access_size(i.code);
  if (kind == ld) {
    return "an instruction for old packet filters, or a constant that stands for a map";
  }
  if (mode == mode_signed   ? kind != ldx || size == 8
      : mode == mode_atomic ? kind != stx || size < 4
                            : mode != mode_mem) {
    return "no such instruction";
  }
  if (kind == st ? i.from != 0 : mode != mode_atomic && i.value != 0) {
    return "a field is used that has no meaning here";
  }
  if (mode == mode_atomic) {
    const unsigned operation = static_cast<std::uint32_t>(i.value) & ~1U;
    const bool plain = operation == 0x00 || operation == 0x40 || operation == 0x50 || operation == 0xA0;
    if (!plain && i.value != 0xE1 && i.value != 0xF1) {
      return "no such atomic operation";
    }
  }
  const unsigned base = kind == ldx ? i.from : i.to;
  if (base == 10 &&
      (i.offset < -static_cast<std::int32_t>(frame_size) || i.offset + static_cast<std::int32_t>(size) > 0)) {
    return "memory outside of the stack";
  }
  return "";
}
[[nodiscard]] RELOCO_NOINLINE inline string_view check_jump(const instruction &i) noexcept {
  const unsigned kind = i.code & 7U;
  const unsigned operation = i.code >> 4U;
  const bool from_register = (i.code & by_register) != 0;
  if (operation > jsle || (kind == jmp32 && (operation == call || operation == leave))) {
    return "no such instruction";
  }
  if (operation == ja) {
    return from_register || i.to != 0 || i.from != 0 || (kind == jmp32 ? i.offset != 0 : i.value != 0)
               ? "a field is used that has no meaning here"
               : "";
  }
  if (operation == call) {
    return from_register || i.to != 0 || i.offset != 0 || i.from > 1 ? "no such kind of call" : "";
  }
  if (operation == leave) {
    return from_register || i.to != 0 || i.from != 0 || i.offset != 0 || i.value != 0
               ? "a field is used that has no meaning here"
               : "";
  }
  return (from_register ? i.value != 0 : i.from != 0) ? "a field is used that has no meaning here" : "";
}

/** @brief Where an instruction may go on, and which registers it needs and gives. */
struct effects {
  std::uint16_t needs{0};
  std::uint16_t gives{0};
  std::uint16_t loses{0};
  bool goes_on{true};
  bool jumps{false};
  bool enters{false}; // a function of the program
  std::int64_t target{0};
};
[[nodiscard]] constexpr std::uint16_t bit(unsigned r) noexcept { return static_cast<std::uint16_t>(1U << r); }
[[nodiscard]] RELOCO_NOINLINE inline effects effects_of(const instruction &i, std::size_t at) noexcept {
  const unsigned kind = i.code & 7U;
  const unsigned operation = i.code >> 4U;
  const std::uint16_t second = (i.code & by_register) != 0 ? bit(i.from) : std::uint16_t{0};
  effects e;
  switch (kind) {
  case alu32:
  case alu64:
    e.gives = bit(i.to);
    e.needs = operation == mov                       ? second
              : operation == neg || operation == end ? bit(i.to)
                                                     : static_cast<std::uint16_t>(bit(i.to) | second);
    break;
  case ld:
    e.gives = bit(i.to);
    break;
  case ldx:
    e.gives = bit(i.to);
    e.needs = bit(i.from);
    break;
  case st:
    e.needs = bit(i.to);
    break;
  case stx: {
    e.needs = static_cast<std::uint16_t>(bit(i.to) | bit(i.from));
    if ((i.code & 0xE0U) == mode_atomic && (i.value & 1) != 0) { // they give what was there
      e.gives = i.value == 0xF1 ? bit(0) : bit(i.from);
      e.needs = static_cast<std::uint16_t>(e.needs | (i.value == 0xF1 ? 1U : 0U));
    }
    break;
  }
  default: {
    const auto next = static_cast<std::int64_t>(at) + 1;
    e.target = next + (kind == jmp32 && operation == ja ? i.value : i.offset);
    e.jumps = operation != call && operation != leave;
    e.goes_on = operation != ja && operation != leave;
    if (operation == leave) {
      e.needs = bit(0);
    } else if (operation == call) {
      e.gives = bit(0);
      e.loses = 0x3E; // R1 to R5
      e.enters = i.from == 1;
      e.target = next + i.value;
    } else if (operation != ja) {
      e.needs = static_cast<std::uint16_t>(bit(i.to) | second);
    }
  }
  }
  return e;
}

inline constexpr std::uint16_t reached = 0x8000;
inline constexpr std::uint16_t queued = 0x4000;
inline constexpr std::uint16_t inside = 0x2000; // the second half of a 64-bit constant

/** @brief The instructions that are still to be looked at with what is known. */
struct RELOCO_POINTER flow {
  span<std::uint16_t> known; // registers with a value whichever way one came, and the flags above
  span<std::uint32_t> waiting;
  std::size_t count{0};

  /** @brief Notes that one may come to @p at with these registers; whether there is an instruction. */
  [[nodiscard]] bool reach(std::int64_t at, std::uint16_t have) noexcept {
    if (at < 0 || static_cast<std::uint64_t>(at) >= known.size()) {
      return false;
    }
    std::uint16_t &k = known[static_cast<std::size_t>(at)];
    if ((k & inside) != 0) {
      return false;
    }
    const auto both = static_cast<std::uint16_t>((k & reached) != 0 ? k & have : have);
    if ((k & reached) != 0 && both == (k & 0x7FFU)) {
      return true;
    }
    const bool waits = (k & queued) != 0;
    k = static_cast<std::uint16_t>(both | reached | queued);
    if (!waits) {
      waiting[count++] = static_cast<std::uint32_t>(at); // each is there once at most
    }
    return true;
  }
  [[nodiscard]] std::size_t next() noexcept {
    const std::size_t at = waiting[--count];
    known[at] = static_cast<std::uint16_t>(known[at] & ~queued);
    return at;
  }
};

/** @brief Checks each instruction by itself, and marks the halves of 64-bit constants. */
[[nodiscard]] RELOCO_NOINLINE inline expected<void, bpf_problem> check_each(span<const std::byte> code,
                                                                            span<std::uint16_t> known) noexcept {
  for (std::size_t at = 0; at < known.size(); ++at) {
    instruction i;
    RELOCO_UNSAFE("at is below the size of `known`, which is that of the program") { i = load(code, at); }
    known[at] = 0;
    const unsigned kind = i.code & 7U;
    if (i.to > 10 || i.from > 10) {
      return reloco::unexpected(bpf_problem{at, "no such register"});
    }
    if (i.code == wide_constant && i.from == 0) {
      instruction half;
      if (i.offset == 0 && at + 1 < known.size()) {
        RELOCO_UNSAFE("just compared") { half = load(code, at + 1); }
      } else {
        half.code = 1;
      }
      if (half.code != 0 || half.to != 0 || half.from != 0 || half.offset != 0) {
        return reloco::unexpected(bpf_problem{at, "half of a 64-bit constant"});
      }
      known[++at] = inside;
    } else {
      const string_view what = kind == alu32 || kind == alu64   ? check_calculation(i)
                               : kind == jmp32 || kind == jmp64 ? check_jump(i)
                                                                : check_access(i);
      if (!what.empty()) {
        return reloco::unexpected(bpf_problem{at, what});
      }
    }
    const bool writes = kind == alu32 || kind == alu64 || kind == ld || kind == ldx;
    const bool fetches = kind == stx && (i.code & 0xE0U) == mode_atomic && (i.value & 1) != 0 && i.value != 0xF1;
    if ((writes && i.to == 10) || (fetches && i.from == 10)) {
      return reloco::unexpected(bpf_problem{at, "R10 is not to be written"});
    }
  }
  return {};
}

RELOCO_API expected<void, bpf_problem> verify(span<const std::byte> code, span<std::uint16_t> known,
                                              span<std::uint32_t> waiting) noexcept {
  const std::size_t size = code.size() / 8;
  if (size == 0 || code.size() % 8 != 0) {
    return reloco::unexpected(bpf_problem{0, "no whole instructions"});
  }
  if (size > known.size()) {
    return reloco::unexpected(bpf_problem{known.size(), "too many instructions"});
  }
  if (auto e = check_each(code, known.first(size)); !e) {
    return e;
  }
  flow f{known.first(size), waiting.first(size)};
  (void)f.reach(0, static_cast<std::uint16_t>(bit(1) | bit(2) | bit(10)));
  while (f.count != 0) {
    const std::size_t at = f.next();
    instruction i;
    RELOCO_UNSAFE("only instructions that are there wait") { i = load(code, at); }
    const effects e = effects_of(i, at);
    const auto have = static_cast<std::uint16_t>(f.known[at] & 0x7FFU);
    if ((e.needs & ~have) != 0) {
      return reloco::unexpected(bpf_problem{at, "a register may have no value yet"});
    }
    const auto after = static_cast<std::uint16_t>((have & ~e.loses) | e.gives);
    if (e.jumps && !f.reach(e.target, after)) {
      return reloco::unexpected(bpf_problem{at, "a jump to nowhere"});
    }
    if (e.enters && !f.reach(e.target, static_cast<std::uint16_t>((have & 0x3EU) | bit(10)))) {
      return reloco::unexpected(bpf_problem{at, "a call to nowhere"});
    }
    if (e.goes_on && !f.reach(static_cast<std::int64_t>(at) + (i.code == wide_constant ? 2 : 1), after)) {
      return reloco::unexpected(bpf_problem{at, "the program goes on after its end"});
    }
  }
  return {};
}

/** @brief The low bits of a number, as a signed one of that size. */
[[nodiscard]] constexpr std::uint64_t extend(std::uint64_t v, unsigned bits) noexcept {
  const std::uint64_t sign = std::uint64_t{1} << (bits - 1U);
  const std::uint64_t low = bits == 64 ? v : v & ((sign << 1U) - 1U);
  return (low ^ sign) - sign;
}
[[nodiscard]] constexpr bool is_negative(std::uint64_t v) noexcept { return v >> 63U != 0; }
[[nodiscard]] constexpr std::uint64_t magnitude(std::uint64_t v) noexcept { return is_negative(v) ? 0U - v : v; }

/** @brief A quotient or remainder as BPF defines it: by 0 it is 0 or the number itself; no traps. */
[[nodiscard]] RELOCO_NOINLINE inline std::uint64_t divided(std::uint64_t a, std::uint64_t b, bool remainder,
                                                           bool is_signed) noexcept {
  if (b == 0) {
    return remainder ? a : 0;
  }
  if (!is_signed) {
    return remainder ? a % b : a / b;
  }
  const std::uint64_t x = magnitude(a);
  const std::uint64_t y = magnitude(b);
  const std::uint64_t v = remainder ? x % y : x / y;
  return is_negative(a) != (!remainder && is_negative(b)) ? 0U - v : v;
}
[[nodiscard]] RELOCO_NOINLINE inline std::uint64_t swapped(std::uint64_t v, unsigned bits, bool turn) noexcept {
  std::uint64_t out = 0;
  for (unsigned i = 0; i < bits; i += 8) {
    out |= (v >> i & 0xFFU) << (turn ? bits - 8U - i : i);
  }
  return out;
}

/** @brief @p a and @p b are 64 bits, or 32 of which the upper ones are 0; so is what comes out for @p wide or not. */
[[nodiscard]] inline std::uint64_t calculate(const instruction &i, bool wide, std::uint64_t a,
                                             std::uint64_t b) noexcept {
  const unsigned bits = wide ? 64U : 32U;
  const auto shift = static_cast<unsigned>(b & (bits - 1U));
  std::uint64_t v = 0;
  switch (i.code >> 4U) {
  case add:
    v = a + b;
    break;
  case sub:
    v = a - b;
    break;
  case mul:
    v = a * b;
    break;
  case bit_or:
    v = a | b;
    break;
  case bit_and:
    v = a & b;
    break;
  case bit_xor:
    v = a ^ b;
    break;
  case lsh:
    v = a << shift;
    break;
  case rsh:
    v = a >> shift;
    break;
  case arsh: {
    const std::uint64_t whole = extend(a, bits);
    v = is_negative(whole) ? ~(~whole >> shift) : whole >> shift;
    break;
  }
  case neg:
    v = 0U - a;
    break;
  case mov:
    v = i.offset == 0 ? b : extend(b, static_cast<unsigned>(i.offset) & 63U);
    break;
  case divide:
  case modulo:
    v = i.offset == 0 ? divided(a, b, i.code >> 4U == modulo, false)
                      : divided(extend(a, bits), extend(b, bits), i.code >> 4U == modulo, true);
    break;
  default: // memory is little-endian, so numbers become big-endian by turning them
    return swapped(a, static_cast<unsigned>(i.value), wide || (i.code & by_register) != 0);
  }
  return wide ? v : v & 0xFFFFFFFFU;
}

[[nodiscard]] inline bool holds(unsigned operation, bool wide, std::uint64_t a, std::uint64_t b) noexcept {
  const auto ordered = [wide](std::uint64_t v) noexcept {
    return (wide ? v : extend(v, 32)) ^ (std::uint64_t{1} << 63U); // the order of signed numbers
  };
  switch (operation) {
  case jeq:
    return a == b;
  case jgt:
    return a > b;
  case jge:
    return a >= b;
  case jset:
    return (a & b) != 0;
  case jne:
    return a != b;
  case jlt:
    return a < b;
  case jle:
    return a <= b;
  case jsgt:
    return ordered(a) > ordered(b);
  case jsge:
    return ordered(a) >= ordered(b);
  case jslt:
    return ordered(a) < ordered(b);
  case jsle:
    return ordered(a) <= ordered(b);
  default: // ja
    return true;
  }
}

[[nodiscard]] inline std::uint64_t get(span<const std::byte> from) noexcept {
  std::uint64_t v = 0;
  for (std::size_t i = from.size(); i-- > 0;) {
    v = v << 8U | std::to_integer<std::uint64_t>(from[i]);
  }
  return v;
}
inline void put(span<std::byte> to, std::uint64_t v) noexcept {
  for (std::byte &b : to) {
    b = static_cast<std::byte>(v & 0xFFU);
    v >>= 8U;
  }
}

[[nodiscard]] RELOCO_NOINLINE inline result<void> access(const instruction &i, registers &r,
                                                         const bpf_memory &memory) noexcept {
  const unsigned kind = i.code & 7U;
  const std::size_t size = access_size(i.code);
  const auto offset = static_cast<std::uint64_t>(std::int64_t{i.offset});
  if (kind == ldx) {
    const auto from = memory.read(r[i.from & 15U] + offset, size);
    if (!from) {
      return reloco::unexpected(from.error());
    }
    const std::uint64_t v = get(*from);
    r[i.to & 15U] = (i.code & 0xE0U) == mode_signed ? extend(v, static_cast<unsigned>(size * 8)) : v;
    return {};
  }
  const auto to = memory.write(r[i.to & 15U] + offset, size);
  if (!to) {
    return reloco::unexpected(to.error());
  }
  if ((i.code & 0xE0U) != mode_atomic) {
    put(*to, kind == st ? static_cast<std::uint64_t>(std::int64_t{i.value}) : r[i.from & 15U]);
    return {};
  }
  const std::uint64_t old = get(*to);
  const std::uint64_t mask = size == 8 ? ~std::uint64_t{0} : 0xFFFFFFFFU;
  const std::uint64_t v = r[i.from & 15U];
  switch (static_cast<unsigned>(i.value) & 0xF0U) {
  case 0x40:
    put(*to, old | v);
    break;
  case 0x50:
    put(*to, old & v);
    break;
  case 0xA0:
    put(*to, old ^ v);
    break;
  case 0xE0:
    put(*to, v);
    break;
  case 0xF0:
    if (old == (r[0] & mask)) {
      put(*to, v);
    }
    r[0] = old;
    return {};
  default:
    put(*to, old + v);
  }
  if ((i.value & 1) != 0) {
    r[i.from & 15U] = old;
  }
  return {};
}

} // namespace detail::bpf

RELOCO_API result<std::uint64_t> bpf_program::run(span<const bpf_region> memory, std::uint64_t most,
                                                  const bpf_calls &calls,
                                                  detail::bpf::machine_space space) const noexcept {
  using namespace detail::bpf;
  if (memory.size() > 0x7FFFFFFF) {
    return reloco::unexpected(error::invalid_argument);
  }
  std::fill(space.stack.begin(), space.stack.end(), std::byte{0});
  const bpf_memory all(memory, space.stack);
  registers &r = space.r;
  r = {};
  r[1] = memory.empty() ? 0 : bpf_address(0, 0);
  r[2] = memory.empty() ? 0 : memory[0].bytes().size();
  std::size_t depth = 1;
  r[10] = std::uint64_t{1} << 32U | frame_size; // where the stack of a function ends
  for (std::size_t at = 0; most != 0; --most) {
    instruction i;
    RELOCO_UNSAFE("the program was verified: it only goes to instructions that are there") { i = load(code_, at); }
    ++at;
    const unsigned kind = i.code & 7U;
    const bool wide = kind == alu64 || kind == jmp64;
    if (kind < alu32) {
      if (i.code == wide_constant) {
        instruction high;
        RELOCO_UNSAFE("the second half is there: it was verified") { high = load(code_, at); }
        ++at;
        r[i.to & 15U] = static_cast<std::uint32_t>(i.value) | std::uint64_t{static_cast<std::uint32_t>(high.value)}
                                                                  << 32U;
      } else if (const auto e = access(i, r, all); !e) {
        return reloco::unexpected(e.error());
      }
      continue;
    }
    const std::uint64_t mask = wide ? ~std::uint64_t{0} : 0xFFFFFFFFU;
    const std::uint64_t second =
        ((i.code & by_register) != 0 ? r[i.from & 15U] : static_cast<std::uint64_t>(std::int64_t{i.value})) & mask;
    if (kind == alu32 || kind == alu64) {
      // Turning bytes around works on 64 bits, whatever the kind.
      const bool whole = i.code >> 4U == end;
      r[i.to & 15U] = calculate(i, wide, whole ? r[i.to & 15U] : r[i.to & 15U] & mask, second);
      continue;
    }
    const unsigned operation = i.code >> 4U;
    if (operation == leave) {
      if (--depth == 0) {
        return r[0];
      }
      const frame &back = space.frames[depth - 1];
      for (std::size_t n = 0; n < 4; ++n) {
        r[6 + n] = back.saved[n];
      }
      at = back.next;
      r[10] -= frame_size;
    } else if (operation == call && i.from == 0) {
      const auto v = calls(static_cast<std::uint32_t>(i.value), bpf_arguments{{r[1], r[2], r[3], r[4], r[5]}}, all);
      if (!v) {
        return reloco::unexpected(v.error());
      }
      r[0] = *v;
    } else if (operation == call) {
      if (depth == space.frames.size()) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      frame &here = space.frames[depth - 1];
      for (std::size_t n = 0; n < 4; ++n) {
        here.saved[n] = r[6 + n];
      }
      here.next = static_cast<std::uint32_t>(at);
      ++depth;
      r[10] += frame_size;
      at = static_cast<std::size_t>(static_cast<std::int64_t>(at) + i.value);
    } else if (holds(operation, wide, r[i.to & 15U] & mask, second)) {
      at = static_cast<std::size_t>(static_cast<std::int64_t>(at) +
                                    (operation == ja && kind == jmp32 ? i.value : i.offset));
    }
  }
  return reloco::unexpected(error::timed_out);
}
