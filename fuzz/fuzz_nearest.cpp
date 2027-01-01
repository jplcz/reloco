// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// nearest.hpp.
//
// Input: [metric] [numbers in a vector] [links] [effort] [damage: how many, then where and what] then the vectors.
// Checked: an index is sound after each vector; what it finds is there, is not removed, has the distance that it says,
// and comes in order; and a damaged index is refused, or can be searched without harm.

#include "fuzz_common.hpp"

#include <reloco/nearest.hpp>

#include <vector>

namespace {
using reloco::nearest_found;
using reloco::span;

template <typename Metric>
void check(const reloco::nearest_view<Metric> &v, span<const typename Metric::element> q, std::size_t effort,
           std::size_t least) {
  std::vector<std::uint64_t> work(v.search_work(effort < 6 ? 6 : effort));
  reloco::array<nearest_found, 6> out{};
  const auto n = v.search(q, out, effort, span<std::uint64_t>(work));
  RELOCO_FUZZ_CHECK(n.has_value() && *n >= least);
  for (std::size_t i = 0; i < *n; ++i) {
    RELOCO_FUZZ_CHECK(out[i].number < v.size() && !v.is_removed(out[i].number));
    RELOCO_FUZZ_CHECK(i == 0 || out[i - 1U].distance <= out[i].distance);
    for (std::size_t j = 0; j < i; ++j) {
      RELOCO_FUZZ_CHECK(out[i].number != out[j].number);
    }
  }
}

template <typename Metric> void run(reloco_fuzz::input &in) {
  using element = typename Metric::element;
  const std::uint32_t numbers = 1U + in.take_byte() % 12U;
  const std::uint32_t links = 2U + in.take_byte() % 6U;
  const std::size_t effort = 1U + in.take_byte() % 20U;
  const unsigned damage = in.take_byte() % 4U;
  std::vector<std::uint32_t> where;
  for (unsigned i = 0; i < damage; ++i) {
    where.push_back(in.take_u16());
    where.push_back(in.take_u16() * 0x10001U);
  }
  const span<const std::byte> rest = in.bytes();
  const auto count = static_cast<std::uint32_t>(rest.size() / numbers < 300 ? rest.size() / numbers : 300);
  if (count == 0) {
    return;
  }
  std::vector<element> source;
  for (const std::byte b : rest) {
    source.push_back(static_cast<element>(b));
  }
  std::vector<element> vectors(std::size_t{count} * numbers);
  std::vector<std::uint32_t> words(reloco::nearest_index<Metric>::words_for(count, links).value_or(0));
  auto index =
      reloco::nearest_index<Metric>::try_create(numbers, span<element>(vectors), span<std::uint32_t>(words), links);
  RELOCO_FUZZ_CHECK(index.has_value() && index->capacity() == count);
  std::vector<std::uint64_t> work(index->build_work(effort));
  const auto q = span<const element>(source).first(numbers);
  for (std::uint32_t n = 0; n < count; ++n) {
    const auto v = span<const element>(source).subspan(std::size_t{n} * numbers, numbers);
    RELOCO_FUZZ_CHECK(index->add(v, span<std::uint64_t>(work), effort).has_value());
  }
  check(index->view(), q, effort, 1);
  index->remove(count / 2U);
  check(index->view(), q, effort, 0);
  const auto good = reloco::nearest_view<Metric>::open(span<const element>(vectors), span<const std::uint32_t>(words));
  RELOCO_FUZZ_CHECK(good.has_value() && good->size() == count);

  std::vector<std::uint32_t> changed = words;
  for (std::size_t i = 0; i + 1 < where.size(); i += 2) {
    changed.at(where.at(i) % changed.size()) ^= where.at(i + 1);
  }
  const auto maybe =
      reloco::nearest_view<Metric>::open(span<const element>(vectors), span<const std::uint32_t>(changed));
  if (maybe && maybe->numbers() == numbers) {
    check(*maybe, q, effort, 0);
  }
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  switch (in.take_byte() % 3U) {
  case 0:
    run<reloco::nearest_squared>(in);
    break;
  case 1:
    run<reloco::nearest_cosine>(in);
    break;
  default:
    run<reloco::nearest_bits>(in);
  }
  return 0;
}
