// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "reloco/error_context.hpp"

#include <gtest/gtest.h>

#include <string>

using namespace reloco;

namespace {
std::string render(const error_chain<2> &chain) {
  RELOCO_UNSAFE(
      "test code: casts recover the type the test stored; pointer fields are set to live objects the test made; "
      "pointers and iterators passed come from the same live container; pointers point at live objects the test made") {
    std::string out;
    sink s;
    s.ctx = &out;
    s.write_fn = [](void *ctx, string_view sv) noexcept {
      static_cast<std::string *>(ctx)->append(sv.data(), sv.size());
    };
    chain.write_to(s);
    return out;
  }
}

result<int> parse(bool ok) {
  if (!ok) {
    return reloco::unexpected(error::invalid_argument);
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
  EXPECT_EQ(render(chain), "error invalid_argument: loading config: reading header");
  EXPECT_STREQ(error_name(error::page_fault), "page_fault");
  EXPECT_STREQ(error_name(error::connection_refused), "connection_refused");
  EXPECT_STREQ(error_name(error::bad_message), "bad_message");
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
  chained_result<void> r = reloco::unexpected(error::already_exists);
  ASSERT_FALSE(r.has_value());
  EXPECT_EQ(r.error().size(), 0u);

  result<void> ok;
  EXPECT_TRUE(with_context(std::move(ok), "noop").has_value());
}

namespace {
chained_result<int, 3> member_style(bool ok) { return parse(ok).context("parsing"); }

#if defined(__GNUC__) || defined(__clang__) // RELOCO_TRY_CTX needs GNU statement expressions.
chained_result<int, 2> try_style(bool ok) {
  int v = RELOCO_TRY_CTX("reading value", parse(ok));
  return v + 1;
}

chained_result<int, 2> try_style_nested(bool ok) {
  int v = RELOCO_TRY_CTX("outer", read_header(ok));
  return v;
}
#endif

chained_result<void, 4> return_if_style(bool ok) {
  RELOCO_RETURN_IF_ERROR_CTX("checking", parse(ok));
  return {};
}
} // namespace

TEST(ErrorContextTest, ContextMemberAndTryMacrosAddNotes) {
  EXPECT_EQ(member_style(true).value(), 7);
  auto m = member_style(false);
  ASSERT_FALSE(m.has_value());
  EXPECT_STREQ(m.error().note(0), "parsing");

#if defined(__GNUC__) || defined(__clang__) // RELOCO_TRY_CTX needs GNU statement expressions.
  EXPECT_EQ(try_style(true).value(), 8);
  auto t = try_style(false);
  ASSERT_FALSE(t.has_value());
  EXPECT_EQ(t.error().code(), error::invalid_argument);
  EXPECT_STREQ(t.error().note(0), "reading value");
#endif

  EXPECT_FALSE(return_if_style(false).has_value());
  EXPECT_TRUE(return_if_style(true).has_value());
}

TEST(ErrorContextTest, ChainsConvertBetweenDepthsKeepingNewestNotes) {
#if defined(__GNUC__) || defined(__clang__) // RELOCO_TRY_CTX needs GNU statement expressions.
  auto nested = try_style_nested(false);
  ASSERT_FALSE(nested.has_value());
  ASSERT_EQ(nested.error().size(), 2u);
  EXPECT_STREQ(nested.error().note(0), "outer");
  EXPECT_STREQ(nested.error().note(1), "reading header");
  EXPECT_FALSE(nested.error().truncated());
#endif

  error_chain<4> wide(error::busy);
  wide.with_context("a").with_context("b").with_context("c");
  error_chain<2> narrow(wide);
  EXPECT_STREQ(narrow.note(0), "c");
  EXPECT_STREQ(narrow.note(1), "b");
  EXPECT_TRUE(narrow.truncated());
}
