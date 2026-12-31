// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// sftp.hpp, with a server that has its files in memory.

#include "sftp_test_server.hpp"

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/optional.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace {

using namespace sftp_test;
using reloco::array;
using reloco::error;

/** @brief A client and a server; what goes from one to the other comes in pieces of @p piece bytes. */
class session {
public:
  explicit session(std::size_t piece = 1000, bool extended = true, std::size_t room = sftp::client::min_room)
      : in_(room), out_(room), piece_(piece), files(in_, out_) {
    other.extended = extended;
    EXPECT_EQ(files.send(sftp::real_path(".")).error(), error::invalid_state); // not yet
    EXPECT_TRUE(files.start());
    EXPECT_FALSE(files.start());
    EXPECT_FALSE(carry().has_value());
    EXPECT_TRUE(files.is_ready());
  }
  session(const session &) = delete;
  session &operator=(const session &) = delete;
  ~session() = default;

  /** @brief Makes a request, and gives what comes of it to @p then. */
  template <typename Request, typename Then> void ask(const Request &request, Then then) {
    const auto id = files.send(request);
    ASSERT_TRUE(id);
    const auto r = carry();
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->id, *id);
    then(request.answer_of(*r));
  }
  /** @brief The error of a request without another answer. */
  template <typename Request> reloco::optional<error> done(const Request &request) {
    reloco::optional<error> why;
    ask(request, [&why](const auto &a) {
      if (!a) {
        why = a.error();
      }
    });
    return why;
  }
  sftp::handle open(const sftp::open &request) {
    sftp::handle h;
    ask(request, [&h](const auto &a) {
      ASSERT_TRUE(a);
      h = *a;
    });
    return h;
  }

private:
  /** @brief Brings all there is to the server, and back until there is an answer. */
  reloco::optional<sftp::reply> carry() {
    while (!files.output().empty()) {
      const std::size_t n = std::min(files.output().size(), piece_);
      other.hear(files.output().first(n));
      files.sent(n);
    }
    while (at_ < other.said.size()) {
      const auto rest = span<const std::byte>(other.said).subspan(at_);
      at_ += files.accept(rest.first(std::min(rest.size(), piece_)));
      const auto r = files.next();
      EXPECT_TRUE(r);
      if (!r || r->has_value()) {
        return r ? *r : reloco::nullopt;
      }
    }
    return reloco::nullopt;
  }
  bytes in_;
  bytes out_;
  std::size_t piece_;
  std::size_t at_{0};

public:
  server other;
  sftp::client files;
};

class Sftp : public ::testing::TestWithParam<std::size_t> {};
INSTANTIATE_TEST_SUITE_P(BytesAtOnce, Sftp, ::testing::Values(1, 7, 1000));

TEST_P(Sftp, WritesAndReads) {
  session s(GetParam());
  bytes much;
  for (unsigned i = 0; i < 3000; ++i) {
    much.push_back(static_cast<std::byte>(i * 7U & 0xFFU));
  }
  const sftp::handle to = s.open(sftp::open("new", sftp::open_flags::replace));
  EXPECT_LT(s.files.max_write(), sftp::client::min_room);
  EXPECT_EQ(s.files.send(sftp::write(to, 0, much)).error(), error::message_too_large);
  for (std::size_t at = 0; at < much.size();) {
    const std::size_t n = std::min(s.files.max_write(), much.size() - at);
    EXPECT_EQ(s.done(sftp::write(to, at, span<const std::byte>(much).subspan(at, n))), reloco::nullopt);
    at += n;
  }
  EXPECT_EQ(s.done(sftp::sync(to)), reloco::nullopt);
  EXPECT_EQ(s.done(sftp::close(to)), reloco::nullopt);
  EXPECT_EQ(s.other.files["new"], much);

  const sftp::handle from = s.open(sftp::open("new"));
  bytes got;
  array<std::byte, 900> room{};
  for (bool end = false; !end;) {
    std::size_t count = 0;
    s.ask(sftp::read(from, got.size(), room.as_span()), [&count](const reloco::result<std::size_t> &n) {
      ASSERT_TRUE(n);
      count = *n;
    });
    append(got, room.as_span().first(count));
    end = count == 0;
  }
  EXPECT_EQ(got, much);
}
TEST_P(Sftp, NamesAndWhatTheyAre) {
  session s(GetParam());
  for (char name = 'a'; name <= 'e'; ++name) {
    s.other.files[std::string(1, name)] = to_bytes("text");
  }
  const sftp::handle all = [&s] {
    sftp::handle h;
    s.ask(sftp::open_directory("/"), [&h](const auto &a) {
      ASSERT_TRUE(a);
      h = *a;
    });
    return h;
  }();
  std::string names;
  for (bool end = false; !end;) {
    s.ask(sftp::read_directory(all), [&](const reloco::result<sftp::entries> &some) {
      ASSERT_TRUE(some);
      sftp::entries list = *some;
      end = list.empty();
      for (auto e = list.next(); e && e->has_value(); e = list.next()) {
        names += text_of((*e)->name);
        EXPECT_EQ((*e)->line, "-rw-r--r--");
        EXPECT_TRUE((*e)->what.is_file());
      }
    });
  }
  EXPECT_EQ(names, "abcde");

  s.ask(sftp::stat("a"), [](const reloco::result<sftp::attributes> &a) {
    ASSERT_TRUE(a);
    EXPECT_EQ(a->size, 4U);
    EXPECT_EQ(a->mode, 0100644U);
    EXPECT_EQ(a->modified, 6U);
    EXPECT_FALSE(a->user.has_value());
    EXPECT_FALSE(a->is_directory());
  });
  s.ask(sftp::real_path("."), [](const reloco::result<string_view> &p) { EXPECT_EQ(*p, "/home/me"); });
}
TEST(SftpErrors, AreTold) {
  session s;
  s.other.files["a"] = to_bytes("1");
  s.other.files["b"] = to_bytes("2");
  EXPECT_EQ(s.done(sftp::open("none")), error::not_found);
  EXPECT_EQ(s.done(sftp::remove("none")), error::not_found);
  EXPECT_EQ(s.done(sftp::make_directory("d")), error::unsupported_operation);
  EXPECT_EQ(s.done(sftp::rename("a", "b")), error::io_error);
  EXPECT_EQ(s.done(sftp::rename("a", "b", true)), reloco::nullopt);
  EXPECT_EQ(s.other.files["b"], to_bytes("1"));
  const auto id = s.files.send(sftp::stat("none"));
  ASSERT_TRUE(id);
}
TEST(SftpErrors, WhatTheServerCannot) {
  session s(1000, false);
  EXPECT_FALSE(s.files.can().replaces);
  EXPECT_EQ(s.files.send(sftp::rename("a", "b", true)).error(), error::unsupported_operation);
  EXPECT_EQ(s.files.send(sftp::sync(sftp::handle())).error(), error::unsupported_operation);
}
void carry(sftp::client &files, server &other) {
  other.hear(files.output());
  const std::size_t n = files.output().size();
  files.sent(n);
}
TEST(SftpErrors, ManyRequestsAtOnce) {
  bytes in(sftp::client::min_room);
  bytes out(sftp::client::min_room);
  sftp::client files(in, out);
  server other;
  other.files["a"] = to_bytes("text");
  ASSERT_TRUE(files.start());
  carry(files, other);
  EXPECT_EQ(files.accept(other.said), other.said.size());
  ASSERT_TRUE(files.next());
  other.said.clear();
  std::uint32_t sent = 0;
  auto id = files.send(sftp::stat("a"));
  while (id) {
    sent = *id;
    id = files.send(sftp::stat("a"));
  }
  EXPECT_EQ(id.error(), error::busy);
  EXPECT_GT(sent, 30U);
  carry(files, other);
  std::uint32_t got = 0;
  for (std::size_t at = 0; at < other.said.size();) {
    at += files.accept(span<const std::byte>(other.said).subspan(at));
    for (auto r = files.next(); r && r->has_value(); r = files.next()) {
      EXPECT_EQ((*r)->id, ++got);
    }
  }
  EXPECT_EQ(got, sent);
}

reloco::optional<error> after(std::initializer_list<unsigned> said) {
  bytes in(sftp::client::min_room);
  bytes out(sftp::client::min_room);
  sftp::client files(in, out);
  EXPECT_TRUE(files.start());
  bytes b;
  for (const unsigned v : said) {
    b.push_back(static_cast<std::byte>(v));
  }
  EXPECT_EQ(files.accept(b), b.size());
  reloco::optional<error> why;
  if (const auto r = files.next(); !r) {
    why = r.error();
  }
  return why;
}
TEST(SftpErrors, WhatIsNoSftp) {
  EXPECT_EQ(after({0, 0, 0, 5, 2, 0, 0, 0, 3}), reloco::nullopt);
  EXPECT_EQ(after({0, 0, 0, 5, 2, 0, 0, 0}), reloco::nullopt);
  EXPECT_EQ(after({0, 0, 0, 5, 2, 0, 0, 0, 4}), error::protocol_not_supported);
  EXPECT_EQ(after({0, 0, 0, 5, 101, 0, 0, 0, 3}), error::bad_message);
  EXPECT_EQ(after({0, 0, 0, 4, 2, 0, 0, 0}), error::bad_message);
  EXPECT_EQ(after({'H', 'e', 'l', 'l', 'o'}), error::message_too_large);
}

} // namespace
