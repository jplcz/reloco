// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// merkle_tree.hpp: images and trees with changes.
//
// Input: [sizes] [kept] [salt size] then what is changed, 4 bytes each: [place, 3 bytes] [xor].
// Checked: without changes everything is read; with them each read gives the original or security_violation.

#include "fuzz_common.hpp"

#include <reloco/merkle_tree.hpp>

#include <algorithm>
#include <vector>

namespace {

using reloco::error;
using reloco::span;

struct disk {
  std::vector<std::byte> bytes;

  reloco::result<void> read(std::uint64_t at, span<std::byte> out) noexcept {
    RELOCO_FUZZ_CHECK(at <= bytes.size() && out.size() <= bytes.size() - at);
    std::copy_n(bytes.data() + at, out.size(), out.data());
    return {};
  }
  reloco::result<void> write(std::uint64_t at, span<const std::byte> data) noexcept {
    bytes.resize(std::max<std::size_t>(bytes.size(), at + data.size()));
    std::copy_n(data.data(), data.size(), bytes.data() + at);
    return {};
  }
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 128) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  const std::size_t image_size = 1 + in.take_byte() * 131U;
  const std::size_t kept = 1 + in.take_byte() % 6U;
  const std::vector<std::byte> salt(in.take_byte(), std::byte{7});
  disk image;
  for (std::size_t i = 0; i < image_size; ++i) {
    image.bytes.push_back(static_cast<std::byte>(i * 7 + i / 256));
  }
  const std::vector<std::byte> original = image.bytes;
  reloco::merkle_shape shape;
  shape.image_size = image_size;
  shape.block_size = 512;
  shape.salt = span<const std::byte>(salt.data(), salt.size());
  disk tree;
  std::vector<std::byte> memory(std::max(shape.writer_memory(), shape.reader_memory(kept)));
  reloco::merkle_writer writer(shape, span<std::byte>(memory.data(), memory.size()), tree);
  writer.update(span<const std::byte>(original.data(), original.size()));
  const auto root = writer.finish();
  RELOCO_FUZZ_CHECK_OK(root);
  RELOCO_FUZZ_CHECK(tree.bytes.size() == shape.tree_size());

  bool changed = false;
  while (in.size() >= 4) {
    std::size_t at = in.take_byte();
    at = at << 8U | in.take_byte();
    at = at << 8U | in.take_byte();
    at %= image.bytes.size() + tree.bytes.size();
    std::byte &b = at < image.bytes.size() ? image.bytes[at] : tree.bytes[at - image.bytes.size()];
    const std::byte with{static_cast<unsigned char>(in.take_byte())};
    b ^= with;
    changed = changed || with != std::byte{0};
  }
  reloco::merkle_reader reader(shape, *root, span<std::byte>(memory.data(), memory.size()), image, tree);
  std::byte out[700];
  for (std::size_t at = 0; at < image_size; at += 300) {
    const std::size_t n = std::min<std::size_t>(image_size - at, 1 + at % 700);
    const auto r = reader.read(at, span<std::byte>(out).first(n));
    RELOCO_FUZZ_CHECK(r ? std::equal(out, out + n, original.data() + at)
                        : changed && r.error() == error::security_violation);
  }
  return 0;
}
