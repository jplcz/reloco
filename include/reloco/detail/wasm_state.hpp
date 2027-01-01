// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file wasm_state.hpp
 * @brief For `wasm.hpp`: writes down how far an instance is, and proves that such a state is one that the module can
 * have.
 *
 * What runs relies on what the checker has shown: that it is at an instruction, with as many values of such types as
 * that needs. Somebody else may have written the state, so this has to be shown again for each call on the stack. The
 * calls are put in the order of their places in the module; then the checker goes through all of it once, as for
 * loading it, and `proof` looks at each of them when the checker is there.
 */

#include "../array.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../int_ops.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../span.hpp"
#include "../xxhash.hpp"
#include "assert.hpp"
#include "wasm_check.hpp"
#include "wasm_code.hpp"
#include "wasm_run.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::wasm::detail {

/** @brief What an instance was doing. */
enum class activity : std::uint8_t {
  nothing,  ///< No function runs.
  running,  ///< It was between two instructions.
  waiting,  ///< It has called a function of the host, which has not answered.
  first,    ///< The function that was begun is one of the host, and was not called yet.
  answered, ///< And that has answered.
};

inline constexpr std::uint32_t state_magic = 0x31535752U; // "RWS1"
inline constexpr std::size_t state_block = 256;           // bytes of memory, which are left out if all are 0

/** @brief Gives numbers and bytes to a function, some at once, and the sum of all at the end. */
template <typename F> class RELOCO_POINTER state_writer {
public:
  explicit state_writer(F &write RELOCO_LIFETIMEBOUND) noexcept : write_(write) {}

  void number(std::uint64_t v) noexcept {
    for (; v >= 0x80U; v >>= 7U) {
      byte(static_cast<std::uint8_t>((v & 0x7FU) | 0x80U));
    }
    byte(static_cast<std::uint8_t>(v));
  }
  void fixed(std::uint64_t v) noexcept {
    for (unsigned i = 0; i < 8; ++i) {
      byte(static_cast<std::uint8_t>(v >> (8U * i) & 0xFFU));
    }
  }
  void bytes(span<const std::byte> b) noexcept {
    flush();
    give(write_, sum_, good_, b);
  }
  [[nodiscard]] result<void> finish() noexcept {
    flush();
    fixed(sum_.finish());
    flush();
    return good_;
  }
  [[nodiscard]] bool is_good() const noexcept { return good_.has_value(); }

private:
  void byte(std::uint8_t b) noexcept {
    if (size_ == room_.size()) {
      flush();
    }
    room_[size_++] = static_cast<std::byte>(b);
  }
  void flush() noexcept {
    give(write_, sum_, good_, room_.as_span().first(size_));
    size_ = 0;
  }
  static void give(F &write, xxh64_hasher &sum, result<void> &good, span<const std::byte> b) noexcept {
    sum.write(b);
    if (good && !b.empty()) {
      good = write(b);
    }
  }

  F &write_;
  xxh64_hasher sum_{};
  result<void> good_{};
  std::size_t size_{0};
  array<std::byte, 128> room_{};
};

/** @brief Gets them from a function again. After an error it gives zeros. */
template <typename F> class RELOCO_POINTER state_reader {
public:
  explicit state_reader(F &read RELOCO_LIFETIMEBOUND) noexcept : read_(read) {}

  [[nodiscard]] std::uint64_t number() noexcept {
    std::uint64_t v = 0;
    for (unsigned shift = 0; shift < 64U; shift += 7U) {
      const std::uint64_t b = byte();
      v |= (b & 0x7FU) << shift;
      if (b < 0x80U) {
        return v;
      }
    }
    refuse();
    return 0;
  }
  /** @brief One that is at most @p most; else the state is not good. */
  [[nodiscard]] std::uint64_t number(std::uint64_t most) noexcept {
    const std::uint64_t v = number();
    if (v > most) {
      refuse();
      return 0;
    }
    return v;
  }
  [[nodiscard]] std::uint64_t fixed() noexcept {
    std::uint64_t v = 0;
    for (unsigned i = 0; i < 8; ++i) {
      v |= std::uint64_t{byte()} << (8U * i);
    }
    return v;
  }
  void bytes(span<std::byte> out) noexcept {
    if (!why_ && !out.empty()) {
      if (const result<void> r = read_(out); !r) {
        why_ = r.error();
      }
    }
    if (why_) {
      out.fill(std::byte{0});
    }
    sum_.write(out);
  }
  /** @brief Whether the sum is right. */
  void finish() noexcept {
    const std::uint64_t sum = sum_.finish();
    if (fixed() != sum) {
      refuse();
    }
  }
  void refuse() noexcept { why_ = why_ ? why_ : optional<error>(error::bad_message); }
  [[nodiscard]] bool is_good() const noexcept { return !why_.has_value(); }
  /** @brief What `read` has said, or `bad_message`. */
  [[nodiscard]] error why() const noexcept { return why_.value_or(error::bad_message); }

private:
  [[nodiscard]] std::uint8_t byte() noexcept {
    array<std::byte, 1> b{};
    bytes(b.as_span());
    return std::to_integer<std::uint8_t>(b[0]);
  }

  F &read_;
  xxh64_hasher sum_{};
  optional<error> why_{};
};

/** @brief Whether a module can have such a value of this type. */
[[nodiscard]] inline bool is_possible(type t, std::uint64_t bits, std::uint32_t functions) noexcept {
  switch (t) {
  case type::i32:
  case type::f32:
    return bits <= 0xFFFFFFFFU;
  case type::function:
    return bits <= functions; // 1 more than its number, or 0
  case type::external:
    return bits <= std::uint64_t{1} << 32U;
  default:
    return true;
  }
}

/** @brief Shows that the calls on the stack of a machine are possible, and says where their next jumps are. */
class RELOCO_POINTER proof {
public:
  static constexpr bool looks = true;

  proof(machine &m RELOCO_LIFETIMEBOUND, std::uint32_t functions, std::uint32_t imported,
        optional<std::uint32_t> waits_for) noexcept
      : machine_(m), functions_(functions), imported_(imported), waits_for_(waits_for) {}

  /** @brief Goes from the last call to the first one, counts them, and looks at where they have their values.
   * `bad_message`, or `no_space`: the stack is too small for what they may need later. */
  [[nodiscard]] result<void> find_calls() noexcept {
    const registers r = machine_.state();
    const auto stack = machine_.stack();
    std::uint32_t function = r.function;
    std::uint32_t pc = r.pc;
    std::size_t locals = r.locals;
    std::size_t end = r.top;
    calls_ = 0;
    while (function != 0) {
      const std::uint32_t i = function - 1U;
      if (i < imported_ || i >= functions_ || locals > end) {
        return reloco::unexpected(error::bad_message);
      }
      const function_entry f = machine_.function(i);
      const std::size_t record = saturating_sum(locals, f.locals);
      const std::size_t values = saturating_sum(record, frame_words);
      if (values > end) {
        return reloco::unexpected(error::bad_message);
      }
      if (f.height > stack.size() - values) {
        return reloco::unexpected(error::no_space);
      }
      if (!room_.empty()) {
        room_[calls_] = std::uint64_t{pc} << 32U | calls_;
        room_[room_.size() - 1U - calls_] = std::uint64_t{i} << 32U | locals;
      }
      ++calls_;
      outermost_ = i;
      end = locals; // whoever called it has its values before
      const auto caller = stack.subspan(record, frame_words);
      const std::uint64_t a = caller[0];
      const std::uint64_t b = caller[1];
      const std::size_t outer = field(b, 0, 32);
      function = field(b, 32, 32);
      pc = field(a, 0, 32);
      if (function == 0 ? locals != 0 || b != 0 || pc != 0 : outer >= locals) {
        return reloco::unexpected(error::bad_message);
      }
      locals = outer;
    }
    return {};
  }
  /** @brief Puts the calls in the order of their places. @p room has two words for each. */
  void sort_calls(span<std::uint64_t> room RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    room_ = room;
    const result<void> again = find_calls();
    RELOCO_ASSERT(again.has_value(), "wasm: the calls were good before");
    const auto places = room_.first(calls_);
    std::make_heap(places.begin(), places.end());
    std::sort_heap(places.begin(), places.end());
  }
  [[nodiscard]] std::uint32_t calls() const noexcept { return calls_; }
  /** @brief The function that was called first. */
  [[nodiscard]] std::uint32_t outermost() const noexcept { return outermost_; }
  /** @brief Whether the checker came to all of them. */
  [[nodiscard]] bool is_done() const noexcept { return next_ == calls_; }

  /** @brief The checker is before an instruction. */
  [[nodiscard]] bool look(const checker &c) noexcept {
    while (next_ < calls_ && field(room_[next_], 32, 32) == c.place()) {
      if (!is_right(c, field(room_[next_], 0, 32))) {
        return false;
      }
      ++next_;
    }
    return next_ == calls_ || field(room_[next_], 32, 32) > c.place(); // else it was within an instruction
  }

private:
  struct call {
    std::uint32_t function{0};
    std::size_t locals{0};
  };
  /** @brief The call @p i, from the last one. */
  [[nodiscard]] call at(std::uint32_t i) const noexcept {
    const std::uint64_t w = room_[room_.size() - 1U - i];
    return {field(w, 32, 32), field(w, 0, 32)};
  }
  [[nodiscard]] bool is_possible_at(std::size_t i, type t) const noexcept {
    return is_possible(t, machine_.stack()[i], functions_);
  }
  [[nodiscard]] bool is_right(const checker &c, std::uint32_t i) noexcept {
    const call mine = at(i);
    if (mine.function != c.function()) {
      return false;
    }
    const function_entry f = machine_.function(mine.function);
    const std::size_t values = saturating_sum(mine.locals, f.locals, frame_words);
    for (std::uint32_t k = 0; k < f.locals; ++k) {
      if (!is_possible_at(mine.locals + k, c.local_type(k))) {
        return false;
      }
    }
    // What it has called, if it waits for that: the one before it in the list, or one of the host.
    const optional<std::uint32_t> called = i != 0 ? optional<std::uint32_t>(at(i - 1U).function) : waits_for_;
    std::size_t end = machine_.state().top;
    std::uint32_t gives = 0;
    if (called) {
      if (!c.has_called(*called)) {
        return false;
      }
      const signature s = machine_.type_number(machine_.function(*called).type);
      gives = s.gives;
      end = i != 0 ? at(i - 1U).locals : end - std::min<std::size_t>(end, s.takes);
      for (std::uint32_t k = 0; i == 0 && k < s.takes; ++k) { // else they are its locals
        if (!is_possible_at(end + k, c.type_of(s.parameters(), k))) {
          return false;
        }
      }
    }
    bool right = c.each_value([this, &end, &gives, values](type t) noexcept {
      if (gives != 0) { // it is not there yet
        --gives;
        return true;
      }
      if (end <= values) {
        return false;
      }
      --end;
      return is_possible_at(end, t);
    });
    right = right && end == values;
    if (right) {
      if (i == 0) {
        machine_.state().jump = c.next_jump();
      } else {
        const call inner = at(i - 1U);
        std::uint64_t &w = machine_.stack()[inner.locals + machine_.function(inner.function).locals];
        w = field(w, 0, 32) | std::uint64_t{c.next_jump()} << 32U;
      }
    }
    return right;
  }

  machine &machine_;
  span<std::uint64_t> room_{}; // from the front: places in the module and which call; from the back: the calls
  std::uint32_t functions_;
  std::uint32_t imported_;
  optional<std::uint32_t> waits_for_;
  std::uint32_t calls_{0};
  std::uint32_t next_{0};
  std::uint32_t outermost_{0};
};

} // namespace reloco::wasm::detail
