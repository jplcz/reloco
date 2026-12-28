// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file hint.hpp
 * @brief `hint::spin_loop()`, matching Rust's `std::hint::spin_loop()`: a
 * hardware hint that the calling thread is in a busy-wait spin loop.
 *
 * Emits the target architecture's dedicated spin-wait instruction where
 * one exists -- x86/x86-64 `pause`, AArch64/AArch32 `yield`, POWER
 * `or 27,27,27` -- which lets a hyperthreaded/SMT sibling core run and
 * reduces the memory-order mis-speculation penalty this core otherwise
 * pays on every loop iteration spinning on a value another core is about
 * to write, without actually yielding the CPU back to the scheduler
 * (unlike `this_thread::yield()`/a full `park()`). On an architecture
 * with no such instruction, falls back to a plain compiler-only fence
 * (`std::atomic_signal_fence`) that at least stops the loop from being
 * folded away entirely -- functionally a no-op otherwise.
 *
 * Pure architecture dispatch on top of `<atomic>` (for the portable
 * fallback) plus a couple of intrinsic/inline-asm forms -- no OS
 * dependency at all, so this header (and anything built on it) remains
 * usable in a freestanding/bare-kernel build. A hand-rolled spinlock (or
 * any other busy-wait loop retrying a `compare_exchange`/polling a flag
 * before falling back to `futex_wait`/`park()`) should call this once per
 * spin iteration, exactly like Rust's own spinlock-style crates
 * (`spin`, `crossbeam-utils`) call `std::hint::spin_loop()`.
 */

#include "lifetime.hpp"

#include <atomic>

#if defined(RELOCO_MODEL_CHECK)
#include "detail/model/engine.hpp"
#endif

#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
#include <intrin.h>
#endif

namespace reloco {
namespace hint {

/**
 * @brief Hints to the CPU that the calling thread is spinning in a
 * busy-wait loop, matching Rust's `std::hint::spin_loop()`. See the
 * file-level documentation above.
 */
inline void spin_loop() noexcept {
#if defined(RELOCO_MODEL_CHECK)
  model::detail::with_engine([](model::detail::engine &e) { e.yield(); },
                             [] {
                               std::this_thread::yield(); // std-interop-ok: a modelled program is hosted
                             });

#elif defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
  _mm_pause();

#elif defined(__i386__) || defined(__x86_64__)
  RELOCO_UNSAFE("a CPU spin-wait hint: it changes no register or memory the program sees") {
    __asm__ __volatile__("pause" ::: "memory");
  }

#elif defined(_MSC_VER) && (defined(_M_ARM) || defined(_M_ARM64))
  __yield();

#elif defined(__arm__) || defined(__aarch64__)
  RELOCO_UNSAFE("a CPU spin-wait hint: it changes no register or memory the program sees") {
    __asm__ __volatile__("yield" ::: "memory");
  }

#elif defined(__riscv)
  // RISC-V Zihintpause extension.
  // We emit the exact opcode (0x0100000F) rather than the "pause" mnemonic.
  // This guarantees compilation succeeds even on older toolchains or when the
  // '-mzihintpause' flag is omitted. On older silicon, this safely executes
  // as a harmless 'fence' (NOP) instruction.
  RELOCO_UNSAFE("a CPU spin-wait hint: it changes no register or memory the program sees") {
    __asm__ __volatile__(".word 0x0100000F" ::: "memory");
  }

#elif defined(__powerpc__) || defined(__ppc__) || defined(__PPC__)
  // PowerPC 'yield' instruction
  RELOCO_UNSAFE("a CPU spin-wait hint: it changes no register or memory the program sees") {
    __asm__ __volatile__("or 27,27,27" ::: "memory");
  }

#elif defined(__mips__)
  // MIPS32r2+ 'pause' instruction
  RELOCO_UNSAFE("a CPU spin-wait hint: it changes no register or memory the program sees") {
    __asm__ __volatile__("pause" ::: "memory");
  }

#elif defined(__sparc__)
  // SPARC V9 CPU yield (reads Condition Code Register into %g0)
  RELOCO_UNSAFE("a CPU spin-wait hint: it changes no register or memory the program sees") {
    __asm__ __volatile__("rd %%ccr, %%g0" ::: "memory");
  }

#elif defined(__loongarch__) || defined(__s390x__) || defined(__wasm__)
  // Architectures without a dedicated hardware spin-wait instruction.
  // We rely on the fallback compiler fence.
  RELOCO_UNSAFE("an empty statement: it only keeps the compiler from moving memory accesses across it") {
    __asm__ __volatile__("" ::"memory");
  }

#else
  // Fallback for all unknown/legacy architectures:
  // A compiler-only fence guarantees the loop isn't aggressively optimized away
  // by Clang/GCC, acting as a strict memory barrier.
  RELOCO_UNSAFE("an empty statement: it only keeps the compiler from moving memory accesses across it") {
    __asm__ __volatile__("" ::"memory");
  }

#endif
}

} // namespace hint
} // namespace reloco
