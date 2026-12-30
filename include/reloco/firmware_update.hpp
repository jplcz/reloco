// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file firmware_update.hpp
 * @brief Two places for a program in flash memory: a new version goes into the one that is not running, starts on
 * trial, and the old one comes back if the new one does not say that it works.
 *
 * @code
 * reloco::firmware_layout layout;          // the same in the boot loader and in the program
 * layout.first_sector = {4, 132};
 * layout.sectors = 128;                    // in each slot
 * layout.image_offset = 512;               // where the program begins in it: before that is the header
 * layout.product = 0x1234;
 *
 * // the boot loader
 * reloco::ed25519_verifier maker(built_in_key);
 * reloco::firmware_slots slots(my_flash(...), layout, maker);
 * auto image = slots.choose(work);         // checks signature and content; counts a trial
 * if (image) jump_to(flash_base + image->at);
 *
 * // the program
 * (void)slots.confirm(running);            // once it has shown that it works: from then on it stays
 *
 * auto from = slots.begin(running, header);     // result: how many bytes are already there, after an interruption
 * while (...) (void)slots.write(piece);         // the image from there on, in pieces of any size
 * (void)slots.finish(work);                     // checks it; it runs from the next start on
 * @endcode
 *
 * What is sent is a header of 112 bytes and the image. On the machine that builds it, `make_firmware_header` signs the
 * product, the version, and the size and SHA-256 of the image; `begin` checks this before it erases anything.
 *
 * - A loss of power at any moment leaves a program that starts. A download goes on after it, or after a restart, at the
 *   last sector that was finished: call `begin` with the same header again.
 * - A new image starts at most `max_trials` times without `confirm`; then the other one is chosen again, and `begin`
 *   refuses that header with `permission_denied` (`forget` allows it again). Confirm late, when the program has reached
 *   its server for example, and have a watchdog reset it if it hangs.
 * - Only a higher version than the running one is taken, and only once that is confirmed: before that, the other slot
 * has the one to go back to.
 * - A slot that was written as a whole when the device was made (header, zeros or anything up to `image_offset`, image,
 *   and the rest erased) is started like a new one.
 * - Both slots have the same layout, but not the same address: the program must run from either (position-independent,
 *   or with memory that can be mapped or swapped), or be sent as built for the slot that is free (`other(running)`).
 *
 * `Flash` is that of `flash_store.hpp`; the two can share one memory, in different sectors. `Verifier` is one of
 * `signature.hpp`, which says what crypto library to choose: **the code that reloco uses without one is not meant for
 * security**, and neither is an update that relies on it. The signature is worth what protects the flash and the boot
 * loader: who can write to them needs no update. Not for several threads at once.
 */

#include "array.hpp"
#include "crc.hpp"
#include "detail/assert.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "flash_store.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco {

/** @brief Where the two slots are; the same for the boot loader and every version of the program. */
struct firmware_layout {
  array<std::size_t, 2> first_sector{}; ///< Of each slot.
  std::size_t sectors{0};               ///< In each slot; the last of them have reloco's marks.
  std::size_t image_offset{512};        ///< In the slot: a multiple of 32, from 128 to the size of a sector.
  std::uint32_t product{0};             ///< Images for anything else are refused.
  std::uint32_t max_trials{3};          ///< 1 to 8.
};

/** @brief What a header says about its image. */
struct firmware_info {
  std::uint32_t product{0};
  std::uint32_t version{0}; ///< Higher is newer.
  std::uint32_t size{0};    ///< Of the image, in bytes.
  sha256_digest digest{};   ///< Of the image.

  friend bool operator==(const firmware_info &a, const firmware_info &b) noexcept {
    return a.product == b.product && a.version == b.version && a.size == b.size && a.digest == b.digest;
  }
  friend bool operator!=(const firmware_info &a, const firmware_info &b) noexcept { return !(a == b); }
};

/** @brief "RFW1", product, version and size, lowest byte first, the digest, and the signature of all that. */
using firmware_header = array<std::byte, 112>;

namespace detail {
inline constexpr std::size_t firmware_signed_size = 48;
inline constexpr std::uint32_t firmware_magic = 0x31574652;

inline void put_le32(span<std::byte> out, std::uint32_t v) noexcept {
  for (std::size_t i = 0; i < 4; ++i) {
    out[i] = static_cast<std::byte>(v >> (8U * i) & 0xFFU);
  }
}
[[nodiscard]] inline std::uint32_t get_le32(span<const std::byte> in) noexcept {
  std::uint32_t v = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    v |= std::to_integer<std::uint32_t>(in[i]) << (8U * i);
  }
  return v;
}
} // namespace detail

/** @brief The header for an image, signed by @p signer, such as an `ed25519_signer`. For the machine that builds it. */
template <typename Signer>
[[nodiscard]] result<firmware_header> make_firmware_header(const firmware_info &info, Signer &signer) noexcept {
  firmware_header out{};
  const span<std::byte> bytes = out.as_span();
  detail::put_le32(bytes, detail::firmware_magic);
  detail::put_le32(bytes.subspan(4), info.product);
  detail::put_le32(bytes.subspan(8), info.version);
  detail::put_le32(bytes.subspan(12), info.size);
  bytes.subspan(16, 32).copy_from(info.digest.as_span());
  const auto signature = signer.sign(bytes.first(detail::firmware_signed_size));
  if (!signature) {
    return reloco::unexpected(signature.error());
  }
  bytes.subspan(detail::firmware_signed_size).copy_from(signature->as_span());
  return out;
}

/** @brief What @p header says, before anybody checked it: `bad_message` if it is none. */
[[nodiscard]] inline result<firmware_info> read_firmware_header(const firmware_header &header) noexcept {
  const span<const std::byte> bytes = header.as_span();
  firmware_info out;
  out.product = detail::get_le32(bytes.subspan(4));
  out.version = detail::get_le32(bytes.subspan(8));
  out.size = detail::get_le32(bytes.subspan(12));
  out.digest.as_span().copy_from(bytes.subspan(16, 32));
  if (detail::get_le32(bytes) != detail::firmware_magic || out.size == 0) {
    return reloco::unexpected(error::bad_message);
  }
  return out;
}

/** @brief An image to start. */
struct firmware_image {
  std::size_t slot{0}; ///< 0 or 1.
  std::size_t at{0};   ///< Where it begins in the flash.
  firmware_info info{};
  bool confirmed{false}; ///< If not, this start was counted as a trial.
};

/** @brief The two slots; see the file comment. */
template <typename Flash, typename Verifier> class RELOCO_POINTER firmware_slots {
public:
  firmware_slots(Flash flash, const firmware_layout &layout, Verifier &verifier RELOCO_LIFETIMEBOUND) noexcept
      : flash_(std::move(flash)), verifier_(verifier), shape_(flash_.geometry()), layout_(layout) {}

  /** @brief The slot that is not @p slot. */
  [[nodiscard]] static constexpr std::size_t other(std::size_t slot) noexcept { return slot == 0 ? 1U : 0U; }

  /** @brief The largest image that fits; 0 if the layout and the flash do not go together. */
  [[nodiscard]] std::size_t capacity() const noexcept {
    const std::size_t unit = shape_.program_size;
    if (unit == 0 || unit > block || (unit & (unit - 1U)) != 0 || shape_.sector_size % block != 0 ||
        layout_.image_offset % block != 0 || layout_.image_offset < sizeof(firmware_header) ||
        layout_.image_offset > shape_.sector_size || layout_.max_trials == 0 || layout_.max_trials > trial_marks ||
        layout_.sectors > shape_.sector_count) {
      return 0;
    }
    for (const std::size_t first : layout_.first_sector) {
      if (first > shape_.sector_count - layout_.sectors) {
        return 0;
      }
    }
    const std::size_t low = std::min(layout_.first_sector[0], layout_.first_sector[1]);
    const std::size_t high = std::max(layout_.first_sector[0], layout_.first_sector[1]);
    const std::size_t data = data_sectors();
    return high - low < layout_.sectors || data == 0 ? 0 : data * shape_.sector_size - layout_.image_offset;
  }

  // ---- for the boot loader ----

  /**
   * @brief The image to start: the newest that is whole, signed, and either confirmed or not yet tried too often. If
   * only such remain that were, the newest of these, rather than none. `not_found` if there is none at all.
   *
   * Reads both images, unless the first is good, through @p work, of any size: the larger, the faster.
   */
  [[nodiscard]] result<firmware_image> choose(span<std::byte> work) noexcept {
    if (capacity() == 0 || work.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    array<firmware_image, 2> found{};
    array<int, 2> rank{}; // 0: not to be started; 1: was tried too often; 2: good
    for (std::size_t slot = 0; slot < 2; ++slot) {
      const auto state = look(slot);
      if (!state) {
        return reloco::unexpected(state.error());
      }
      if (state->valid && state->whole) {
        found[slot] = {slot, image_at(slot), state->info, state->confirmed};
        rank[slot] = state->confirmed || state->trials < layout_.max_trials ? 2 : 1;
      }
    }
    for (int round = 0; round < 2; ++round) {
      const std::size_t slot =
          rank[1] > rank[0] || (rank[1] == rank[0] && found[1].info.version > found[0].info.version) ? 1U : 0U;
      if (rank[slot] == 0) {
        break;
      }
      const auto good = content_is(slot, found[slot].info, work);
      if (!good) {
        return reloco::unexpected(good.error());
      }
      if (!*good) {
        rank[slot] = 0;
        continue;
      }
      if (!found[slot].confirmed) {
        const auto tag = tag_of(slot);
        if (!tag) {
          return reloco::unexpected(tag.error());
        }
        if (auto r = set_one_of(slot, trial_mark, trial_marks, *tag); !r && r.error() != error::no_space) {
          return reloco::unexpected(r.error()); // starting it would not count
        }
      }
      return found[slot];
    }
    return reloco::unexpected(error::not_found);
  }

  // ---- for the program ----

  /** @brief What is in @p slot, if its header is good: this does not read the image. `not_found` if not. */
  [[nodiscard]] result<firmware_image> info(std::size_t slot) noexcept {
    if (capacity() == 0 || slot > 1) {
      return reloco::unexpected(error::invalid_argument);
    }
    const auto state = look(slot);
    if (!state) {
      return reloco::unexpected(state.error());
    }
    if (!state->valid) {
      return reloco::unexpected(error::not_found);
    }
    return firmware_image{slot, image_at(slot), state->info, state->confirmed};
  }

  /** @brief Says that the program in @p running works. Nothing happens if it was said before. */
  [[nodiscard]] result<void> confirm(std::size_t running) noexcept {
    const auto image = info(running);
    if (!image) {
      return reloco::unexpected(image.error());
    }
    if (image->confirmed) {
      return {};
    }
    const auto tag = tag_of(running);
    return tag ? set_one_of(running, confirmed_mark, copies, *tag) : reloco::unexpected(tag.error());
  }

  /**
   * @brief Prepares the slot that is not @p running for the image of @p header. How many of its bytes are already
   * there: `write` goes on after them; if that is all of them, only `finish` is missing.
   *
   * `security_violation` for a wrong signature, `invalid_argument` for another product, `file_too_large`,
   * `already_exists` for the running version, `permission_denied` for an older one or one that failed its trials,
   * `invalid_state` if the running one is not confirmed.
   */
  [[nodiscard]] result<std::size_t> begin(std::size_t running, const firmware_header &header) noexcept {
    writing_ = false;
    if (capacity() == 0 || running > 1) {
      return reloco::unexpected(error::invalid_argument);
    }
    const auto wanted = read_firmware_header(header);
    if (!wanted) {
      return reloco::unexpected(wanted.error());
    }
    if (!is_signed(header)) {
      return reloco::unexpected(error::security_violation);
    }
    if (wanted->product != layout_.product) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (wanted->size > capacity()) {
      return reloco::unexpected(error::file_too_large);
    }
    const auto now = look(running);
    if (!now) {
      return reloco::unexpected(now.error());
    }
    if (now->valid) { // if not, the program came there in some other way
      if (wanted->version <= now->info.version) {
        return reloco::unexpected(wanted->version == now->info.version ? error::already_exists
                                                                       : error::permission_denied);
      }
      if (!now->confirmed) {
        return reloco::unexpected(error::invalid_state);
      }
    }
    slot_ = other(running);
    size_ = wanted->size;
    digest_ = wanted->digest;
    tag_ = crc32::compute(header.as_span());
    const auto there = progress(header);
    if (!there) {
      return reloco::unexpected(there.error());
    }
    at_ = *there;
    if (at_ == 0) {
      if (auto r = start_anew(header); !r) {
        return reloco::unexpected(r.error());
      }
      at_ = layout_.image_offset;
    }
    pending_ = 0;
    writing_ = true;
    return at_ - layout_.image_offset;
  }

  /** @brief The next bytes of the image. `message_too_large` for more than the header said. After any other error, call
   * `begin` again. */
  [[nodiscard]] result<void> write(span<const std::byte> data) noexcept {
    if (!writing_) {
      return reloco::unexpected(error::invalid_state);
    }
    if (data.size() > missing()) {
      return reloco::unexpected(error::message_too_large);
    }
    while (!data.empty()) {
      std::size_t n = 0;
      if (pending_ == 0 && data.size() >= block) {
        const std::size_t in_sector = shape_.sector_size - at_ % shape_.sector_size;
        n = std::min(data.size() - data.size() % block, in_sector);
        if (auto r = program(data.first(n)); !r) {
          return r;
        }
      } else {
        n = std::min(data.size(), block - pending_);
        block_.as_span().subspan(pending_, n).copy_from(data.first(n));
        pending_ += n;
        if (pending_ == block) {
          pending_ = 0;
          if (auto r = program({}); !r) {
            return r;
          }
        }
      }
      data = data.subspan(n);
    }
    return {};
  }

  /** @brief How many bytes `write` still needs. */
  [[nodiscard]] std::size_t missing() const noexcept {
    return writing_ ? layout_.image_offset + size_ - at_ - pending_ : 0;
  }

  /**
   * @brief Reads the image back through @p work, of any size, and has it start from the next time on.
   * `security_violation` if it is not what was signed: then it is dropped. `invalid_state` if bytes are missing.
   */
  [[nodiscard]] result<void> finish(span<std::byte> work) noexcept {
    if (work.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (!writing_ || missing() != 0) {
      return reloco::unexpected(error::invalid_state);
    }
    if (pending_ != 0) {
      block_.as_span().subspan(pending_).fill(shape_.erased);
      pending_ = 0;
      if (auto r = program({}); !r) {
        return r;
      }
    }
    writing_ = false;
    firmware_info expected;
    expected.size = size_;
    expected.digest = digest_;
    const auto good = content_is(slot_, expected, work);
    if (!good) {
      return reloco::unexpected(good.error());
    }
    if (!*good) {
      (void)flash_.erase(layout_.first_sector[slot_]);
      return reloco::unexpected(error::security_violation);
    }
    const auto before = any_of(slot_, whole_mark, copies, tag_);
    if (!before) {
      return reloco::unexpected(before.error());
    }
    return *before ? result<void>() : set_one_of(slot_, whole_mark, copies, tag_);
  }

  /** @brief Drops what is in the slot that is not @p running, or what was begun: also an image that failed. */
  [[nodiscard]] result<void> forget(std::size_t running) noexcept {
    writing_ = false;
    if (capacity() == 0 || running > 1) {
      return reloco::unexpected(error::invalid_argument);
    }
    const auto now = look(running);
    if (!now) {
      return reloco::unexpected(now.error());
    }
    if (now->valid && !now->confirmed) {
      return reloco::unexpected(error::invalid_state); // it is the one to go back to
    }
    return flash_.erase(layout_.first_sector[other(running)]);
  }

private:
  // A slot: the header, the image at image_offset, and from the first sector after the largest image on, the marks.
  // Each is 8 bytes, padded to what is programmed at once: its number, and the CRC of the number and of the header, so
  // that marks for another image, and ones half written, do not count.
  static constexpr std::size_t block = 32; // a multiple of any program size
  static constexpr std::size_t mark_size = 8;
  static constexpr std::size_t copies = 4; // a loss of power can spoil one
  static constexpr std::size_t trial_marks = 8;
  static constexpr std::size_t whole_mark = 0;
  static constexpr std::size_t confirmed_mark = whole_mark + copies;
  static constexpr std::size_t trial_mark = confirmed_mark + copies;
  static constexpr std::size_t sector_mark = trial_mark + trial_marks; // one for each sector that is finished
  using mark_bytes = array<std::byte, block>;

  enum class mark : std::uint8_t { blank, set, spoiled };

  struct slot_state {
    firmware_info info{};
    bool valid{false}; // the header
    bool whole{false};
    bool confirmed{false};
    std::uint32_t trials{0};
  };

  // ---- places ----

  [[nodiscard]] std::size_t mark_step() const noexcept { return std::max(mark_size, shape_.program_size); }
  /** @brief How many sectors of a slot are not for marks. */
  [[nodiscard]] std::size_t data_sectors() const noexcept {
    for (std::size_t marks = 1; marks < layout_.sectors; ++marks) {
      const std::size_t data = layout_.sectors - marks;
      if (saturating_product(marks, shape_.sector_size / mark_step()) >= saturating_sum(sector_mark, data)) {
        return data;
      }
    }
    return 0;
  }
  [[nodiscard]] std::size_t slot_at(std::size_t slot) const noexcept {
    return layout_.first_sector[slot] * shape_.sector_size;
  }
  [[nodiscard]] std::size_t image_at(std::size_t slot) const noexcept { return slot_at(slot) + layout_.image_offset; }
  [[nodiscard]] std::size_t mark_at(std::size_t slot, std::size_t number) const noexcept {
    return slot_at(slot) + data_sectors() * shape_.sector_size + number * mark_step();
  }

  // ---- marks ----

  static void make_mark(mark_bytes &out, std::size_t number, std::uint32_t tag) noexcept {
    const span<std::byte> bytes = out.as_span();
    detail::put_le32(bytes, static_cast<std::uint32_t>(number));
    detail::put_le32(bytes.subspan(4), tag);
    detail::put_le32(bytes.subspan(4), crc32::compute(bytes.first(mark_size)));
  }
  [[nodiscard]] result<mark> mark_of(std::size_t slot, std::size_t number, std::uint32_t tag) noexcept {
    mark_bytes found{};
    const span<std::byte> bytes = found.as_span().first(mark_step());
    if (auto r = flash_.read(mark_at(slot, number), bytes); !r) {
      return r.error() == error::bad_message ? result<mark>(mark::spoiled) : reloco::unexpected(r.error());
    }
    bool blank = true;
    for (const std::byte b : bytes) {
      blank = blank && b == shape_.erased;
    }
    if (blank) {
      return mark::blank;
    }
    mark_bytes wanted{};
    make_mark(wanted, number, tag);
    for (std::size_t i = 0; i < mark_size; ++i) {
      if (bytes[i] != wanted[i]) {
        return mark::spoiled;
      }
    }
    return mark::set;
  }
  [[nodiscard]] result<void> set_mark(std::size_t slot, std::size_t number, std::uint32_t tag) noexcept {
    mark_bytes made{};
    made.fill(shape_.erased);
    make_mark(made, number, tag);
    return flash_.program(mark_at(slot, number), span<const std::byte>(made.as_span()).first(mark_step()));
  }
  /** @brief Whether one of the @p count marks from @p first on is set. */
  [[nodiscard]] result<bool> any_of(std::size_t slot, std::size_t first, std::size_t count,
                                    std::uint32_t tag) noexcept {
    for (std::size_t i = 0; i < count; ++i) {
      const auto m = mark_of(slot, first + i, tag);
      if (!m) {
        return reloco::unexpected(m.error());
      }
      if (*m == mark::set) {
        return true;
      }
    }
    return false;
  }
  /** @brief Sets the first of these marks that is blank; `no_space` if none is. */
  [[nodiscard]] result<void> set_one_of(std::size_t slot, std::size_t first, std::size_t count,
                                        std::uint32_t tag) noexcept {
    for (std::size_t i = 0; i < count; ++i) {
      const auto m = mark_of(slot, first + i, tag);
      if (!m) {
        return reloco::unexpected(m.error());
      }
      if (*m == mark::blank) {
        return set_mark(slot, first + i, tag);
      }
    }
    return reloco::unexpected(error::no_space);
  }

  // ---- reading ----

  /** @brief The header of @p slot; zeros if its memory is damaged. */
  [[nodiscard]] result<firmware_header> header_of(std::size_t slot) noexcept {
    firmware_header out{};
    if (auto r = flash_.read(slot_at(slot), out.as_span()); !r) {
      if (r.error() != error::bad_message) {
        return reloco::unexpected(r.error());
      }
      out = {};
    }
    return out;
  }
  [[nodiscard]] result<std::uint32_t> tag_of(std::size_t slot) noexcept {
    const auto header = header_of(slot);
    if (!header) {
      return reloco::unexpected(header.error());
    }
    return crc32::compute(header->as_span());
  }
  [[nodiscard]] bool is_signed(const firmware_header &header) noexcept {
    array<std::byte, sizeof(firmware_header) - detail::firmware_signed_size> signature{};
    signature.as_span().copy_from(header.as_span().subspan(detail::firmware_signed_size));
    return verifier_.verify(header.as_span().first(detail::firmware_signed_size), signature).has_value();
  }
  [[nodiscard]] result<slot_state> look(std::size_t slot) noexcept {
    const auto header = header_of(slot);
    if (!header) {
      return reloco::unexpected(header.error());
    }
    slot_state out;
    const auto info = read_firmware_header(*header);
    if (!info || info->product != layout_.product || info->size > capacity() || !is_signed(*header)) {
      return out;
    }
    out.valid = true;
    out.info = *info;
    const std::uint32_t tag = crc32::compute(header->as_span());
    const auto whole = any_of(slot, whole_mark, copies, tag);
    const auto confirmed = any_of(slot, confirmed_mark, copies, tag);
    const auto begun = download_begun(slot, tag);
    if (!whole || !confirmed || !begun) {
      return reloco::unexpected(!whole ? whole.error() : !confirmed ? confirmed.error() : begun.error());
    }
    out.whole = *whole || !*begun; // without any mark, it was not downloaded
    out.confirmed = *confirmed;
    for (std::size_t i = 0; i < trial_marks; ++i) {
      const auto m = mark_of(slot, trial_mark + i, tag);
      if (!m) {
        return reloco::unexpected(m.error());
      }
      out.trials += *m == mark::blank ? 0U : 1U; // half of one also took a start
    }
    return out;
  }
  [[nodiscard]] result<bool> download_begun(std::size_t slot, std::uint32_t tag) noexcept {
    const auto first = mark_of(slot, begun_mark(), tag);
    return first ? result<bool>(*first != mark::blank) : reloco::unexpected(first.error());
  }
  /** @brief The mark for the last sector of data is never needed as such: a download that begins sets it. */
  [[nodiscard]] std::size_t begun_mark() const noexcept { return sector_mark + data_sectors() - 1U; }

  [[nodiscard]] result<bool> content_is(std::size_t slot, const firmware_info &expected,
                                        span<std::byte> work) noexcept {
    sha256_hasher hash;
    for (std::size_t done = 0; done < expected.size;) {
      const span<std::byte> piece = work.first(std::min<std::size_t>(work.size(), expected.size - done));
      if (auto r = flash_.read(image_at(slot) + done, piece); !r) {
        return r.error() == error::bad_message ? result<bool>(false) : reloco::unexpected(r.error());
      }
      hash.update(piece);
      done += piece.size();
    }
    const auto digest = hash.finish();
    if (!digest) {
      return reloco::unexpected(digest.error());
    }
    return *digest == expected.digest;
  }

  // ---- writing ----

  /** @brief How much of the slot is written for @p header, in whole sectors, or up to the end of the image; 0 if not
   * even the first sector is. */
  [[nodiscard]] result<std::size_t> progress(const firmware_header &header) noexcept {
    const auto there = header_of(slot_);
    if (!there) {
      return reloco::unexpected(there.error());
    }
    if (*there != header) {
      return std::size_t{0};
    }
    const auto found = look(slot_);
    if (!found) {
      return reloco::unexpected(found.error());
    }
    if (found->confirmed || found->trials != 0) {
      return reloco::unexpected(error::permission_denied); // it ran here, and yet the other one runs now
    }
    const std::size_t end = layout_.image_offset + size_;
    if (found->whole) {
      return end;
    }
    for (std::size_t sector = data_sectors() - 1U; sector-- != 0;) {
      const auto m = mark_of(slot_, sector_mark + sector, tag_);
      if (!m) {
        return reloco::unexpected(m.error());
      }
      if (*m == mark::set) { // they are written in order, so all before it are finished
        return std::min((sector + 1U) * shape_.sector_size, end);
      }
    }
    return std::size_t{0};
  }
  /** @brief Erases the header first, so that the old image is not found with only a part of its marks. */
  [[nodiscard]] result<void> start_anew(const firmware_header &header) noexcept {
    const std::size_t first = layout_.first_sector[slot_];
    if (auto r = flash_.erase(first); !r) {
      return r;
    }
    for (std::size_t sector = data_sectors(); sector < layout_.sectors; ++sector) {
      if (auto r = flash_.erase(first + sector); !r) {
        return r;
      }
    }
    if (auto r = set_mark(slot_, begun_mark(), tag_); !r) {
      return r;
    }
    array<std::byte, 128> padded{};
    padded.fill(shape_.erased);
    padded.as_span().first(header.size()).copy_from(header.as_span());
    return flash_.program(slot_at(slot_), padded.as_span());
  }
  /** @brief Programs @p data, of whole blocks in one sector, at `at_`. */
  /** @brief Writes @p data, or the block that was gathered if there is none. */
  [[nodiscard]] result<void> program(span<const std::byte> data) noexcept {
    const std::size_t size = data.empty() ? block : data.size();
    const std::size_t sector = at_ / shape_.sector_size;
    const std::size_t begin = at_ % shape_.sector_size;
    writing_ = false; // until all went well
    if (begin == 0) {
      if (auto r = flash_.erase(layout_.first_sector[slot_] + sector); !r) {
        return r;
      }
    }
    if (auto r = flash_.program(slot_at(slot_) + at_, data.empty() ? span<const std::byte>(block_.as_span()) : data);
        !r) {
      return r;
    }
    // The end of the image may be padded; missing() counts what was asked for.
    at_ = std::min(at_ + size, layout_.image_offset + size_);
    if (begin + size == shape_.sector_size && saturating_sum(sector, 1U) < data_sectors()) {
      const auto m = mark_of(slot_, sector_mark + sector, tag_);
      if (!m) {
        return reloco::unexpected(m.error());
      }
      if (*m == mark::blank) { // a spoiled one stays: then a later one counts
        if (auto r = set_mark(slot_, sector_mark + sector, tag_); !r) {
          return r;
        }
      }
    }
    writing_ = true;
    return {};
  }

  Flash flash_;
  Verifier &verifier_;
  flash_geometry shape_;
  firmware_layout layout_;

  // of begin, write and finish
  std::size_t slot_{0};
  std::size_t at_{0}; // in the slot
  std::uint32_t size_{0};
  std::uint32_t tag_{0};
  sha256_digest digest_{};
  std::size_t pending_{0}; // in block_
  array<std::byte, block> block_{};
  bool writing_{false};
};

} // namespace reloco
