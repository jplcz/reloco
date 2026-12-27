// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reed_solomon.hpp, bch.hpp, secded.hpp and erasure_code.hpp: damaged data and lost blocks.
//
// Input: [what] [number of flips] flips of 3 bytes each, data.
// Checked: up to the promised number of errors is undone; beyond it, decoding fails and leaves everything as it was, or
// gives another codeword; blocks that were lost come back.

#include "fuzz_common.hpp"

#include <reloco/bch.hpp>
#include <reloco/erasure_code.hpp>
#include <reloco/reed_solomon.hpp>
#include <reloco/secded.hpp>

#include <algorithm>
#include <set>
#include <vector>

namespace {

using reloco::span;
using bytes = std::vector<std::byte>;
span<std::byte> room(bytes &v) { return {v.data(), v.size()}; }

struct flip {
  std::size_t at;
  std::byte by;
};

/** Applies the flips to data followed by parity; the places that changed. */
template <typename Parity> std::set<std::size_t> damage(bytes &data, Parity &parity, const std::vector<flip> &flips) {
  const bytes before = [&] {
    bytes all = data;
    all.insert(all.end(), parity.begin(), parity.end());
    return all;
  }();
  bytes all = before;
  for (const flip &f : flips) {
    all[f.at % all.size()] ^= f.by;
  }
  std::copy_n(all.begin(), data.size(), data.begin());
  std::copy(all.begin() + static_cast<std::ptrdiff_t>(data.size()), all.end(), parity.begin());
  std::set<std::size_t> changed;
  for (std::size_t i = 0; i < all.size(); ++i) {
    if (all[i] != before[i]) {
      changed.insert(i);
    }
  }
  return changed;
}

template <std::size_t Parity> void reed_solomon(bytes data, const std::vector<flip> &flips, std::size_t known) {
  using code = reloco::reed_solomon<Parity>;
  data.resize(std::min(data.size(), code::max_data));
  const bytes good = data;
  auto parity = code::encode(room(data));
  const auto good_parity = parity;
  const auto changed = damage(data, parity, flips);
  std::vector<std::size_t> lost(changed.begin(), changed.end());
  lost.resize(std::min({lost.size(), known, Parity}));
  const bytes was = data;
  const auto parity_was = parity;
  const auto n = code::decode(room(data), parity.as_span(), span<const std::size_t>(lost.data(), lost.size()));
  if (2 * (changed.size() - lost.size()) + lost.size() <= Parity) {
    RELOCO_FUZZ_CHECK_OK(n);
    RELOCO_FUZZ_CHECK(data == good && parity == good_parity);
  } else if (n) {
    RELOCO_FUZZ_CHECK(parity == code::encode(room(data)));
  } else {
    RELOCO_FUZZ_CHECK(data == was && parity == parity_was);
  }
}

template <unsigned M, unsigned T> void bch(bytes data, const std::vector<flip> &flips) {
  using code = reloco::bch<M, T>;
  data.resize(std::min(data.size(), code::max_data));
  const bytes good = data;
  reloco::array<std::byte, code::parity_size> parity{};
  code::encode(room(data), parity.as_span());
  const auto good_parity = parity;
  std::vector<flip> bits;
  for (const flip &f : flips) {
    bits.push_back({f.at % (data.size() + code::parity_bits / 8), std::byte{1} << (std::to_integer<int>(f.by) & 7)});
  }
  if (data.empty()) {
    bits.clear();
  }
  (void)damage(data, parity, bits);
  std::size_t errors = 0;
  const auto count = [&errors](std::byte a, std::byte b) {
    for (auto x = std::to_integer<unsigned>(a ^ b); x != 0; x &= x - 1) {
      ++errors;
    }
  };
  for (std::size_t i = 0; i < data.size(); ++i) {
    count(data[i], good[i]);
  }
  for (std::size_t i = 0; i < parity.size(); ++i) {
    count(parity[i], good_parity[i]);
  }
  const bytes was = data;
  const auto n = code::decode(room(data), parity.as_span());
  if (errors <= T) {
    RELOCO_FUZZ_CHECK_OK(n);
    RELOCO_FUZZ_CHECK(*n == errors && data == good && parity == good_parity);
  } else if (!n) {
    RELOCO_FUZZ_CHECK(data == was);
  } else {
    RELOCO_FUZZ_CHECK(*n <= T);
    code::encode(room(data), parity.as_span());
    RELOCO_FUZZ_CHECK_OK(code::decode(room(data), parity.as_span()));
  }
}

void erasures(const bytes &data, const std::vector<flip> &flips, std::size_t count) {
  constexpr std::size_t spare = 4;
  const std::size_t total = count + spare;
  const std::size_t size = std::min<std::size_t>(data.size() / count, 200);
  std::vector<bytes> blocks;
  for (std::size_t i = 0; i < total; ++i) {
    blocks.emplace_back(size);
    if (i < count) {
      std::copy_n(data.begin() + static_cast<std::ptrdiff_t>(i * size), size, blocks[i].begin());
    }
  }
  std::vector<span<std::byte>> views;
  for (bytes &b : blocks) {
    views.push_back(room(b));
  }
  const span<const span<std::byte>> all(views.data(), views.size());
  reloco::erasure_encode(all, count);
  const std::vector<bytes> good = blocks;
  std::set<std::size_t> gone;
  for (const flip &f : flips) {
    if (gone.size() < spare) {
      gone.insert(f.at % total);
    }
  }
  const std::vector<std::size_t> lost(gone.begin(), gone.end());
  for (const std::size_t i : lost) {
    std::fill(blocks[i].begin(), blocks[i].end(), std::byte{0xEE});
  }
  reloco::erasure_workspace<spare> work;
  RELOCO_FUZZ_CHECK_OK(reloco::erasure_rebuild(all, count, span<const std::size_t>(lost.data(), lost.size()), work));
  RELOCO_FUZZ_CHECK(blocks == good);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 4096) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  const unsigned what = in.take_byte();
  std::vector<flip> flips(in.take_byte() % 40U);
  for (flip &f : flips) {
    f.at = in.take_u16();
    f.by = static_cast<std::byte>(in.take_byte());
  }
  const auto rest = in.bytes();
  const bytes given(rest.begin(), rest.end());
  switch (what % 6U) {
  case 0:
    reed_solomon<8>(given, flips, what / 6U);
    break;
  case 1:
    reed_solomon<32>(given, flips, what / 6U);
    break;
  case 2:
    bch<8, 3>(given, flips);
    break;
  case 3:
    bch<13, 8>(given, flips);
    break;
  case 4:
    erasures(given, flips, what / 6U % 20U + 1U);
    break;
  default: {
    std::uint64_t word = 0;
    for (const std::byte b : given) {
      word = word * 31U + std::to_integer<std::uint64_t>(b);
    }
    std::uint64_t got = word;
    std::uint8_t check = reloco::secded_encode(word);
    const std::uint8_t good = check;
    std::set<std::size_t> bits;
    for (const flip &f : flips) {
      if (bits.size() < what / 6U % 3U) {
        bits.insert(f.at % 72U);
      }
    }
    for (const std::size_t b : bits) {
      if (b < 64) {
        got ^= std::uint64_t{1} << b;
      } else {
        check = static_cast<std::uint8_t>(check ^ 1U << (b - 64U));
      }
    }
    const auto state = reloco::secded_decode(got, check);
    RELOCO_FUZZ_CHECK(state == (bits.empty()       ? reloco::secded_state::good
                                : bits.size() == 1 ? reloco::secded_state::corrected
                                                   : reloco::secded_state::damaged));
    RELOCO_FUZZ_CHECK(bits.size() == 2 || (got == word && check == good));
  }
  }
  return 0;
}
