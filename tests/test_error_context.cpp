// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "reloco/error_context.hpp"

#include <gtest/gtest.h>

#include <string>

using namespace reloco;

namespace {
std::string render(const error_chain<2> &chain) {
  std::string out;
  sink s;
  s.ctx = &out;
  s.write_fn = [](void *ctx, string_view sv) noexcept {
    static_cast<std::string *>(ctx)->append(sv.data(), sv.size());
  };
  chain.write_to(s);
  return out;
}

result<int> parse(bool ok) {
  if (!ok) {
    return unexpected(error::invalid_argument);
  }
  return 7;
}

chained_result<int, 2> read_header(bool ok) { return with_context<2>(parse(ok), "reading header"); }
chained_result<int, 2> load(bool ok) { return with_context(read_header(ok), "loading config"); }
} // namespace

TEST(ErrorContextTest, NotesAccumulateNewestFirstAndSuccessPassesThrough) {
  auto good = load(true);
  ASSERT_TRUE(good.has_value());
  EXPECT_EQ(good.value(), 7);

  auto bad = load(false);
  ASSERT_FALSE(bad.has_value());
  const auto &chain = bad.error();
  EXPECT_EQ(chain.code(), error::invalid_argument);
  ASSERT_EQ(chain.size(), 2u);
  EXPECT_STREQ(chain.note(0), "loading config");
  EXPECT_STREQ(chain.note(1), "reading header");
  EXPECT_FALSE(chain.truncated());
  EXPECT_EQ(render(chain),
            "error " + std::to_string(static_cast<int>(error::invalid_argument)) + ": loading config: reading header");
}

TEST(ErrorContextTest, FullChainDropsOldestNoteAndFlagsTruncation) {
  error_chain<2> chain(error::out_of_range);
  chain.with_context("a").with_context("b").with_context("c");
  ASSERT_EQ(chain.size(), 2u);
  EXPECT_STREQ(chain.note(0), "c");
  EXPECT_STREQ(chain.note(1), "b");
  EXPECT_TRUE(chain.truncated());
  EXPECT_EQ(static_cast<error>(chain), error::out_of_range);
}

TEST(ErrorContextTest, ErrorConvertsImplicitlyAndVoidResultsWork) {
  chained_result<void> r = unexpected(error::already_exists);
  ASSERT_FALSE(r.has_value());
  EXPECT_EQ(r.error().size(), 0u);

  result<void> ok;
  EXPECT_TRUE(with_context(std::move(ok), "noop").has_value());
}
