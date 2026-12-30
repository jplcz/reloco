// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file flash_access.hpp
 * @brief What `flash_store.hpp` and `flash_log.hpp` have in common: whole units, pieces, and the geometry. */

#include "../array.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../int_ops.hpp"
#include "../lifetime.hpp"
#include "../span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco {

/** @brief How a flash memory is divided. */
struct flash_geometry {
  std::size_t sector_size{0};  ///< The bytes that are erased together.
  std::size_t sector_count{0}; ///< 2 at least. The store uses all of them.
  std::size_t program_size{1}; ///< The bytes that are programmed together; `program` gets multiples of it.
  std::byte erased{0xFF};      ///< What erased memory reads as.
};

namespace detail {

/** @brief A flash memory with the four functions that `flash_store.hpp` shows. */
template <typename Flash> class flash_access {
public:
  static constexpr std::size_t max_program_size = 32;

protected:
  /** @brief Programs a stream of bytes in whole units, each once. */
  class RELOCO_POINTER writer {
  public:
    writer(flash_access &flash RELOCO_LIFETIMEBOUND, std::size_t at) noexcept : flash_(flash), at_(at) {}

    [[nodiscard]] result<void> put(span<const std::byte> data) noexcept {
      while (!data.empty()) {
        const std::size_t n = std::min(data.size(), unit_.size() - size_);
        unit_.as_span().subspan(size_, n).copy_from(data.first(n));
        size_ += n;
        data = data.subspan(n);
        if (size_ == unit_.size()) {
          if (auto r = flush(); !r) {
            return r;
          }
        }
      }
      return {};
    }
    [[nodiscard]] result<void> copy(std::size_t from, std::size_t size) noexcept {
      array<std::byte, max_program_size> part{};
      for (std::size_t done = 0; done < size;) {
        const span<std::byte> piece = part.as_span().first(std::min(size - done, part.size()));
        if (auto r = flash_.flash_.read(from + done, piece); !r) {
          return r;
        }
        if (auto r = put(piece); !r) {
          return r;
        }
        done += piece.size();
      }
      return {};
    }
    /** @brief Fills the last unit up. */
    [[nodiscard]] result<void> finish() noexcept {
      while (size_ % flash_.shape_.program_size != 0) {
        unit_[size_] = flash_.shape_.erased;
        ++size_;
      }
      return size_ == 0 ? result<void>() : flush();
    }

  private:
    [[nodiscard]] result<void> flush() noexcept {
      auto r = flash_.flash_.program(at_, span<const std::byte>(unit_.as_span()).first(size_));
      at_ += size_;
      size_ = 0;
      return r;
    }

    flash_access &flash_;
    std::size_t at_;
    std::size_t size_{0};
    array<std::byte, max_program_size> unit_{}; // a multiple of any program size
  };

  explicit flash_access(Flash flash) noexcept : flash_(std::move(flash)), shape_(flash_.geometry()) {}

  /** @brief Whether there are such memories. */
  [[nodiscard]] bool is_possible() const noexcept {
    const std::size_t unit = shape_.program_size;
    return unit != 0 && unit <= max_program_size && (unit & (unit - 1U)) == 0 && shape_.sector_count >= 2 &&
           shape_.sector_size % unit == 0;
  }
  [[nodiscard]] std::size_t padded(std::size_t size) const noexcept {
    return next_multiple_of<std::size_t>(size, shape_.program_size);
  }

  static void store_u32(span<std::byte> out, std::uint32_t v) noexcept {
    for (std::size_t i = 0; i < 4; ++i) {
      out[i] = static_cast<std::byte>(v >> (8U * i) & 0xFFU);
    }
  }
  [[nodiscard]] static std::uint32_t load_u32(span<const std::byte> in) noexcept {
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < 4; ++i) {
      v |= std::to_integer<std::uint32_t>(in[i]) << (8U * i);
    }
    return v;
  }

  /** @brief Reads; false if the memory says that this is damaged. */
  [[nodiscard]] result<bool> read(std::size_t at, span<std::byte> out) noexcept {
    if (auto r = flash_.read(at, out); !r) {
      if (r.error() == error::bad_message) {
        return false;
      }
      return reloco::unexpected(r.error());
    }
    return true;
  }
  /** @brief Calls @p f(bytes) for pieces of the memory while it returns true; whether it always did, and all of it
   * could be read. */
  template <typename F> [[nodiscard]] result<bool> each_piece(std::size_t at, std::size_t size, F &&f) noexcept {
    array<std::byte, 32> part{};
    while (size != 0) {
      const span<std::byte> piece = part.as_span().first(std::min(size, part.size()));
      const auto good = read(at, piece);
      if (!good || !*good) {
        return good;
      }
      if (!f(span<const std::byte>(piece))) {
        return false;
      }
      at += piece.size();
      size -= piece.size();
    }
    return true;
  }
  [[nodiscard]] result<bool> equals(std::size_t at, span<const std::byte> wanted) noexcept {
    return each_piece(at, wanted.size(), [&wanted](span<const std::byte> piece) noexcept {
      const bool same = std::equal(piece.begin(), piece.end(), wanted.begin());
      wanted = wanted.subspan(piece.size());
      return same;
    });
  }
  [[nodiscard]] result<bool> is_blank(std::size_t at, std::size_t size) noexcept {
    return each_piece(at, size, [erased = shape_.erased](span<const std::byte> piece) noexcept {
      return std::all_of(piece.begin(), piece.end(), [erased](std::byte b) noexcept { return b == erased; });
    });
  }

  Flash flash_;
  flash_geometry shape_;
};

} // namespace detail
} // namespace reloco
