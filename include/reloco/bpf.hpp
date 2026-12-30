// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file bpf.hpp
 * @brief Runs small programs that others wrote, in a kernel or a firmware, without trusting them: the BPF instruction
 * set (RFC 9669, also called eBPF), which clang and other compilers make. Filters, rules, probes; new ones without a
 * new firmware.
 *
 * @code
 * // clang -O2 -target bpf -c filter.c; llvm-objcopy -O binary --only-section=.text filter.o filter.bin
 * static reloco::bpf_verifier<4096> work;                         // programs of up to 4096 instructions
 * auto program = work.verify(code);                               // expected<bpf_program, bpf_problem>
 * if (!program) log(program.error().at, program.error().what);
 *
 * static reloco::bpf_machine<> machine;                           // 5 KiB: its registers and stack
 * reloco::array<reloco::bpf_region, 1> memory{{reloco::bpf_region::read_only(packet)}};
 * auto verdict = machine.run(*program, memory, 10000);            // result<std::uint64_t>: what it returned
 * @endcode
 *
 * - **What a program can do**: calculate, read and write the memory that you give it, and call functions of yours. An
 *   address is a number of a region and a place in it, never one of this machine, and each access is checked. After
 *   the given number of instructions it is stopped (`timed_out`). Nothing that a program does can do more than that.
 * - `verify` finds what is wrong before it runs: instructions that there aren't, jumps to nowhere, registers that are
 *   read before they have a value. It does not prove that a program ends or only uses its memory, as Linux does; that
 *   is found out when it happens, as `permission_denied` for memory, and the program is over.
 * - R1 is the address of the first region, and R2 its size. In `memory` there may be more: `bpf_address(1, 0)` is where
 *   the second one begins. Put that into the first one, or give it out from a function.
 * - All of BPF up to version 4 is known, except for the old packet instructions, and 64-bit constants that stand for a
 *   map: a program gets at your tables by calling a function. Atomic instructions work, but are not atomic for others
 *   that use the memory at the same time.
 * - Values in memory are little-endian, whatever this machine is: compile with `-target bpfel`.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "function_ref.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace reloco {

/** @brief Why a program is refused, and the number of the instruction. */
struct bpf_problem {
  std::size_t at{0};
  string_view what{};
};

/** @brief Some memory that a program may use. */
class RELOCO_POINTER bpf_region {
public:
  constexpr bpf_region() noexcept = default;
  [[nodiscard]] static constexpr bpf_region read_only(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept {
    bpf_region r;
    r.bytes_ = bytes;
    return r;
  }
  [[nodiscard]] static constexpr bpf_region writable(span<std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept {
    bpf_region r;
    r.bytes_ = bytes;
    r.room_ = bytes;
    return r;
  }
  /** @brief All of it. */
  [[nodiscard]] constexpr span<const std::byte> bytes() const noexcept { return bytes_; }
  /** @brief All of it, or nothing if it is not to be written. */
  [[nodiscard]] constexpr span<std::byte> room() const noexcept { return room_; }

private:
  span<const std::byte> bytes_{};
  span<std::byte> room_{};
};

/** @brief How programs name the byte @p offset of the region with the number @p region in their memory. */
[[nodiscard]] constexpr std::uint64_t bpf_address(std::uint32_t region, std::uint32_t offset) noexcept {
  return (std::uint64_t{region} + 2U) << 32U | offset; // 0 is nowhere, and 1 the stack
}

/** @brief The memory of a running program, for functions that it calls with addresses. */
class RELOCO_POINTER bpf_memory {
public:
  bpf_memory(span<const bpf_region> regions RELOCO_LIFETIMEBOUND, span<std::byte> stack RELOCO_LIFETIMEBOUND) noexcept
      : regions_(regions), stack_(stack) {}

  /** @brief The @p size bytes at an address, if the program may read them all; else `permission_denied`. */
  [[nodiscard]] result<span<const std::byte>> read(std::uint64_t address, std::uint64_t size) const noexcept {
    const std::uint64_t region = address >> 32U;
    if (region == 1) {
      return part<const std::byte>(stack_, address, size);
    }
    if (region < 2 || region - 2 >= regions_.size()) {
      return reloco::unexpected(error::permission_denied);
    }
    return part<const std::byte>(regions_[static_cast<std::size_t>(region - 2)].bytes(), address, size);
  }
  /** @brief The @p size bytes at an address, if the program may write them all; else `permission_denied`. */
  [[nodiscard]] result<span<std::byte>> write(std::uint64_t address, std::uint64_t size) const noexcept {
    const std::uint64_t region = address >> 32U;
    if (region == 1) {
      return part<std::byte>(stack_, address, size);
    }
    if (region < 2 || region - 2 >= regions_.size()) {
      return reloco::unexpected(error::permission_denied);
    }
    return part<std::byte>(regions_[static_cast<std::size_t>(region - 2)].room(), address, size);
  }

private:
  template <typename Byte>
  [[nodiscard]] static result<span<Byte>> part(span<Byte> all RELOCO_LIFETIMEBOUND, std::uint64_t address,
                                               std::uint64_t size) noexcept {
    const std::uint64_t offset = address & 0xFFFFFFFFU;
    if (offset > all.size() || size > all.size() - offset) {
      return reloco::unexpected(error::permission_denied);
    }
    return all.subspan(static_cast<std::size_t>(offset), static_cast<std::size_t>(size));
  }

  span<const bpf_region> regions_;
  span<std::byte> stack_;
};

using bpf_arguments = array<std::uint64_t, 5>;
/**
 * @brief Your functions: called with the number that the program has, its R1 to R5, and its memory. What it returns
 * goes to R0. An error stops the program, and is what `run` returns; `not_found` fits for a number that you don't know.
 */
using bpf_calls = function_ref<result<std::uint64_t>(std::uint32_t, const bpf_arguments &, const bpf_memory &)>;

namespace detail::bpf {

inline constexpr std::size_t frame_size = 512;

struct instruction {
  std::uint8_t code{0};
  std::uint8_t to{0};
  std::uint8_t from{0};
  std::int16_t offset{0};
  std::int32_t value{0};
};
/** @brief What the caller of a function gets back when that is done. */
struct frame {
  array<std::uint64_t, 4> saved{}; // R6 to R9
  std::uint32_t next{0};
};
/** @brief R0 to R10; the others are never used, but make every number of four bits one that is there. */
using registers = array<std::uint64_t, 16>;
struct RELOCO_POINTER machine_space {
  registers &r;
  span<std::byte> stack;
  span<frame> frames;
};

} // namespace detail::bpf

/** @brief A program that `bpf_verifier` found good. */
class RELOCO_POINTER bpf_program {
public:
  /** @brief The number of its instructions, where those with a 64-bit constant count twice. */
  [[nodiscard]] std::size_t size() const noexcept { return code_.size() / 8; }

  /** @brief For `bpf_machine`. */
  [[nodiscard]] RELOCO_API result<std::uint64_t> run(span<const bpf_region> memory, std::uint64_t most,
                                                     const bpf_calls &calls,
                                                     detail::bpf::machine_space space) const noexcept;

private:
  template <std::size_t> friend class bpf_verifier;
  explicit bpf_program(span<const std::byte> code RELOCO_LIFETIMEBOUND) noexcept : code_(code) {}

  span<const std::byte> code_;
};

namespace detail::bpf {
/** @brief Looks at a program; @p known and @p waiting have a place for each instruction. */
[[nodiscard]] RELOCO_API expected<void, bpf_problem> verify(span<const std::byte> code, span<std::uint16_t> known,
                                                            span<std::uint32_t> waiting) noexcept;
} // namespace detail::bpf

/** @brief The memory to look at programs with, of up to @p Most instructions: 6 bytes for each. Reusable. */
template <std::size_t Most = 4096> class bpf_verifier {
public:
  /** @brief Looks at @p code, which the program goes on using: 8 bytes for each instruction. It must not change any
   * more. */
  [[nodiscard]] expected<bpf_program, bpf_problem> verify(span<const std::byte> code RELOCO_LIFETIMEBOUND) noexcept {
    if (const auto e = detail::bpf::verify(code, known_, waiting_); !e) {
      return reloco::unexpected(e.error());
    }
    return bpf_program(code);
  }

private:
  array<std::uint16_t, Most> known_{};
  array<std::uint32_t, Most> waiting_{};
};

/** @brief What a program runs in. Reusable, for one program at a time. @p Depth: how deep its own functions may call
 * each other, including the first; each has 512 bytes of stack. */
template <std::size_t Depth = 8> class bpf_machine {
  static_assert(Depth >= 1 && Depth <= 64, "bpf: there is at least one function");

public:
  /**
   * @brief Runs @p program for at most @p most instructions, and gives what it returned. The stack is empty (0) at the
   * beginning.
   */
  [[nodiscard]] result<std::uint64_t> run(const bpf_program &program, span<const bpf_region> memory, std::uint64_t most,
                                          const bpf_calls &calls) noexcept {
    return program.run(memory, most, calls, {registers_, stack_, frames_});
  }
  /** @brief The same for a program that calls no functions of yours. */
  [[nodiscard]] result<std::uint64_t> run(const bpf_program &program, span<const bpf_region> memory,
                                          std::uint64_t most) noexcept {
    const auto none = [](std::uint32_t, const bpf_arguments &, const bpf_memory &) noexcept -> result<std::uint64_t> {
      return reloco::unexpected(error::not_found);
    };
    return run(program, memory, most, none);
  }

private:
  detail::bpf::registers registers_{};
  array<std::byte, Depth * detail::bpf::frame_size> stack_{};
  array<detail::bpf::frame, Depth> frames_{};
};

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "bpf.ipp"
#endif

} // namespace reloco
