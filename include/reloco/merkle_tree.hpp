// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file merkle_tree.hpp
 * @brief Checks parts of a large image without reading all of it: a tree of hashes, in the format of Linux's dm-verity.
 *
 * @code
 * // Where the image is made. The tree is a separate file, or behind the image.
 * reloco::merkle_shape shape;                                // image_size, and maybe the block size and a salt
 * shape.image_size = image.size();
 * reloco::merkle_writer writer(shape, memory, tree_file);    // memory: shape.writer_memory() bytes
 * writer.update(image);                                      // in pieces of any size
 * auto root = writer.finish();                               // result<sha256_digest>: sign this, and the shape
 *
 * // Where it is used, when root and shape are known to be right:
 * reloco::merkle_reader reader(shape, *root, more_memory, image_disk, tree_disk);
 * auto r = reader.read(offset, buffer);                      // security_violation if anything there was changed
 * @endcode
 *
 * The root stands for the whole image: nobody can make another image with the same one. So it has to come from where an
 * attacker cannot change it, or be signed (`signature.hpp`, `suit.hpp`), and the image's size, block size and salt with
 * it. What `read` returned is what the image had when the tree was made; what it did not return is not checked.
 *
 * The image and the tree are read, and the tree is written, by objects like this one (one is enough for all):
 *
 * @code
 * struct my_disk {
 *   // Whole blocks, except at the end of the image.
 *   reloco::result<void> read(std::uint64_t at, reloco::span<std::byte> out) noexcept;
 *   reloco::result<void> write(std::uint64_t at, reloco::span<const std::byte> data) noexcept;
 * };
 * @endcode
 *
 * - A read of one block takes one hash for the block, and one for each level of the tree that is not in memory: at most
 * 3 for 8 GiB with blocks of 4096 bytes. Blocks of the tree stay in the reader's memory while there is room, and are
 * not checked again; that memory must be safe from the attacker.
 * - The tree has 1/127 of the size of the image.
 * - The format is that of `veritysetup format --no-superblock` (hash type 1), so the kernel can use the tree, and the
 *   reader one of `veritysetup`. That tool wants an image of whole blocks; a shorter last one counts as filled up with
 *   zeros. With a superblock, the tree begins one block later.
 * - `Hash` can be another class of `digest.hpp`, such as `sha512_hasher`.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, the hashes are reloco's own code, which is NOT meant for security: choose
 * a proper crypto library (see `digest.hpp`) instead of that fallback.
 */

#include "array.hpp"
#include "constant_time.hpp"
#include "detail/compat.hpp"
#include "digest.hpp"
#include "endian.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "value_ref.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief What a tree is for; together with the root it says all about it. */
struct RELOCO_POINTER merkle_shape {
  static constexpr std::size_t max_levels = 16;

  std::uint64_t image_size{0};    ///< In bytes, 1 at least.
  std::uint32_t block_size{4096}; ///< Of the image and of the tree: a power of two from 512 to 65536.
  span<const std::byte> salt{};   ///< Goes in front of each block, up to 256 bytes.

  [[nodiscard]] constexpr bool is_valid() const noexcept {
    return image_size != 0 && image_size <= std::uint64_t{1} << 62U && block_size >= 512 && block_size <= 65536 &&
           (block_size & (block_size - 1U)) == 0 && salt.size() <= 256;
  }
  /** @brief The blocks of the image. */
  [[nodiscard]] constexpr std::uint64_t blocks() const noexcept { return (image_size - 1) / block_size + 1; }

  /** @brief The size of the tree. */
  template <typename Hash = sha256_hasher> [[nodiscard]] std::uint64_t tree_size() const noexcept {
    return place<Hash>(0) + level_size<Hash>(0);
  }
  /** @brief The memory that a writer needs: a block for each level, and one more. */
  template <typename Hash = sha256_hasher> [[nodiscard]] std::size_t writer_memory() const noexcept {
    return (std::size_t{levels<Hash>()} + 1) * block_size;
  }
  /** @brief The memory for a reader that keeps @p kept blocks of the tree, 1 at least. */
  [[nodiscard]] constexpr std::size_t reader_memory(std::size_t kept) const noexcept {
    return block_size + kept * (std::size_t{block_size} + 16);
  }

  /** @brief Hashes in a block: each takes a power of two of bytes. */
  template <typename Hash> [[nodiscard]] constexpr std::uint32_t in_block() const noexcept {
    return block_size / hash_step<Hash>();
  }
  template <typename Hash> [[nodiscard]] static constexpr std::uint32_t hash_step() noexcept {
    std::uint32_t step = 1;
    while (step < sizeof(typename Hash::digest_type)) {
      step *= 2;
    }
    return step;
  }
  /** @brief How many levels the tree has. Level 0 has the hashes of the image's blocks; the root is that of the only
   * block of the last level, or if there is no level, that of the only block of the image. */
  template <typename Hash> [[nodiscard]] constexpr unsigned levels() const noexcept {
    unsigned out = 0;
    for (std::uint64_t n = blocks(); n > 1; n = (n - 1) / in_block<Hash>() + 1) {
      ++out;
    }
    return out;
  }
  /** @brief The bytes of @p level. */
  template <typename Hash> [[nodiscard]] constexpr std::uint64_t level_size(unsigned level) const noexcept {
    if (level >= levels<Hash>()) {
      return 0;
    }
    std::uint64_t n = blocks();
    for (unsigned i = 0; i <= level; ++i) {
      n = (n - 1) / in_block<Hash>() + 1;
    }
    return n * block_size;
  }
  /** @brief Where @p level begins: the last one is first. */
  template <typename Hash> [[nodiscard]] constexpr std::uint64_t place(unsigned level) const noexcept {
    std::uint64_t at = 0;
    unsigned i = levels<Hash>();
    while (i != 0 && --i > level) {
      at += level_size<Hash>(i);
    }
    return at;
  }
};

namespace detail {
inline constexpr array<std::byte, 64> merkle_zeros{};

/** @brief The hash of a block, with zeros up to the block size. The state of the hash, some hundred bytes, is in
 * @p place while that is computed: part of the caller's object, not on the stack. */
template <typename Hash>
[[nodiscard]] RELOCO_NOINLINE result<typename Hash::digest_type>
merkle_hash(optional<Hash> &place, const merkle_shape &shape, span<const std::byte> block) noexcept {
  Hash &hash = place.emplace();
  hash.update(shape.salt);
  hash.update(block);
  for (std::size_t left = shape.block_size - block.size(); left != 0;) {
    const std::size_t n = std::min(left, merkle_zeros.size());
    hash.update(merkle_zeros.as_span().first(n));
    left -= n;
  }
  auto out = hash.finish();
  place.reset();
  return out;
}
} // namespace detail

/** @brief Makes the tree for an image that it gets from the beginning to the end. It stays where it is made, and has
 * the state of the hash in it. */
template <typename Tree, typename Hash = sha256_hasher> class RELOCO_POINTER merkle_writer {
public:
  using digest_type = typename Hash::digest_type;

  /** @brief @p memory has `shape.writer_memory<Hash>()` bytes at least; if not, `finish` says `capacity_exceeded`. */
  merkle_writer(const merkle_shape &shape, span<std::byte> memory RELOCO_LIFETIMEBOUND,
                Tree &tree RELOCO_LIFETIMEBOUND) noexcept
      : shape_(shape), tree_(tree), memory_(memory) {
    if (!shape.is_valid()) {
      status_ = reloco::unexpected(error::invalid_argument);
    } else if (memory.size() < shape.template writer_memory<Hash>()) {
      status_ = reloco::unexpected(error::capacity_exceeded);
    }
  }

  /** @brief The next piece of the image. Errors show in `finish`. */
  void update(span<const std::byte> data) noexcept {
    if (status_ && data.size() > shape_.image_size - size_) {
      status_ = reloco::unexpected(error::invalid_argument);
    }
    while (status_ && !data.empty()) {
      const std::size_t at = static_cast<std::size_t>(size_ % shape_.block_size);
      const std::size_t n = std::min<std::size_t>(data.size(), shape_.block_size - at);
      size_ += n;
      if (at == 0 && n == shape_.block_size) {
        add(data.first(n)); // no need to copy it
      } else {
        block(0).subspan(at, n).copy_from(data.first(n));
        if (at + n == shape_.block_size || size_ == shape_.image_size) {
          add(block(0).first(at + n));
        }
      }
      data = data.subspan(n);
    }
  }

  /** @brief Writes the rest of the tree; the root. `invalid_argument` if the image did not have the size that the shape
   * says. */
  [[nodiscard]] result<digest_type> finish() noexcept {
    if (status_ && size_ != shape_.image_size) {
      status_ = reloco::unexpected(error::invalid_argument);
    }
    const unsigned levels = status_ ? shape_.template levels<Hash>() : 0;
    for (unsigned level = 0; level < levels && status_; ++level) {
      if (count_[level] % shape_.template in_block<Hash>() != 0) {
        write_block(level);
      }
    }
    if (!status_) {
      return reloco::unexpected(status_.error());
    }
    return root_;
  }

private:
  /** @brief 0 is for the image; those behind it for the levels. */
  [[nodiscard]] span<std::byte> block(std::size_t i) const noexcept { return memory_.nth_chunk(i, shape_.block_size); }
  /** @brief The hash of a whole block goes into the level above it. */
  void add(span<const std::byte> bytes) noexcept {
    const auto hash = detail::merkle_hash<Hash>(hash_, shape_, bytes);
    put_hash(0, hash);
    for (unsigned level = 0; status_ && level < shape_.template levels<Hash>(); ++level) {
      if (count_[level] % shape_.template in_block<Hash>() != 0) {
        break;
      }
      write_block(level);
    }
  }
  void put_hash(unsigned level, const result<digest_type> &digest) noexcept {
    if (!digest) {
      status_ = reloco::unexpected(digest.error());
      return;
    }
    if (level == shape_.template levels<Hash>()) {
      root_ = *digest;
      return;
    }
    const std::size_t i = static_cast<std::size_t>(count_[level] % shape_.template in_block<Hash>());
    const span<std::byte> to = block(std::size_t{level} + 1U);
    if (i == 0) {
      to.fill(std::byte{0});
    }
    to.subspan(i * shape_.template hash_step<Hash>(), digest->size()).copy_from(digest->as_span());
    ++count_[level];
  }
  /** @brief Writes the block of @p level that has hashes, and adds its hash to the next level. */
  void write_block(unsigned level) noexcept {
    const std::uint64_t i = (count_[level] - 1) / shape_.template in_block<Hash>();
    status_ = tree_->write(shape_.template place<Hash>(level) + i * shape_.block_size, block(std::size_t{level} + 1U));
    if (status_) {
      const auto hash = detail::merkle_hash<Hash>(hash_, shape_, block(std::size_t{level} + 1U));
      put_hash(level + 1U, hash);
    }
  }

  merkle_shape shape_;
  value_ref<Tree> tree_;
  span<std::byte> memory_;
  std::uint64_t size_{0};                                  // of the image so far
  array<std::uint64_t, merkle_shape::max_levels> count_{}; // hashes in each level
  digest_type root_{};
  optional<Hash> hash_{}; // while a block is hashed
  result<void> status_{};
};

/** @brief Reads an image, and checks what it reads. It stays where it is made, and has the state of the hash in it. */
template <typename Image, typename Tree, typename Hash = sha256_hasher> class RELOCO_POINTER merkle_reader {
public:
  using digest_type = typename Hash::digest_type;

  /** @brief @p memory is for `shape.reader_memory(blocks)`; more blocks make it faster. If the shape is not possible or
   * there is too little memory, `read` fails with `invalid_argument` or `capacity_exceeded`. */
  merkle_reader(const merkle_shape &shape, const digest_type &root, span<std::byte> memory RELOCO_LIFETIMEBOUND,
                Image &image RELOCO_LIFETIMEBOUND, Tree &tree RELOCO_LIFETIMEBOUND) noexcept
      : shape_(shape), root_(root), image_(image), tree_(tree) {
    if (!shape.is_valid()) {
      return;
    }
    status_ = reloco::unexpected(error::capacity_exceeded);
    if (memory.size() < shape.reader_memory(1)) {
      return;
    }
    status_ = {};
    const std::size_t n = (memory.size() - shape.block_size) / (shape.block_size + note_size);
    part_ = memory.split_off_first(shape.block_size);
    blocks_ = memory.split_off_first(n * shape.block_size);
    notes_ = memory.first(n * note_size);
    notes_.fill(std::byte{0});
  }

  /** @brief Fills @p out from @p at in the image. `out_of_range` if the image ends before that, `security_violation` if
   * the image or the tree was changed; then @p out has nothing of use. */
  [[nodiscard]] result<void> read(std::uint64_t at, span<std::byte> out) noexcept {
    if (!status_) {
      return status_;
    }
    if (at > shape_.image_size || out.size() > shape_.image_size - at) {
      return reloco::unexpected(error::out_of_range);
    }
    const span<std::byte> all = out;
    while (!out.empty()) {
      const std::uint64_t block = at / shape_.block_size;
      const std::size_t from = static_cast<std::size_t>(at % shape_.block_size);
      const std::size_t size = static_cast<std::size_t>(
          std::min<std::uint64_t>(shape_.block_size, shape_.image_size - block * shape_.block_size));
      const std::size_t n = std::min(out.size(), size - from);
      auto r = n == size ? read_block(block, out.first(n)) : read_block(block, part_.first(size));
      if (!r) {
        all.fill(std::byte{0}); // so that nobody uses what is wrong
        return r;
      }
      if (n != size) {
        out.first(n).copy_from(part_.subspan(from, n));
      }
      out = out.subspan(n);
      at += n;
    }
    return {};
  }

private:
  static constexpr std::size_t note_size = 16; // when it was used, 0: never; its place in the tree (8 bytes each)

  [[nodiscard]] result<void> read_block(std::uint64_t block, span<std::byte> out) noexcept {
    if (auto r = find_hash(block); !r) {
      return r;
    }
    if (auto r = image_->read(block * shape_.block_size, out); !r) {
      return r;
    }
    return check(out);
  }
  /** @brief Whether the hash is wanted_. */
  [[nodiscard]] result<void> check(span<const std::byte> bytes) noexcept {
    const auto digest = detail::merkle_hash<Hash>(hash_, shape_, bytes);
    if (!digest) {
      return reloco::unexpected(digest.error());
    }
    if (!ct_eq(digest->as_span(), wanted_.as_span()).declassify()) {
      return reloco::unexpected(error::security_violation);
    }
    return {};
  }

  /** @brief The place in the tree of the block that has the hash for block @p block of the image, or for the tree's
   * block above that. */
  [[nodiscard]] std::uint64_t place(unsigned level, std::uint64_t block) const noexcept {
    for (unsigned i = 0; i <= level; ++i) {
      block /= shape_.template in_block<Hash>();
    }
    return shape_.template place<Hash>(level) + block * shape_.block_size;
  }
  /** @brief wanted_ becomes the hash that a block of the image should have. */
  [[nodiscard]] RELOCO_NOINLINE result<void> find_hash(std::uint64_t block) noexcept {
    const unsigned levels = shape_.template levels<Hash>();
    unsigned level = 0; // the lowest one that is in memory, and so was checked
    while (level < levels && !find(place(level, block)).has_value()) {
      ++level;
    }
    wanted_ = root_;
    if (level < levels) {
      const auto slot = find(place(level, block));
      take_hash(*slot, level, block);
    }
    while (level != 0) {
      --level;
      const auto slot = load(place(level, block));
      if (!slot) {
        return reloco::unexpected(slot.error());
      }
      take_hash(*slot, level, block);
    }
    return {};
  }
  void take_hash(std::size_t slot, unsigned level, std::uint64_t block) noexcept {
    for (unsigned i = 0; i < level; ++i) {
      block /= shape_.template in_block<Hash>();
    }
    const std::size_t i = static_cast<std::size_t>(block % shape_.template in_block<Hash>());
    wanted_.as_span().copy_from(slot_bytes(slot).subspan(i * shape_.template hash_step<Hash>(), wanted_.size()));
  }

  [[nodiscard]] span<std::byte> slot_bytes(std::size_t slot) const noexcept {
    return blocks_.nth_chunk(slot, shape_.block_size);
  }
  [[nodiscard]] std::uint64_t note(std::size_t i) const noexcept {
    return try_load<std::uint64_t, byte_order::little>(notes_.skip_chunks(i, 8)).value();
  }
  void set_note(std::size_t i, std::uint64_t value) noexcept {
    try_store<byte_order::little>(notes_.skip_chunks(i, 8), value).value();
  }
  /** @brief Where a block of the tree is in memory. */
  [[nodiscard]] optional<std::size_t> find(std::uint64_t place) noexcept {
    for (std::size_t slot = 0; 16 * slot < notes_.size(); ++slot) {
      if (note(2 * slot) != 0 && note(2 * slot + 1) == place) {
        ++clock_;
        set_note(2 * slot, clock_);
        return optional<std::size_t>(slot);
      }
    }
    return optional<std::size_t>();
  }
  /** @brief Reads a block of the tree and checks that it has the hash wanted_, in place of the one that was not used
   * for the longest time. */
  [[nodiscard]] result<std::size_t> load(std::uint64_t place) noexcept {
    std::size_t slot = 0;
    for (std::size_t i = 1; 16 * i < notes_.size(); ++i) {
      slot = note(2 * i) < note(2 * slot) ? i : slot;
    }
    set_note(2 * slot, 0);
    if (auto r = tree_->read(place, slot_bytes(slot)); !r) {
      return reloco::unexpected(r.error());
    }
    if (auto r = check(slot_bytes(slot)); !r) {
      return reloco::unexpected(r.error());
    }
    ++clock_;
    set_note(2 * slot, clock_);
    set_note(2 * slot + 1, place);
    return slot;
  }

  merkle_shape shape_;
  digest_type root_;
  value_ref<Image> image_;
  value_ref<Tree> tree_;
  span<std::byte> part_{};   // a block of the image, for a read that wants less
  span<std::byte> blocks_{}; // of the tree, all of them checked
  span<std::byte> notes_{};
  std::uint64_t clock_{0};
  digest_type wanted_{};  // of the block that is read next
  optional<Hash> hash_{}; // while a block is hashed
  result<void> status_{reloco::unexpected(error::invalid_argument)};
};

} // namespace reloco
