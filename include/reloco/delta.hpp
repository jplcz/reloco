// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file delta.hpp
 * @brief Sends only what changed between two versions of a file, such as a firmware image, and puts the new one
 * together from the old one in a fixed amount of memory.
 *
 * @code
 * auto patch = reloco::make_delta(old_image, new_image);     // result<vector<std::byte>>; where it is built
 *
 * reloco::delta_patcher patcher(work.as_span());             // on the device: any size, such as 256 bytes
 * while (...) (void)patcher.write(old, slots, piece);        // the patch, in pieces as they come
 * auto done = patcher.finish();                              // the new version is whole
 * @endcode
 *
 * - `old` is what `read(std::size_t at, span<std::byte> out)` gives, a `result<void>`: `delta_memory` for bytes in
 *   memory, or a few lines around a flash driver. The old version has to stay until the end: this is for a device with
 *   two places, not for one that overwrites the version it runs.
 * - Where the new version goes has `write(span<const std::byte>)`, also a `result<void>`: the `firmware_slots` of
 *   `firmware_update.hpp`, for example. It gets the bytes in order, each once.
 * - After an interruption, begin again with the whole patch, and tell the patcher how many bytes are `already` there:
 *   it does not write those again.
 * - The patch has CRC-32 sums of both versions. They find errors, and an old version that is not the right one
 *   (`invalid_argument`). They are no protection from an attacker: check a signature of the **new** version, as
 *   `firmware_slots::finish` does. A damaged or malicious patch gives a wrong file, `bad_message`, and nothing worse.
 *
 * Code that only moved costs few bytes, also if the addresses in it changed. Where the device has memory to unpack it,
 * compress the patch as well: what is left has many repeated bytes.
 *
 * Finding the changes takes memory: 8 to 12 bytes for each byte of the old version. Files are smaller than 4 GiB.
 */

#include "allocator.hpp"
#include "array.hpp"
#include "crc.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "vector.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief What a patch says about itself. */
struct delta_info {
  std::uint32_t old_size{0};
  std::uint32_t new_size{0};
  std::uint32_t old_crc{0}; ///< CRC-32 of the version that it needs.
  std::uint32_t new_crc{0};
};

/** @brief An old version that is in memory, also in a flash memory that can be read like it. */
class RELOCO_POINTER delta_memory {
public:
  explicit delta_memory(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept : bytes_(bytes) {}
  [[nodiscard]] result<void> read(std::size_t at, span<std::byte> out) const noexcept {
    if (at > bytes_.size() || out.size() > bytes_.size() - at) {
      return reloco::unexpected(error::out_of_bounds);
    }
    out.copy_from(bytes_.subspan(at, out.size()));
    return {};
  }

private:
  span<const std::byte> bytes_;
};

// The format. Numbers are LEB128: 7 bits in each byte, the lowest first; the others are in little endian.
//   "RLD1", size of the old version, size of the new one, CRC-32 of the old one, CRC-32 of the new one
//   and until the new version is whole:
//     how far to go in the old version from where the last part ended (zigzag: 0, -1, 1, -2, ...)
//     how many bytes to take from there, and in turn, until these are complete:
//       how many of them stay the same
//       how many change (not 0), and by how much each: new minus old
//     how many new bytes follow, twice, and these; or that and 1 more, and the one byte that they all are

/** @brief Puts a new version together from an old one and a patch; see `delta.hpp`. */
class RELOCO_POINTER delta_patcher {
public:
  /** @brief @p work, of any size but 0, is where the next bytes of the new version are gathered. The first @p already
   * bytes of it are not written. */
  explicit delta_patcher(span<std::byte> work RELOCO_LIFETIMEBOUND, std::size_t already = 0) noexcept
      : work_(work), skip_(already) {}

  /**
   * @brief Takes the next piece of the patch.
   *
   * `invalid_argument` if it is for another old version, `bad_message` if it is damaged, or what @p old and @p out
   * gave. After any error, begin again with a new patcher.
   */
  template <typename Old, typename Out>
  [[nodiscard]] result<void> write(Old &old, Out &out, span<const std::byte> patch) noexcept {
    if (state_ == state::failed || work_.empty()) {
      return reloco::unexpected(error::invalid_state);
    }
    while (!patch.empty()) {
      result<std::size_t> used = step(old, out, patch);
      if (!used) {
        state_ = state::failed;
        return reloco::unexpected(used.error());
      }
      patch = patch.subspan(*used);
    }
    return {};
  }

  /** @brief Whether the new version is whole, and what it should be. `invalid_state` if the patch is not at its end. */
  [[nodiscard]] result<void> finish() const noexcept {
    if (state_ != state::whole) {
      return reloco::unexpected(error::invalid_state);
    }
    return sum_.value() == info_.new_crc ? result<void>() : reloco::unexpected(error::bad_message);
  }

  /** @brief What the patch says, once its first bytes were there. */
  [[nodiscard]] optional<delta_info> info() const noexcept {
    return state_ < state::seek ? nullopt : optional<delta_info>(info_);
  }
  /** @brief How many bytes of the new version are made, also those that were already there. */
  [[nodiscard]] std::size_t made() const noexcept { return made_; }

private:
  enum class state : std::uint8_t {
    magic,
    old_size,
    new_size,
    sums,
    seek,
    add,
    same,
    changed,
    values,
    extra,
    fresh,
    fill,
    whole,
    failed
  };

  static constexpr array<std::byte, 4> magic{{std::byte{'R'}, std::byte{'L'}, std::byte{'D'}, std::byte{'1'}}};

  /** Uses some of @p in, and says how much. */
  template <typename Old, typename Out>
  [[nodiscard]] result<std::size_t> step(Old &old, Out &out, span<const std::byte> in) noexcept {
    switch (state_) {
    case state::magic:
      if (in[0] != magic[digits_]) {
        return reloco::unexpected(error::bad_message);
      }
      digits_ = static_cast<std::uint8_t>((digits_ + 1U) % magic.size());
      state_ = digits_ == 0 ? state::old_size : state::magic;
      return std::size_t{1};
    case state::sums:
      number_ |= std::to_integer<std::uint64_t>(in[0]) << (8U * digits_);
      if (++digits_ == 8) {
        info_.old_crc = static_cast<std::uint32_t>(number_ & 0xFFFFFFFFU);
        info_.new_crc = static_cast<std::uint32_t>(number_ >> 32U);
        clear_number();
        if (auto ok = check_old(old); !ok) {
          return reloco::unexpected(ok.error());
        }
        state_ = info_.new_size == 0 ? state::whole : state::seek;
      }
      return std::size_t{1};
    case state::values:
    case state::fresh:
      return take(old, out, in);
    case state::fill:
      if (auto ok = repeat(out, in[0]); !ok) {
        return reloco::unexpected(ok.error());
      }
      return std::size_t{1};
    case state::whole:
    case state::failed:
      return reloco::unexpected(error::bad_message); // there is more than there should be
    default:
      break;
    }
    // A number.
    number_ |= (std::to_integer<std::uint64_t>(in[0]) & 0x7FU) << (7U * digits_);
    ++digits_;
    if ((in[0] & std::byte{0x80}) != std::byte{0}) {
      return digits_ == 5 ? result<std::size_t>(reloco::unexpected(error::bad_message))
                          : result<std::size_t>(std::size_t{1});
    }
    const std::uint64_t v = number_;
    clear_number();
    if (auto ok = number(old, out, v); !ok) {
      return reloco::unexpected(ok.error());
    }
    return std::size_t{1};
  }

  /** A number was read. */
  template <typename Old, typename Out>
  [[nodiscard]] result<void> number(Old &old, Out &out, std::uint64_t v) noexcept {
    switch (state_) {
    case state::old_size:
    case state::new_size:
      if (v > 0xFFFFFFFFU || v > ~std::size_t{0}) {
        return reloco::unexpected(error::bad_message);
      }
      (state_ == state::old_size ? info_.old_size : info_.new_size) = static_cast<std::uint32_t>(v);
      state_ = state_ == state::old_size ? state::new_size : state::sums;
      return {};
    case state::seek: {
      const std::uint64_t distance = (v + 1) / 2;
      const bool back = v % 2 != 0;
      if (distance > (back ? at_ : info_.old_size - at_)) {
        return reloco::unexpected(error::bad_message);
      }
      at_ = back ? at_ - static_cast<std::size_t>(distance) : at_ + static_cast<std::size_t>(distance);
      state_ = state::add;
      return {};
    }
    case state::add:
      if (v > info_.old_size - at_ || v > missing()) {
        return reloco::unexpected(error::bad_message);
      }
      left_ = static_cast<std::size_t>(v);
      state_ = left_ == 0 ? state::extra : state::same;
      return {};
    case state::same:
      if (v > left_) {
        return reloco::unexpected(error::bad_message);
      }
      left_ -= static_cast<std::size_t>(v);
      state_ = left_ == 0 ? state::extra : state::changed;
      if (auto ok = copy(old, out, static_cast<std::size_t>(v)); !ok) {
        return ok;
      }
      return end(out);
    case state::changed:
      if (v > left_ || v == 0) {
        return reloco::unexpected(error::bad_message);
      }
      left_ -= static_cast<std::size_t>(v);
      run_ = static_cast<std::size_t>(v);
      state_ = state::values;
      return {};
    default: // extra
      if (v / 2 > missing()) {
        return reloco::unexpected(error::bad_message);
      }
      run_ = static_cast<std::size_t>(v / 2);
      state_ = run_ == 0 ? state::seek : v % 2 != 0 ? state::fill : state::fresh;
      return {};
    }
  }

  /** Bytes of the old version, unchanged. */
  template <typename Old, typename Out> [[nodiscard]] result<void> copy(Old &old, Out &out, std::size_t size) noexcept {
    while (size != 0) {
      const span<std::byte> to = room(size);
      if (auto ok = old.read(at_, to); !ok) {
        return ok;
      }
      at_ += to.size();
      size -= to.size();
      if (auto ok = gathered(out, to.size()); !ok) {
        return ok;
      }
    }
    return {};
  }
  /** Bytes from the patch: new ones, or what to add to old ones. */
  template <typename Old, typename Out>
  [[nodiscard]] result<std::size_t> take(Old &old, Out &out, span<const std::byte> in) noexcept {
    const span<std::byte> to = room(std::min(run_, in.size()));
    if (state_ == state::values) {
      if (auto ok = old.read(at_, to); !ok) {
        return reloco::unexpected(ok.error());
      }
      at_ += to.size();
      for (std::size_t i = 0; i < to.size(); ++i) {
        to[i] = static_cast<std::byte>((std::to_integer<unsigned>(to[i]) + std::to_integer<unsigned>(in[i])) & 0xFFU);
      }
    } else {
      to.copy_from(in.first(to.size()));
    }
    const std::size_t used = to.size();
    run_ -= used;
    if (run_ == 0) {
      state_ = state_ == state::fresh ? state::seek : left_ == 0 ? state::extra : state::same;
    }
    auto ok = gathered(out, used);
    if (ok) {
      ok = end(out);
    }
    return ok ? result<std::size_t>(used) : reloco::unexpected(ok.error());
  }

  template <typename Out> [[nodiscard]] result<void> repeat(Out &out, std::byte value) noexcept {
    state_ = state::seek;
    while (run_ != 0) {
      const span<std::byte> to = room(run_);
      to.fill(value);
      run_ -= to.size();
      if (auto ok = gathered(out, to.size()); !ok) {
        return ok;
      }
    }
    return end(out);
  }

  /** Where the next bytes go, up to @p size. There is always some room. */
  [[nodiscard]] span<std::byte> room(std::size_t size) const noexcept {
    return work_.subspan(pending_, std::min(size, work_.size() - pending_));
  }
  /** So many bytes were put there. */
  template <typename Out> [[nodiscard]] result<void> gathered(Out &out, std::size_t size) noexcept {
    pending_ += size;
    made_ += size;
    return pending_ == work_.size() ? flush(out) : result<void>();
  }
  /** If it is all there: the last part may leave out how many new bytes follow, which are none. */
  template <typename Out> [[nodiscard]] result<void> end(Out &out) noexcept {
    if (missing() != 0) {
      return {};
    }
    state_ = state::whole;
    return flush(out);
  }
  template <typename Out> [[nodiscard]] result<void> flush(Out &out) noexcept {
    const span<const std::byte> all = work_.first(pending_);
    pending_ = 0;
    sum_.update(all);
    const std::size_t known = std::min(skip_, all.size());
    skip_ -= known;
    return known == all.size() ? result<void>() : out.write(all.subspan(known));
  }

  template <typename Old> [[nodiscard]] result<void> check_old(Old &old) const noexcept {
    crc32 sum;
    for (std::size_t at = 0; at < info_.old_size;) {
      const span<std::byte> piece = work_.first(std::min<std::size_t>(work_.size(), info_.old_size - at));
      if (auto ok = old.read(at, piece); !ok) {
        return ok.error() == error::out_of_bounds ? reloco::unexpected(error::invalid_argument) : ok;
      }
      sum.update(piece);
      at += piece.size();
    }
    return sum.value() == info_.old_crc ? result<void>() : reloco::unexpected(error::invalid_argument);
  }

  [[nodiscard]] std::size_t missing() const noexcept { return info_.new_size - made_; }
  void clear_number() noexcept {
    number_ = 0;
    digits_ = 0;
  }

  span<std::byte> work_;
  std::size_t pending_{0}; // in work_
  std::size_t skip_{0};
  std::size_t made_{0};
  std::size_t at_{0};   // in the old version
  std::size_t left_{0}; // bytes from the old version, after those of `run_`
  std::size_t run_{0};
  std::uint64_t number_{0};
  delta_info info_{};
  crc32 sum_{};
  state state_{state::magic};
  std::uint8_t digits_{0};
};

namespace detail {

/** @brief Finds the parts of two versions that belong together, after Colin Percival's bsdiff, with a hash table. */
class RELOCO_OWNER delta_maker {
public:
  delta_maker(span<const std::byte> from RELOCO_LIFETIMEBOUND, span<const std::byte> to RELOCO_LIFETIMEBOUND,
              vector<std::byte> &out RELOCO_LIFETIMEBOUND, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : old_(from), new_(to), heads_(alloc), next_(alloc), out_(out) {}

  [[nodiscard]] result<void> run() noexcept {
    if (old_.size() >= none || new_.size() >= none) {
      return reloco::unexpected(error::file_too_large);
    }
    if (auto ok = index(); !ok) {
      return reloco::unexpected(ok.error());
    }
    for (const std::byte b : {std::byte{'R'}, std::byte{'L'}, std::byte{'D'}, std::byte{'1'}}) {
      put(b);
    }
    put_number(old_.size());
    put_number(new_.size());
    for (const std::uint32_t sum : {crc32::compute(old_), crc32::compute(new_)}) {
      for (unsigned i = 0; i < 32; i += 8) {
        put(static_cast<std::byte>(sum >> i & 0xFFU));
      }
    }
    find_parts();
    return ok_ ? result<void>() : reloco::unexpected(error::allocation_failed);
  }

private:
  static constexpr std::uint32_t none = 0xFFFFFFFFU;
  static constexpr std::size_t seed = 8;       // what has to be the same for a match
  static constexpr std::size_t longest = 4096; // compared at once
  static constexpr int tries = 48;

  struct match {
    std::size_t at{0};
    std::size_t size{0};
  };

  [[nodiscard]] std::size_t slot_of(span<const std::byte> all, std::size_t at) const noexcept {
    std::uint64_t h = 0;
    for (const std::byte b : all.subspan(at, seed)) {
      h = (h << 8U) | std::to_integer<std::uint64_t>(b);
    }
    return static_cast<std::size_t>((h * 0x9E3779B97F4A7C15U) >> shift_);
  }
  [[nodiscard]] result<void> index() noexcept {
    std::size_t slots = 256;
    shift_ = 56;
    while (slots < old_.size()) {
      slots *= 2;
      --shift_;
    }
    if (auto ok = heads_.try_resize(slots, none); !ok) {
      return ok;
    }
    if (auto ok = next_.try_resize(old_.size(), none); !ok) {
      return ok;
    }
    // From the end, so that the first place is tried first: the longest matches begin early.
    for (std::size_t at = old_.size() < seed ? 0 : old_.size() - seed + 1; at-- != 0;) {
      std::uint32_t &head = heads_[slot_of(old_, at)];
      next_[at] = head;
      head = static_cast<std::uint32_t>(at);
    }
    return {};
  }
  [[nodiscard]] std::size_t same(std::size_t in_old, std::size_t in_new) const noexcept {
    const std::size_t most = std::min({old_.size() - in_old, new_.size() - in_new, longest});
    std::size_t n = 0;
    while (n < most && old_[in_old + n] == new_[in_new + n]) {
      ++n;
    }
    return n;
  }
  /** The longest part of the old version that is what comes at @p at in the new one. */
  [[nodiscard]] match longest_at(std::size_t at) const noexcept {
    match best;
    if (saturating_sum(at, seed) > new_.size() || old_.size() < seed) {
      return best;
    }
    std::uint32_t candidate = heads_[slot_of(new_, at)];
    for (int i = 0; i < tries && candidate != none && best.size < longest; ++i) {
      const std::size_t n = same(candidate, at);
      if (n > best.size) {
        best = {candidate, n};
      }
      candidate = next_[candidate];
    }
    return best;
  }
  /** Whether the byte at @p at is the same as before if it moved like the last part. */
  [[nodiscard]] bool fits(std::size_t at) const noexcept {
    const std::size_t from = wrapping_add(at, wrapping_sub(last_old_, last_new_)); // it moved either way
    return from < old_.size() && old_[from] == new_[at];
  }

  void find_parts() noexcept {
    std::size_t scan = 0;
    match found;
    while (scan < new_.size() && ok_) {
      std::size_t score = 0; // of the bytes in the match, those that also fit the last part
      scan += found.size;
      for (std::size_t scored = scan; scan < new_.size(); ++scan) {
        found = longest_at(scan);
        for (; scored < saturating_sum(scan, found.size); ++scored) {
          score += fits(scored) ? 1U : 0U;
        }
        if ((found.size == score && found.size != 0) || found.size > score + 8) {
          break;
        }
        if (scored == scan) {
          ++scored; // nothing was found here, so nothing was counted
        } else if (fits(scan)) {
          --score;
        }
      }
      if (scan >= new_.size()) {
        found = {};
      }
      if (found.size != score || scan >= new_.size()) {
        part(scan, found);
      }
    }
    if (last_new_ < new_.size()) {
      part(new_.size(), match{});
    }
  }

  /** Writes what is before @p scan, where a part begins that is like @p next. */
  void part(std::size_t scan, const match &next) noexcept {
    const std::size_t here = scan - last_new_;
    // How far the last part goes on, with more bytes that fit than not.
    std::size_t forward = 0;
    std::ptrdiff_t best = 0;
    std::ptrdiff_t score = 0;
    for (std::size_t i = 0; i < here && last_old_ + i < old_.size();) {
      score += old_[last_old_ + i] == new_[last_new_ + i] ? 1 : -1;
      ++i;
      if (score > best) {
        best = score;
        forward = i;
      }
    }
    // And how far before `scan` the next one begins.
    std::size_t backward = 0;
    best = 0;
    score = 0;
    for (std::size_t i = 1; next.size != 0 && i <= here && i <= next.at; ++i) {
      score += old_[next.at - i] == new_[scan - i] ? 1 : -1;
      if (score > best) {
        best = score;
        backward = i;
      }
    }
    if (forward + backward > here) { // both want some bytes: cut where the most fit
      const std::size_t overlap = forward + backward - here;
      best = 0;
      score = 0;
      std::size_t cut = 0;
      for (std::size_t i = 0; i < overlap; ++i) {
        const std::size_t at = last_new_ + forward - overlap + i;
        score += new_[at] == old_[last_old_ + forward - overlap + i] ? 1 : 0;
        score -= new_[at] == old_[next.at - backward + i] ? 1 : 0;
        if (score > best) {
          best = score;
          cut = i + 1;
        }
      }
      forward = forward - overlap + cut;
      backward -= cut;
    }
    if (here != 0) {
      const std::size_t fresh = here - backward - forward;
      write_part(forward, fresh);
    }
    if (next.size != 0) {
      last_new_ = scan - backward;
      last_old_ = next.at - backward;
    } else {
      last_new_ = scan;
    }
  }

  void write_part(std::size_t copied, std::size_t fresh) noexcept {
    if (copied + fresh == 0) {
      return;
    }
    const bool back = last_old_ < written_old_;
    const std::size_t distance = back ? written_old_ - last_old_ : last_old_ - written_old_;
    put_number(distance == 0 ? 0 : 2 * static_cast<std::uint64_t>(distance) - (back ? 1U : 0U));
    put_number(copied);
    for (std::size_t i = 0; i < copied;) {
      const std::size_t from = i;
      while (i < copied && is_same(i)) {
        ++i;
      }
      put_number(i - from);
      if (i == copied) {
        break;
      }
      // Changed bytes, with those between them that are the same but too few to be worth two numbers.
      std::size_t end = i + 1;
      for (std::size_t j = end; j < copied && j < end + 3; ++j) {
        if (!is_same(j)) {
          end = j + 1;
        }
      }
      put_number(end - i);
      for (; i < end; ++i) {
        put(static_cast<std::byte>(
            (std::to_integer<unsigned>(new_[last_new_ + i]) - std::to_integer<unsigned>(old_[last_old_ + i])) & 0xFFU));
      }
    }
    written_old_ = last_old_ + copied;
    if (last_new_ + copied + fresh == new_.size() && fresh == 0) {
      return; // the end
    }
    write_fresh(new_.subspan(last_new_).subspan(copied, fresh));
  }
  /** New bytes. Many that are the same are a piece of their own, with nothing from the old version in front. */
  void write_fresh(span<const std::byte> all) noexcept {
    constexpr std::size_t worth = 12;
    std::size_t from = 0;
    bool first = true;
    for (std::size_t at = 0; at < all.size();) {
      std::size_t n = 1;
      while (at + n < all.size() && all[at + n] == all[at]) {
        ++n;
      }
      if (n >= worth) {
        if (at != from) {
          separate(first);
          put_fresh(all.subspan(from, at - from));
        }
        separate(first);
        put_number(2 * static_cast<std::uint64_t>(n) + 1U);
        put(all[at]);
        from = at + n;
      }
      at += n;
    }
    if (from != all.size() || first) {
      separate(first);
      put_fresh(all.subspan(from));
    }
  }
  /** Between two pieces of new bytes: nothing from the old version. */
  void separate(bool &first) noexcept {
    if (!first) {
      put_number(0);
      put_number(0);
    }
    first = false;
  }
  void put_fresh(span<const std::byte> all) noexcept {
    put_number(2 * static_cast<std::uint64_t>(all.size()));
    for (const std::byte b : all) {
      put(b);
    }
  }
  [[nodiscard]] bool is_same(std::size_t i) const noexcept { return old_[last_old_ + i] == new_[last_new_ + i]; }

  void put(std::byte b) noexcept { ok_ = ok_ && out_.try_push_back(b).has_value(); }
  void put_number(std::uint64_t v) noexcept {
    while (v > 0x7F) {
      put(static_cast<std::byte>(v & 0x7FU) | std::byte{0x80});
      v >>= 7U;
    }
    put(static_cast<std::byte>(v));
  }

  span<const std::byte> old_;
  span<const std::byte> new_;
  vector<std::uint32_t> heads_; // the first place with each hash, and
  vector<std::uint32_t> next_;  // the one after it
  vector<std::byte> &out_;
  unsigned shift_{0};
  std::size_t last_old_{0}; // where the part begins that is written next
  std::size_t last_new_{0};
  std::size_t written_old_{0}; // where the one before it ended
  bool ok_{true};
};

} // namespace detail

/** @brief The patch that makes @p to from @p from. */
[[nodiscard]] inline result<vector<std::byte>> make_delta(span<const std::byte> from, span<const std::byte> to,
                                                          allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
  vector<std::byte> out(alloc);
  if (auto ok = detail::delta_maker(from, to, out, alloc).run(); !ok) {
    return reloco::unexpected(ok.error());
  }
  return out;
}
[[nodiscard]] inline result<vector<std::byte>> make_delta(span<const std::byte> from,
                                                          span<const std::byte> to) noexcept {
  return make_delta(from, to, default_allocator());
}

} // namespace reloco
