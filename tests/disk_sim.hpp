// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file disk_sim.hpp
 * @brief A disk for the tests and fuzzer of database.hpp. It keeps what was written in a cache until `sync`; when the
 * power goes, any of the sectors in it may be there or not.
 */

#include "test_cell.hpp"

#include <reloco/error.hpp>
#include <reloco/expected.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/optional.hpp>
#include <reloco/span.hpp>
#include <reloco/test_fault_plan.hpp>
#include <reloco/value_ref.hpp>

#include <cstdint>
#include <random>
#include <vector>

/** @brief The disk, which outlasts the power. */
struct disk_sim {
  disk_sim(std::size_t size, unsigned seed) : bytes(size), random(seed) {
    unsigned next = seed;
    for (std::byte &b : bytes) { // what was there before
      next = next * 1103515245U + 12345U;
      b = static_cast<std::byte>(next >> 16U);
    }
    kept = bytes;
  }

  static constexpr std::size_t sector = 512;

  /** @brief The power goes and comes back. */
  void power_cycle() {
    for (const std::size_t at : unsynced) {
      if (random() % 2 == 0) {
        copy_sector(at, bytes, kept);
      }
    }
    unsynced.clear();
    bytes = kept;
    off = false;
    steps_left = ~std::size_t{0};
  }
  static void copy_sector(std::size_t at, const std::vector<std::byte> &from, std::vector<std::byte> &to) {
    for (std::size_t i = at; i - at < sector; ++i) {
      to.at(i) = from.at(i);
    }
  }

  std::vector<std::byte> bytes;      ///< As they are read.
  std::vector<std::byte> kept;       ///< What is there without power.
  std::vector<std::size_t> unsynced; ///< Where they differ.
  std::mt19937 random;
  std::size_t steps_left{~std::size_t{0}}; ///< Until the power goes: sectors written and syncs.
  bool off{false};
  std::size_t mistakes{0}; ///< Offsets that are not allowed.
  std::size_t writes{0};
  std::size_t syncs{0};
};

/** @brief The disk as the test and the driver share it. */
using disk_memory = test_cell<disk_sim>;

/** @brief The driver. Each read, each written sector and each sync can be a step of a fault plan, which lets it fail.
 */
class RELOCO_POINTER disk_sim_driver {
public:
  explicit disk_sim_driver(const disk_memory &disk RELOCO_LIFETIMEBOUND) noexcept : disk_(disk) {}
  disk_sim_driver(const disk_memory &disk RELOCO_LIFETIMEBOUND,
                  const reloco::test::fault_plan &faults RELOCO_LIFETIMEBOUND) noexcept
      : disk_(disk), faults_(faults) {}

  [[nodiscard]] std::uint64_t capacity() const noexcept { return (*disk_)->bytes.size(); }

  [[nodiscard]] reloco::result<void> read(std::uint64_t at, reloco::span<std::byte> out) noexcept {
    RELOCO_UNSAFE("the bounds were checked, or are those of the disk itself") {
      disk_sim &d = **disk_;
      if (!is_good(at, out.size())) {
        return reloco::unexpected(reloco::error::io_error);
      }
      RELOCO_RETURN_IF_ERROR(ask("read of disk_sim"));
      for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = d.bytes[at + i];
      }
      return {};
    }
  }
  [[nodiscard]] reloco::result<void> write(std::uint64_t at, reloco::span<const std::byte> data) noexcept {
    RELOCO_UNSAFE("the bounds were checked, or are those of the disk itself") {
      disk_sim &d = **disk_;
      if (!is_good(at, data.size())) {
        return reloco::unexpected(reloco::error::io_error);
      }
      ++d.writes;
      for (std::size_t s = 0; s < data.size(); s += disk_sim::sector) {
        RELOCO_RETURN_IF_ERROR(ask("write of disk_sim"));
        if (!step()) {
          return reloco::unexpected(reloco::error::io_error);
        }
        for (std::size_t i = s; i < s + disk_sim::sector; ++i) {
          d.bytes[at + i] = data[i];
        }
        d.unsynced.push_back(at + s);
      }
      return {};
    }
  }
  [[nodiscard]] reloco::result<void> sync() noexcept {
    RELOCO_RETURN_IF_ERROR(ask("sync of disk_sim"));
    disk_sim &d = **disk_;
    if (d.off || !step()) {
      return reloco::unexpected(reloco::error::io_error);
    }
    ++d.syncs;
    for (const std::size_t at : d.unsynced) {
      disk_sim::copy_sector(at, d.bytes, d.kept);
    }
    d.unsynced.clear();
    return {};
  }

private:
  [[nodiscard]] bool is_good(std::uint64_t at, std::size_t size) const noexcept {
    disk_sim &d = **disk_;
    if (at % disk_sim::sector != 0 || size % disk_sim::sector != 0 || size == 0 || at > d.bytes.size() ||
        size > d.bytes.size() - at) {
      ++d.mistakes;
      return false;
    }
    return !d.off;
  }
  [[nodiscard]] reloco::result<void> ask(const char *RELOCO_STATIC_STR what) const noexcept {
    return faults_.has_value() ? faults_->step(what) : reloco::result<void>();
  }
  [[nodiscard]] bool step() const noexcept {
    disk_sim &d = **disk_;
    if (d.steps_left == 0) {
      d.off = true;
      return false;
    }
    --d.steps_left;
    return true;
  }

  reloco::value_ref<const disk_memory> disk_;
  reloco::optional<const reloco::test::fault_plan &> faults_;
};
