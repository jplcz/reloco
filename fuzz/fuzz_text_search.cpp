// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// text_search.hpp and suffix_array.hpp: all of them find what a search that tries every place finds.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/suffix_array.hpp>
#include <reloco/text_search.hpp>

#include <cstdint>

namespace {

using reloco::string_view;

std::size_t slowly(string_view text, string_view what, std::size_t from) {
  for (; what.size() <= text.size() && from <= text.size() - what.size(); ++from) {
    if (text.substr(from, what.size()) == what) {
      return from;
    }
  }
  return string_view::npos;
}

struct checker {
  string_view text;
  reloco::span<const string_view> words;
  std::size_t count{0};
  void operator()(const reloco::pattern_match &m) noexcept {
    ++count;
    RELOCO_FUZZ_CHECK(m.end <= text.size() && m.begin < m.end);
    const auto at = static_cast<std::size_t>(m.begin);
    RELOCO_FUZZ_CHECK(text.substr(at, static_cast<std::size_t>(m.end - m.begin)) == words[m.pattern]);
  }
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  reloco::array<std::size_t, 4> sizes{};
  for (std::size_t &s : sizes) {
    s = in.take_byte() % 16U;
  }
  const string_view all(in.bytes().as_chars());
  const string_view rest = all.substr(0, all.size() < 512 ? all.size() : 512);
  reloco::array<string_view, 4> words{};
  std::size_t used = 0;
  std::size_t at = 0;
  for (const std::size_t s : sizes) {
    const string_view word = rest.substr(at < rest.size() ? at : rest.size(), s);
    at += word.size();
    if (!word.empty() && !words.as_span().first(used).contains(word)) {
      words[used++] = word;
    }
  }
  const string_view text = rest.substr(at);

  std::size_t places = 0;
  std::size_t first = string_view::npos;
  static reloco::array<std::uint32_t, 512> order;
  static reloco::array<std::uint32_t, 1536> memory;
  const auto index = reloco::suffix_array::try_create(text, order.as_span(), memory.as_span());
  RELOCO_FUZZ_CHECK(index);
  for (const string_view word : words.as_span().first(used)) {
    const reloco::substring_finder finder(word);
    std::size_t here = 0;
    for (std::size_t from = 0; from <= text.size();) {
      const std::size_t expected = slowly(text, word, from);
      RELOCO_FUZZ_CHECK(finder.find(text, from) == expected);
      if (expected == string_view::npos) {
        break;
      }
      first = expected < first ? expected : first;
      ++here;
      from = expected + 1;
    }
    places += here;
    RELOCO_FUZZ_CHECK(index->find(word).size() == here);
  }
  static reloco::pattern_storage<64> nodes;
  const auto set = reloco::pattern_set::try_create(words.as_span().first(used), nodes.rooms());
  RELOCO_FUZZ_CHECK(set);
  checker check{text, words.as_span().first(used)};
  set->search(text, check);
  RELOCO_FUZZ_CHECK(check.count == places);
  const auto m = set->find(text);
  RELOCO_FUZZ_CHECK(m ? m->begin == first : first == string_view::npos);
  return 0;
}
