// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// text_map.hpp against std::map: adding, removing and all kinds of looking up, with keys from the input.

#include "fuzz_common.hpp"

#include <reloco/text_map.hpp>

#include <algorithm>
#include <map>
#include <string>

namespace {

using reloco::string_view;
using model_type = std::map<std::string, unsigned>;

std::string str(string_view v) { return std::string(v.begin(), v.end()); }
bool begins(const std::string &s, const std::string &with) { return s.compare(0, with.size(), with) == 0; }

/** @brief Whether a range has just what comes from @p at on in the model, up to @p end. */
template <typename Range>
void check_range(const Range &r, model_type::const_iterator at, model_type::const_iterator end) {
  for (const auto e : r) {
    RELOCO_FUZZ_CHECK(at != end && str(e.key) == at->first && e.value == at->second);
    ++at;
  }
  RELOCO_FUZZ_CHECK(at == end);
}

void check_queries(const reloco::text_map<unsigned> &m, const model_type &model, const std::string &q) {
  const string_view v(q.data(), q.size());
  const auto exact = model.find(q);
  const auto found = m.find(v);
  RELOCO_FUZZ_CHECK(found.has_value() == (exact != model.end()) && (!found || *found == exact->second));
  std::string all;
  std::string expected;
  for (std::size_t n = 0; n <= q.size(); ++n) {
    if (const auto i = model.find(q.substr(0, n)); i != model.end()) {
      expected += i->first + "|";
    }
  }
  m.for_each_prefix(v, [&all](const auto &e) noexcept { all += str(e.key) + "|"; });
  RELOCO_FUZZ_CHECK(all == expected);
  const auto low = model.lower_bound(q);
  check_range(m.from(v), low, model.end());
  auto end = low;
  while (end != model.end() && begins(end->first, q)) {
    ++end;
  }
  check_range(m.with_prefix(v), low, end);
  const auto completed = m.completion(v);
  RELOCO_FUZZ_CHECK(completed.has_value() == (low != end));
  if (completed) {
    const std::string &last = std::prev(end)->first;
    std::size_t n = 0;
    while (n < std::min(low->first.size(), last.size()) && low->first[n] == last[n]) {
      ++n;
    }
    RELOCO_FUZZ_CHECK(str(*completed) == last.substr(0, n));
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size); // gives 0 once it has ended
  reloco::text_map<unsigned> m;
  model_type model;
  std::string key;
  for (unsigned step = 0; step < size && step < 200; ++step) {
    // The next key goes on somewhere in the last one.
    const unsigned what = in.take_byte();
    key.resize(std::min<std::size_t>(key.size(), what >> 4U));
    for (unsigned n = what >> 2U & 3U; n != 0; --n) {
      key += static_cast<char>(in.take_byte());
    }
    const string_view v(key.data(), key.size());
    switch (what & 3U) {
    case 0:
    case 1:
      RELOCO_FUZZ_CHECK(m.try_insert(v, step).has_value() == model.emplace(key, step).second);
      break;
    case 2:
      RELOCO_FUZZ_CHECK(m.erase(v) == (model.erase(key) != 0));
      break;
    default:
      if (key.size() > 2) {
        std::size_t n = 0;
        for (auto i = model.lower_bound(key); i != model.end() && begins(i->first, key); ++n) {
          i = model.erase(i);
        }
        RELOCO_FUZZ_CHECK(m.erase_prefix(v) == n);
      }
      break;
    }
    RELOCO_FUZZ_CHECK(m.size() == model.size());
    check_queries(m, model, key);
  }
  check_range(m, model.begin(), model.end());
  return 0;
}
