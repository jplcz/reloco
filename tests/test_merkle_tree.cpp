// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// merkle_tree.hpp, against trees that veritysetup 2 made, and with each byte changed.

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/crc.hpp>
#include <reloco/hex.hpp>
#include <reloco/int_ops.hpp>
#include <reloco/merkle_tree.hpp>
#include <reloco/string_view.hpp>
#include <reloco/value_ref.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::merkle_reader;
using reloco::merkle_shape;
using reloco::merkle_writer;
using reloco::span;

span<std::byte> room(std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) {
  RELOCO_UNSAFE("the vector as a span") { return {v.data(), v.size()}; }
}

/** A disk in memory, as the test and its drivers share it. */
struct disk_data {
  std::vector<std::byte> bytes;
  std::size_t reads{0};
  bool broken{false};
};
using disk = test_cell<disk_data>;

/** Its driver. */
class RELOCO_POINTER port {
public:
  explicit port(const disk &d RELOCO_LIFETIMEBOUND) noexcept : disk_(d) {}

  reloco::result<void> read(std::uint64_t at, span<std::byte> out) noexcept {
    disk_data &d = **disk_;
    ++d.reads;
    if (d.broken) {
      return reloco::unexpected(error::io_error);
    }
    if (at > d.bytes.size() || out.size() > d.bytes.size() - at) {
      return reloco::unexpected(error::out_of_bounds);
    }
    out.copy_from(room(d.bytes).subspan(at, out.size()));
    return {};
  }
  reloco::result<void> write(std::uint64_t at, span<const std::byte> data) noexcept {
    disk_data &d = **disk_;
    if (d.broken) {
      return reloco::unexpected(error::io_error);
    }
    if (reloco::saturating_sum(at, data.size()) > d.bytes.size()) {
      d.bytes.resize(reloco::checked_add(static_cast<std::size_t>(at), data.size()).value());
    }
    room(d.bytes).subspan(at, data.size()).copy_from(data);
    return {};
  }

private:
  reloco::value_ref<const disk> disk_;
};

/** The image that veritysetup got. */
std::vector<std::byte> image_of(std::size_t size) {
  std::vector<std::byte> out;
  std::uint32_t x = 1;
  for (std::size_t i = 0; i < size; ++i) {
    x = x * 1103515245U + 12345U;
    out.push_back(static_cast<std::byte>((x >> 16U) & 0xFFU));
  }
  return out;
}

template <typename Hash = reloco::sha256_hasher>
reloco::result<typename Hash::digest_type> make(const merkle_shape &shape, const disk &image, const disk &tree,
                                                std::size_t piece = 1000) {
  std::vector<std::byte> memory(shape.writer_memory<Hash>());
  port to(tree);
  merkle_writer<port, Hash> writer(shape, room(memory), to);
  const std::vector<std::byte> bytes = image->bytes;
  span<const std::byte> left = span<const std::byte>(bytes);
  while (!left.empty()) {
    const std::size_t n = std::min(piece, left.size());
    writer.update(left.first(n));
    left = left.subspan(n);
  }
  return writer.finish();
}

template <typename Hash>
void check(std::size_t blocks, std::uint32_t block_size, span<const std::byte> salt, reloco::string_view root,
           std::size_t tree_size, std::uint32_t tree_crc) {
  const disk image;
  image->bytes = image_of(blocks * block_size);
  const disk tree;
  merkle_shape shape;
  shape.image_size = image->bytes.size();
  shape.block_size = block_size;
  shape.salt = salt;
  for (const std::size_t piece : {std::size_t{1000}, std::size_t{block_size}, image->bytes.size()}) {
    tree->bytes.clear();
    const auto digest = make<Hash>(shape, image, tree, piece);
    ASSERT_TRUE(digest);
    typename Hash::digest_type expected{};
    ASSERT_TRUE(reloco::hex_decode(root, expected.as_span()));
    EXPECT_EQ(*digest, expected);
    EXPECT_EQ(tree->bytes.size(), tree_size);
    EXPECT_EQ(shape.tree_size<Hash>(), tree_size);
    EXPECT_EQ(reloco::crc32::compute(span<const std::byte>(room(tree->bytes))), tree_crc);
  }
}

template <std::size_t N> reloco::array<std::byte, N> filled(std::byte b) {
  reloco::array<std::byte, N> out{};
  out.as_span().fill(b);
  return out;
}

} // namespace

TEST(MerkleTreeTest, IsThatOfVeritysetup) {
  const auto four = reloco::array<std::byte, 4>{std::byte{0}, std::byte{0x11}, std::byte{0x22}, std::byte{0x33}};
  const auto two = reloco::array<std::byte, 2>{std::byte{1}, std::byte{2}};
  const auto many = filled<32>(std::byte{0xAA});
  using reloco::sha256_hasher;
  check<sha256_hasher>(1, 4096, {}, "79fe80c81f701a2e9af6bba659ff99e143d581a3ebf177474ed2ee8c0fa14ccc", 0, 0);
  check<sha256_hasher>(5, 4096, four.as_span(), "d6f98271b1ac31aac0ce3b270faa0d3b2600840ea655600ece5c3af2297f96d5",
                       4096, 0x33287F17);
  check<sha256_hasher>(128, 4096, {}, "cd877bd7979b8b15b1730c3b7a2403b01e1114d872f038aca9091cc78c1fe585", 4096,
                       0xA3A1BAA2);
  check<sha256_hasher>(129, 4096, many.as_span(), "a5eac090a3a0dc6cb0a02b6b27fd2716f09f2f329b5d6bf03b667242b91e9870",
                       12288, 0x0C62DA28);
  check<sha256_hasher>(300, 512, two.as_span(), "2cb5d85706fc9cf09f832d8fae46b144656cc8d8e54c0261cf68768cb2c98e39",
                       11264, 0x75F4AB2D);
  check<reloco::sha512_hasher>(300, 512, two.as_span(),
                               "675d666b16cbeda19a0abcc6804ca0fb825b581fddfcc08b764165d8e96790cc"
                               "153213c1be97b58bbf81f9bfea2f3f30c9dff2a5400fff2039cab36fcc79518a",
                               22528, 0x5F34DCAB);
  check<reloco::sha1_hasher>(70, 512, {}, "3036fdf5fc54e411ad56e7d7d174eeb91a8ed31a", 3072, 0xE6661D15);
}

TEST(MerkleTreeTest, ReadsWhatIsThere) {
  for (const std::size_t size : {std::size_t{1}, std::size_t{511}, std::size_t{512}, std::size_t{513},
                                 std::size_t{8192}, std::size_t{8193}, std::size_t{140001}}) {
    const disk image;
    image->bytes = image_of(size);
    const disk tree;
    merkle_shape shape;
    shape.image_size = size;
    shape.block_size = 512;
    const auto root = make(shape, image, tree);
    ASSERT_TRUE(root);
    for (const std::size_t kept : {1U, 2U, 30U}) {
      std::vector<std::byte> memory(shape.reader_memory(kept));
      port image_port(image);
      port tree_port(tree);
      merkle_reader reader(shape, *root, room(memory), image_port, tree_port);
      std::vector<std::byte> out(size);
      ASSERT_TRUE(reader.read(0, room(out)));
      EXPECT_EQ(out, image->bytes);
      for (std::size_t at = 0; at < size; at += 777) {
        const std::size_t n = std::min<std::size_t>(size - at, at % 1300);
        ASSERT_TRUE(reader.read(at, room(out).first(n)));
        EXPECT_TRUE(room(out).first(n).equals(room(image->bytes).subspan(at, n)));
      }
      EXPECT_TRUE(reader.read(size, {}));
      EXPECT_EQ(reader.read(size, room(out).first(1)).error(), error::out_of_range);
      EXPECT_EQ(reader.read(~std::uint64_t{0}, room(out)).error(), error::out_of_range);
    }
  }
}

TEST(MerkleTreeTest, ReadsLittle) {
  const disk image;
  image->bytes = image_of(std::size_t{300} * 512);
  const disk tree;
  merkle_shape shape;
  shape.image_size = image->bytes.size();
  shape.block_size = 512;
  const auto root = make(shape, image, tree);
  ASSERT_TRUE(root);
  std::vector<std::byte> memory(shape.reader_memory(4));
  port image_port(image);
  port tree_port(tree);
  merkle_reader reader(shape, *root, room(memory), image_port, tree_port);
  reloco::array<std::byte, 10> out{};
  ASSERT_TRUE(reader.read(70000, out.as_span()));
  EXPECT_EQ(image->reads, 1U);
  EXPECT_EQ(tree->reads, 3U); // 300 blocks, 19 blocks of hashes, 2, 1
  ASSERT_TRUE(reader.read(70600, out.as_span()));
  EXPECT_EQ(image->reads, 2U);
  EXPECT_EQ(tree->reads, 3U);
}

TEST(MerkleTreeTest, NoticesEveryChange) {
  const disk image;
  image->bytes = image_of(20 * 512 - 100);
  const disk tree;
  merkle_shape shape;
  shape.image_size = image->bytes.size();
  shape.block_size = 512;
  const auto root = make(shape, image, tree);
  ASSERT_TRUE(root);
  std::vector<std::byte> memory(shape.reader_memory(8));
  std::vector<std::byte> out(512);
  const auto whole = [&](const merkle_shape &s, const reloco::sha256_digest &r) {
    port image_port(image);
    port tree_port(tree);
    merkle_reader reader(s, r, room(memory), image_port, tree_port);
    std::size_t good = 0;
    for (std::size_t at = 0; at < image->bytes.size(); at += 512) {
      const auto part = room(out).first(std::min<std::size_t>(512, image->bytes.size() - at));
      const auto done = reader.read(at, part);
      EXPECT_TRUE(done || done.error() == error::security_violation);
      if (done) {
        ++good;
        EXPECT_TRUE(part.equals(room(image->bytes).subspan(at, part.size())));
      } else {
        EXPECT_TRUE(part.all([](std::byte b) { return b == std::byte{0}; }));
      }
    }
    return good;
  };
  EXPECT_EQ(whole(shape, *root), 20U);
  for (std::size_t i = 0; i < image->bytes.size(); i += 61) {
    image->bytes.at(i) ^= std::byte{1};
    EXPECT_EQ(whole(shape, *root), 19U);
    image->bytes.at(i) ^= std::byte{1};
  }
  for (std::size_t i = 0; i < tree->bytes.size(); i += 31) {
    tree->bytes.at(i) ^= std::byte{0x80};
    EXPECT_EQ(whole(shape, *root), i < 512 ? 0U : i < 1024 ? 4U : 16U) << i;
    tree->bytes.at(i) ^= std::byte{0x80};
  }
  auto other = *root;
  other[31] ^= std::byte{1};
  EXPECT_EQ(whole(shape, other), 0U);
  merkle_shape salted = shape;
  salted.salt = other.as_span();
  EXPECT_EQ(whole(salted, *root), 0U);
}

TEST(MerkleTreeTest, Errors) {
  const disk image;
  image->bytes = image_of(5000);
  const disk tree;
  merkle_shape shape;
  shape.image_size = 5001;
  shape.block_size = 512;
  EXPECT_EQ(make(shape, image, tree).error(), error::invalid_argument);
  shape.image_size = 4999;
  EXPECT_EQ(make(shape, image, tree).error(), error::invalid_argument);
  shape.image_size = 5000;
  tree->broken = true;
  EXPECT_EQ(make(shape, image, tree).error(), error::io_error);
  tree->broken = false;
  const auto root = make(shape, image, tree);
  ASSERT_TRUE(root);
  std::vector<std::byte> memory(shape.reader_memory(1));
  reloco::array<std::byte, 4> out{};
  {
    port image_port(image);
    port tree_port(tree);
    merkle_reader reader(shape, *root, room(memory).first(memory.size() - 1), image_port, tree_port);
    EXPECT_EQ(reader.read(0, out.as_span()).error(), error::capacity_exceeded);
  }
  {
    port to(tree);
    merkle_writer<port> writer(shape, room(memory).first(600), to);
    EXPECT_EQ(writer.finish().error(), error::capacity_exceeded);
  }
  {
    port image_port(image);
    port tree_port(tree);
    merkle_reader reader(shape, *root, room(memory), image_port, tree_port);
    image->broken = true;
    EXPECT_EQ(reader.read(0, out.as_span()).error(), error::io_error);
    image->broken = false;
    EXPECT_TRUE(reader.read(0, out.as_span()));
  }
  for (const std::uint32_t size : {0U, 256U, 1000U, 131072U}) {
    shape.block_size = size;
    EXPECT_FALSE(shape.is_valid());
    port image_port(image);
    port tree_port(tree);
    {
      merkle_reader reader(shape, *root, room(memory), image_port, tree_port);
      EXPECT_EQ(reader.read(0, out.as_span()).error(), error::invalid_argument);
    }
    port to(tree);
    merkle_writer<port> writer(shape, room(memory), to);
    writer.update(out.as_span());
    EXPECT_EQ(writer.finish().error(), error::invalid_argument);
  }
}
