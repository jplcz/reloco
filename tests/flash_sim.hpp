// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file flash_sim.hpp
 * @brief Flash memory for the tests and fuzzer of flash_store.hpp. The power can go at any step, in the middle of
 * programming a unit or of erasing a sector.
 */

#include "test_cell.hpp"

#include <reloco/flash_store.hpp>
#include <reloco/int_ops.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/value_ref.hpp>

#include <cstdint>
#include <random>
#include <vector>

/** @brief The memory, which outlasts the power. */
struct flash_sim {
  flash_sim(reloco::flash_geometry geometry, unsigned seed)
      : shape(geometry), bytes(shape.sector_size * shape.sector_count), programmed(bytes.size() / shape.program_size),
        erases(shape.sector_count), random(seed) {
    for (std::byte &b : bytes) { // what was there before
      b = static_cast<std::byte>(random());
    }
    programmed.assign(programmed.size(), true);
  }

  reloco::flash_geometry shape;
  std::vector<std::byte> bytes;
  std::vector<bool> programmed; ///< Each unit, since it was erased.
  std::vector<std::size_t> erases;
  std::mt19937 random;
  std::size_t steps_left{~std::size_t{0}}; ///< Until the power goes: units programmed and sectors erased.
  bool off{false};
  bool ecc{false};          ///< A unit that was being programmed cannot be read.
  std::vector<bool> broken; ///< Those units, if ecc is set.
  std::size_t mistakes{0};  ///< Units programmed twice, and offsets that are not allowed.
};

/** @brief The memory as the test and the driver share it. */
using flash_memory = test_cell<flash_sim>;

/** @brief The driver. */
class RELOCO_POINTER flash_sim_driver {
public:
  explicit flash_sim_driver(const flash_memory &memory RELOCO_LIFETIMEBOUND) noexcept : memory_(memory) {}

  [[nodiscard]] reloco::flash_geometry geometry() const noexcept { return (*memory_)->shape; }

  [[nodiscard]] reloco::result<void> read(std::size_t at, reloco::span<std::byte> out) noexcept {
    RELOCO_UNSAFE("the bounds were checked, or are those of the memory itself") {
      flash_sim &m = **memory_;
      if (m.off) {
        return reloco::unexpected(reloco::error::io_error);
      }
      if (at > m.bytes.size() || out.size() > m.bytes.size() - at) {
        ++m.mistakes;
        return reloco::unexpected(reloco::error::out_of_bounds);
      }
      for (std::size_t i = 0; i < out.size(); ++i) {
        if (!m.broken.empty() && m.broken[(at + i) / m.shape.program_size]) {
          return reloco::unexpected(reloco::error::bad_message);
        }
        out[i] = m.bytes[at + i];
      }
      return {};
    }
  }

  [[nodiscard]] reloco::result<void> program(std::size_t at, reloco::span<const std::byte> data) noexcept {
    RELOCO_UNSAFE("the bounds were checked, or are those of the memory itself") {
      flash_sim &m = **memory_;
      const std::size_t unit = m.shape.program_size;
      if (at % unit != 0 || data.empty() || data.size() % unit != 0 ||
          reloco::saturating_sum(at, data.size()) > m.bytes.size()) {
        ++m.mistakes;
        return reloco::unexpected(reloco::error::invalid_argument);
      }
      for (std::size_t i = 0; i < data.size(); i += unit) {
        if (m.off) {
          return reloco::unexpected(reloco::error::io_error);
        }
        const std::size_t index = (at + i) / unit;
        m.mistakes += m.programmed[index] ? 1U : 0U;
        const bool cut = step();
        if (cut && m.ecc) {
          m.broken.resize(m.programmed.size());
          m.broken[index] = true;
        }
        m.programmed[index] = !cut || m.ecc; // or if anything changes: if not, nobody can tell that it was tried
        for (std::size_t b = 0; b < unit; ++b) {
          std::byte change = m.shape.erased ^ data[i + b];
          if (cut) {
            change &= static_cast<std::byte>(m.random());
          }
          m.bytes[at + i + b] ^= change;
          m.programmed[index] = m.programmed[index] || change != std::byte{0};
        }
      }
      return m.off ? reloco::result<void>(reloco::unexpected(reloco::error::io_error)) : reloco::result<void>();
    }
  }

  [[nodiscard]] reloco::result<void> erase(std::size_t sector) noexcept {
    RELOCO_UNSAFE("the bounds were checked, or are those of the memory itself") {
      flash_sim &m = **memory_;
      if (m.off) {
        return reloco::unexpected(reloco::error::io_error);
      }
      if (sector >= m.shape.sector_count) {
        ++m.mistakes;
        return reloco::unexpected(reloco::error::out_of_bounds);
      }
      ++m.erases[sector];
      const bool cut = step();
      const unsigned part = cut ? static_cast<unsigned>(m.random() % 4U) : 0U; // of the bytes, how many are left
      const std::size_t begin = reloco::saturating_product(sector, m.shape.sector_size);
      for (std::size_t i = begin; i - begin < m.shape.sector_size; ++i) {
        if (!cut || m.random() % 4U >= part) {
          m.bytes[i] = m.shape.erased;
        }
        const std::size_t index = i / m.shape.program_size;
        m.programmed[index] = cut;
        if (!cut && !m.broken.empty()) {
          m.broken[index] = false;
        }
      }
      return cut ? reloco::result<void>(reloco::unexpected(reloco::error::io_error)) : reloco::result<void>();
    }
  }

private:
  /** @brief Whether the power goes in this step. */
  bool step() noexcept {
    if ((*memory_)->steps_left == 0) {
      (*memory_)->off = true;
      return true;
    }
    --(*memory_)->steps_left;
    return false;
  }

  reloco::value_ref<const flash_memory> memory_;
};
