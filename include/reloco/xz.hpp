// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file xz.hpp
 * @brief Decompresses .xz and .lzma files, in memory the caller provides: no allocation, and little stack.
 *
 * @code
 * static reloco::lzma_workspace work;                      // about 28 KiB: not on the stack
 * auto size = reloco::xz_uncompressed_size(in);            // what the end of the file says
 * auto r = reloco::xz_decompress(in, out, work);           // result<xz_result>: {consumed, produced}
 * @endcode
 *
 * - All of the output has to fit in `out`, as matches refer to it: no further memory is needed, whatever the size of
 *   the dictionary.
 * - Checksums are checked: CRC-32, CRC-64 and SHA-256. The filters for machine code are there (x86, ARM, Thumb, ARM64,
 *   PowerPC, SPARC, RISC-V), and that for differences.
 * - Files that are joined are decompressed one after the other, by further calls. Between them there may be zeros, a
 *   multiple of 4.
 * - Damaged input gives `bad_message`, never anything outside of the output. What a file says about its size is not to
 *   be trusted, any more than the file.
 */

#include "array.hpp"
#include "crc.hpp"
#include "detail/compat.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

struct xz_result {
  std::size_t consumed{0};
  std::size_t produced{0};
};

namespace detail::lzma {

struct length_model {
  array<std::uint16_t, 2> choice{};
  array<array<std::uint16_t, 8>, 16> low{};
  array<array<std::uint16_t, 8>, 16> middle{};
  array<std::uint16_t, 256> high{};
};

class decoder;

struct properties {
  std::uint8_t literal_context{0};
  std::uint8_t literal_position{0};
  std::uint8_t position{0};
};

} // namespace detail::lzma

/** @brief The decoder's tables, provided by the caller so they stay off the stack. Reusable, by one call at a time;
 * contents don't matter. */
class lzma_workspace {
public:
  constexpr lzma_workspace() noexcept = default;

private:
  friend class detail::lzma::decoder;
  array<array<std::uint16_t, 16>, 12> is_match_{};
  array<std::uint16_t, 12> is_repeat_{};
  array<std::uint16_t, 12> is_repeat0_{};
  array<std::uint16_t, 12> is_repeat1_{};
  array<std::uint16_t, 12> is_repeat2_{};
  array<array<std::uint16_t, 16>, 12> is_repeat0_long_{};
  array<array<std::uint16_t, 64>, 4> slots_{};
  array<std::uint16_t, 128> special_{};
  array<std::uint16_t, 16> align_{};
  detail::lzma::length_model match_length_{};
  detail::lzma::length_model repeat_length_{};
  array<std::uint16_t, 0x300 * 16> literals_{};
  array<std::uint32_t, 4> repeats_{};
  std::uint32_t state_{0};
  detail::lzma::properties properties_{};
};

/**
 * @brief Decompresses the .xz file at the start of @p in into @p out. `capacity_exceeded` if it does not fit,
 * `unsupported_operation` for a filter or a checksum that is not known.
 */
[[nodiscard]] RELOCO_API result<xz_result> xz_decompress(span<const std::byte> in, span<std::byte> out,
                                                         lzma_workspace &work) noexcept;

/** @brief The size of the last .xz file in @p in, which has to end with it. */
[[nodiscard]] RELOCO_API result<std::uint64_t> xz_uncompressed_size(span<const std::byte> in) noexcept;

/** @brief Decompresses a file of the old format .lzma, which has no checksum. */
[[nodiscard]] RELOCO_API result<xz_result> lzma_decompress(span<const std::byte> in, span<std::byte> out,
                                                           lzma_workspace &work) noexcept;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "xz.ipp"
#endif

} // namespace reloco
