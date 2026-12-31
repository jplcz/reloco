// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// io/http_files.hpp: files sent and downloaded, in memory and over sockets. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include "scoped_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/cell.hpp>
#include <reloco/io/coroutine.hpp>
#include <reloco/io/http_files.hpp>
#include <reloco/io/memory_stream.hpp>
#include <reloco/io/platform.hpp>

#if RELOCO_IO_HAS_FILES && RELOCO_IO_HAS_DEFAULT_PLATFORM && RELOCO_IO_HAS_SOCKETS

#include <atomic>
#include <cstdio>
#include <string>
#include <utility>

namespace {

namespace http = reloco::http;
namespace io = reloco::io;
namespace net = reloco::net;
using reloco::array;
using reloco::duration;
using reloco::error;
using reloco::fd_open_options;
using reloco::result;
using reloco::span;
using reloco::string_view;
using reactor = io::reactor;
using stream = io::memory_stream<reactor>;
using server = io::http_server_connection<stream>;
using client = io::http_client_connection<stream>;

std::string str(string_view s) {
  RELOCO_UNSAFE("test code: a string of a live view") { return {s.begin(), s.end()}; }
}
string_view sv(const std::string &s RELOCO_LIFETIMEBOUND) {
  RELOCO_UNSAFE("test code: a view of a live string") { return {s.data(), s.size()}; }
}
std::string pattern(std::size_t size) {
  std::string s;
  for (std::size_t i = 0; i < size; ++i) {
    s.push_back(static_cast<char>('a' + (i * 7 + i / 300) % 26));
  }
  return s;
}

class IoHttpFiles : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_TRUE(pool.start(2));
    ASSERT_TRUE(r.open());
  }
  void TearDown() override {
    RELOCO_UNSAFE("test code: C functions on live strings") {
      (void)std::remove((base + "a").c_str());
      (void)std::remove((base + "b").c_str());
    }
  }
  [[nodiscard]] io::file open(const char *name, bool fresh) const {
    auto o = fresh ? fd_open_options::create_truncate() : fd_open_options::read_only();
    o.read = true;
    auto path = reloco::string::try_create(sv(base + name));
    auto f = io::file::open(*path, o);
    EXPECT_TRUE(f);
    return std::move(f).value();
  }
  [[nodiscard]] io::http_file served(const std::string &content) const {
    const io::file f = open("a", true);
    EXPECT_EQ(f.write_at(0, sv(content).as_bytes()).value_or(0), content.size());
    auto h = io::http_file::from(open("a", false));
    EXPECT_TRUE(h);
    return std::move(h).value();
  }
  static std::string content_of(const io::file &f) {
    std::string out;
    array<std::byte, 4096> buf{};
    for (;;) {
      const auto n = f.read_at(out.size(), buf.as_span());
      if (!n || *n == 0) {
        return out;
      }
      out += str(string_view::from_bytes(buf.as_span().first(*n)));
    }
  }
  /** The whole answer to @p request. */
  std::string ask(const io::http_file &f, const std::string &request, const test_cell<result<void>> &sent) const {
    io::memory_stream_pair<reactor> pair(r);
    EXPECT_TRUE(pair.open(500));
    const stream here = pair.first();
    const stream there = pair.second();
    io::http_server_options o;
    o.idle = duration::from_millis(100);
    const array<http::header, 1> headers{{{"Content-Type", "text/plain"}}};
    const once_more answer(r, pool, there, f, headers.as_span(), sent, o);
    answer.serve();
    io::stream_write_operation<stream> write(r);
    io::async_write(write, here, sv(request).as_bytes(), [](result<std::size_t>) noexcept {});
    const reader in{r, here};
    in.next();
    EXPECT_TRUE(r.run());
    std::string got = *in.got;
    for (std::size_t at = 0; (at = got.find("Date: ")) != std::string::npos;) {
      got.erase(at, got.find('\n', at) + 1 - at);
    }
    return got;
  }
  /** Answers with a file, and then waits for another request. */
  struct once_more {
    once_more(const reactor &on RELOCO_LIFETIMEBOUND, const io::blocking_pool &pool RELOCO_LIFETIMEBOUND,
              const stream &s RELOCO_LIFETIMEBOUND, const io::http_file &file RELOCO_LIFETIMEBOUND,
              span<const http::header> h RELOCO_LIFETIMEBOUND, const test_cell<result<void>> &out RELOCO_LIFETIMEBOUND,
              const io::http_server_options &o)
        : there(s), f(file), headers(h), sent(out), c(o), sender(on, pool, buffer->as_span()) {
      EXPECT_TRUE(c->open(on, s));
    }
    void serve() const {
      c->start_next([this](result<bool> more) noexcept {
        ASSERT_TRUE(more && *more);
        sender->start(*c, f, headers, [this](result<void> done) noexcept {
          *sent = done;
          c->start_next([this](result<bool>) noexcept { there.close(); });
        });
      });
    }
    const stream &there;
    const io::http_file &f;
    span<const http::header> headers;
    const test_cell<result<void>> &sent;
    test_cell<array<std::byte, 700>> buffer{};
    test_cell<server> c;
    test_cell<io::http_file_sender<server>> sender;
  };
  struct reader {
    reader(const reactor &on RELOCO_LIFETIMEBOUND, const stream &s RELOCO_LIFETIMEBOUND) : from(s), read(on) {}
    void next() const {
      io::async_read_some(*read, from, piece->as_span(), [this](result<std::size_t> n) noexcept {
        if (!n || *n == 0) {
          from.close();
          return;
        }
        *got += str(string_view::from_bytes(piece->as_span().first(*n)));
        next();
      });
    }
    const stream &from;
    const test_cell<std::string> got{};
    test_cell<array<std::byte, 256>> piece{};
    test_cell<io::stream_read_some_operation<stream>> read;
  };

  static std::string test_name() {
    RELOCO_UNSAFE("test code: gtest's own objects") {
      return ::testing::UnitTest::GetInstance()->current_test_info()->name();
    }
  }
  const std::string base = ::testing::TempDir() + "reloco_http_files_" + test_name() + "_";
  io::blocking_pool pool;
  reactor r;
};

TEST_F(IoHttpFiles, Sends) {
  const std::string content = pattern(5000);
  const io::http_file f = served(content);
  const std::string tag = str(f.facts().etag);
  const std::string known =
      "ETag: " + tag + "\r\nLast-Modified: " + str(f.facts().modified->to_http_date().view()) + "\r\n";
  const test_cell<result<void>> sent{};
  EXPECT_EQ(ask(f, "GET /a HTTP/1.1\r\nHost: a\r\n\r\n", sent),
            "HTTP/1.1 200 OK\r\n" + known +
                "Accept-Ranges: bytes\r\nContent-Type: text/plain\r\nContent-Length: 5000\r\n\r\n" + content);
  EXPECT_TRUE(*sent);
  EXPECT_EQ(ask(f, "HEAD /a HTTP/1.1\r\nHost: a\r\n\r\nHEAD /a HTTP/1.1\r\n", sent),
            "HTTP/1.1 200 OK\r\n" + known +
                "Accept-Ranges: bytes\r\nContent-Type: text/plain\r\nContent-Length: 5000\r\n\r\n"
                "HTTP/1.1 408 Request Timeout\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
  EXPECT_TRUE(*sent);
  EXPECT_EQ(ask(f, "GET /a HTTP/1.1\r\nHost: a\r\nRange: bytes=4000-\r\nIf-Range: " + tag + "\r\n\r\n", sent),
            "HTTP/1.1 206 Partial Content\r\n" + known +
                "Accept-Ranges: bytes\r\nContent-Range: bytes 4000-4999/5000\r\nContent-Type: text/plain\r\n"
                "Content-Length: 1000\r\n\r\n" +
                content.substr(4000));
  EXPECT_EQ(ask(f, "GET /a HTTP/1.1\r\nHost: a\r\nRange: bytes=5000-\r\n\r\n", sent),
            "HTTP/1.1 416 Range Not Satisfiable\r\n" + known +
                "Content-Range: bytes */5000\r\nContent-Type: text/plain\r\nContent-Length: 0\r\n\r\n");
  EXPECT_EQ(ask(f, "GET /a HTTP/1.1\r\nHost: a\r\nIf-None-Match: " + tag + "\r\n\r\n", sent),
            "HTTP/1.1 304 Not Modified\r\n" + known + "Content-Type: text/plain\r\n\r\n");
  EXPECT_TRUE(*sent);
}
TEST_F(IoHttpFiles, EmptyOnes) {
  const io::http_file f = served("");
  const test_cell<result<void>> sent{};
  const std::string got = ask(f, "GET /a HTTP/1.1\r\nHost: a\r\nRange: bytes=0-\r\n\r\n", sent);
  EXPECT_EQ(got.rfind("HTTP/1.1 416 ", 0), 0U) << got;
  EXPECT_NE(ask(f, "GET /a HTTP/1.1\r\nHost: a\r\n\r\n", sent).find("Content-Length: 0\r\n"), std::string::npos);
  EXPECT_TRUE(*sent);
}
TEST_F(IoHttpFiles, AFileThatBecomesShorterIsCutOff) {
  const io::http_file f = served(pattern(5000));
  {
    auto o = fd_open_options::create_truncate();
    auto path = reloco::string::try_create(sv(base + "a"));
    ASSERT_TRUE(io::file::open(*path, o));
  }
  const test_cell<result<void>> sent{};
  const std::string got = ask(f, "GET /a HTTP/1.1\r\nHost: a\r\n\r\nGET /b HTTP/1.1\r\nHost: a\r\n\r\n", sent);
  EXPECT_FALSE(*sent);
  EXPECT_EQ(got.find("HTTP/1.1", 1), std::string::npos); // no second answer
}

/** Serves a file once, or only the first bytes of it. */
class once {
public:
  once(const reactor &r RELOCO_LIFETIMEBOUND, const io::blocking_pool &pool RELOCO_LIFETIMEBOUND,
       const stream &s RELOCO_LIFETIMEBOUND, const io::http_file &f RELOCO_LIFETIMEBOUND,
       string_view first RELOCO_LIFETIMEBOUND)
      : s_(s), f_(f), first_(first), sender_(r, pool, buffer_->as_span()) {
    EXPECT_TRUE(c_->open(r, s));
  }
  void serve() const {
    c_->start_next([this](result<bool> more) noexcept {
      ASSERT_TRUE(more && *more);
      if (first_.empty()) {
        sender_->start(*c_, f_, {}, [this](result<void> r) noexcept {
          EXPECT_TRUE(r);
          status.set(c_->responded());
        });
        return;
      }
      const array<http::header, 1> tag{{{"ETag", f_.facts().etag}}};
      c_->start_response(200, tag.as_span(), f_.facts().size, [this](result<void>) noexcept {
        c_->start_write(first_.as_bytes(), [this](result<void>) noexcept { s_.close(); });
      });
    });
  }
  reloco::cell<bool> status{false};

private:
  const stream &s_;
  const io::http_file &f_;
  string_view first_;
  test_cell<array<std::byte, 900>> buffer_{};
  test_cell<server> c_{io::http_server_options{}};
  test_cell<io::http_file_sender<server>> sender_;
};

/** One attempt to download @p f; the server is cut off after @p first unless that is empty. */
result<void> attempt(const reactor &r, const io::blocking_pool &pool, const io::http_file &f, string_view first,
                     const io::file &to, io::http_download_state &state, std::uint64_t most = UINT64_MAX) {
  io::memory_stream_pair<reactor> pair(r);
  EXPECT_TRUE(pair.open(300));
  const stream here = pair.first();
  const stream there = pair.second();
  const once s(r, pool, there, f, first);
  s.serve();
  const test_cell<result<void>> out{reloco::unexpected(error::timed_out)};
  const test_cell<client> c{io::http_connection_options{}};
  EXPECT_TRUE(c->open(r, here));
  const test_cell<io::http_download<stream>> get{r, pool, most};
  get->start(*c, "example.com", "/a", to, state, [&](result<void> done) noexcept {
    *out = done;
    here.close();
  });
  EXPECT_TRUE(r.run());
  return *out;
}

TEST_F(IoHttpFiles, Downloads) {
  const std::string content = pattern(20'000);
  const io::http_file f = served(content);
  const io::file to = open("b", true);
  io::http_download_state state;
  ASSERT_TRUE(attempt(r, pool, f, {}, to, state));
  EXPECT_TRUE(state.complete);
  EXPECT_EQ(state.status, 200U);
  EXPECT_EQ(content_of(to), content);
  // Again: the server says that there is no more.
  ASSERT_TRUE(attempt(r, pool, f, {}, to, state));
  EXPECT_EQ(state.status, 416U);
  EXPECT_TRUE(state.complete);
}
TEST_F(IoHttpFiles, GoesOnWithADownload) {
  const std::string content = pattern(20'000);
  const io::http_file f = served(content);
  const io::file to = open("b", true);
  io::http_download_state state;
  const std::string first = content.substr(0, 7000);
  EXPECT_FALSE(attempt(r, pool, f, sv(first), to, state));
  EXPECT_FALSE(state.complete);
  EXPECT_GT(state.size, 0U);
  EXPECT_LE(state.size, 7000U);
  EXPECT_EQ(state.total.value_or(0), 20'000U);
  ASSERT_TRUE(attempt(r, pool, f, {}, to, state));
  EXPECT_EQ(state.status, 206U);
  EXPECT_TRUE(state.complete);
  EXPECT_EQ(content_of(to), content);
}
TEST_F(IoHttpFiles, StartsOverIfItIsAnotherVersion) {
  const std::string content = pattern(9000);
  const io::http_file f = served(content);
  const io::file to = open("b", true);
  EXPECT_TRUE(to.write_at(0, string_view("something old and longer than nothing").as_bytes()));
  io::http_download_state state;
  state.size = 30;
  state.validator[0] = '"';
  state.validator[1] = '"';
  state.validator_size = 2;
  ASSERT_TRUE(attempt(r, pool, f, {}, to, state));
  EXPECT_EQ(state.status, 200U);
  EXPECT_EQ(content_of(to), content);
}
TEST_F(IoHttpFiles, DownloadsHaveALimit) {
  const io::http_file f = served(pattern(9000));
  const io::file to = open("b", true);
  io::http_download_state state;
  EXPECT_EQ(attempt(r, pool, f, {}, to, state, 8999).error(), error::file_too_large);
  EXPECT_LE(state.size, 8999U);
}

#if RELOCO_HAS_COROUTINES && RELOCO_IO_HAS_POSIX

/** What the server at @p to answers, until it closes; only the first line and the body. */
std::string fetch(const net::socket_address &to, const std::string &target, const std::string &method = "GET") {
  auto s = net::tcp_stream::connect(to);
  if (!s) {
    return "no connection";
  }
  const std::string request = method + " " + target + " HTTP/1.1\r\nHost: a\r\nConnection: close\r\n\r\n";
  EXPECT_TRUE(s->write_all(sv(request).as_bytes()));
  std::string got;
  array<std::byte, 1024> buf{};
  for (;;) {
    const auto n = s->read(buf.as_span());
    if (!n || *n == 0) {
      break;
    }
    got += str(string_view::from_bytes(buf.as_span().first(*n)));
  }
  const std::string status = got.substr(9, 3);
  const std::size_t body = got.find("\r\n\r\n");
  std::string location;
  if (const std::size_t at = got.find("Location: "); at < body) {
    location = got.substr(at).substr(10);
    location = location.substr(0, location.find('\r')) + " ";
  }
  return status + " " + location + (body == std::string::npos ? "" : got.substr(body + 4));
}

TEST_F(IoHttpFiles, ServesADirectory) {
  namespace posix = reloco::posix;
  const std::string dir = base + "dir";
  RELOCO_UNSAFE("test code: C functions on live strings") {
    const std::string clean = "rm -rf '" + dir + "' && mkdir -p '" + dir + "/sub' '" + dir + "/none' && cd '" + dir +
                              "' && echo root > index.html && echo sub > sub/index.html && echo 'a b' > 'a b.txt' && "
                              "echo secret > .hidden && echo out > '" +
                              base + "a' && ln -s '" + base + "a' outside && mkfifo pipe";
    ASSERT_EQ(std::system(clean.c_str()), 0);
  }
  auto path = reloco::string::try_create(sv(dir));
  auto root = posix::confined_directory::open(*path);
  ASSERT_TRUE(root);
  const io::http_files<reactor> site(r, pool, *root);
  auto l = io::tcp_listen(net::socket_address(net::ipv4_address::loopback(), 0));
  ASSERT_TRUE(l);
  const auto at = l->local_address();
  ASSERT_TRUE(at);
  reactor::cancel_signal shutdown(r);
  auto serving = io::spawn(r, io::serve_http(r, *l, io::http_server_options{}, site, shutdown));
  ASSERT_TRUE(serving);
  std::atomic<bool> asked{false};
  const test_cell<reactor::timer> timer;
  struct stopper {
    const reactor &r;
    const test_cell<reactor::timer> &t;
    const std::atomic<bool> &asked;
    const reactor::cancel_signal &shutdown;
    void wait() const {
      t->on_expiry([this]() noexcept {
        if (asked.load()) {
          shutdown.emit();
        } else {
          wait();
        }
      });
      t->start_after(r, duration::from_millis(5));
    }
  };
  const stopper stop{r, timer, asked, shutdown};
  stop.wait();
  with_threads([&](scoped_threads &asker) {
    asker.spawn([&]() noexcept {
      EXPECT_EQ(fetch(*at, "/"), "200 root\n");
      EXPECT_EQ(fetch(*at, "/index.html?x=1"), "200 root\n");
      EXPECT_EQ(fetch(*at, "/sub/"), "200 sub\n");
      EXPECT_EQ(fetch(*at, "/sub?x=1"), "308 ./sub/?x=1 ");
      EXPECT_EQ(fetch(*at, "//sub"), "308 ./sub/ ");
      EXPECT_EQ(fetch(*at, "/a%20b.txt"), "200 a b\n");
      EXPECT_EQ(fetch(*at, "/a%20b.txt", "HEAD"), "200 ");
      EXPECT_EQ(fetch(*at, "/a%20b.txt", "DELETE"), "405 ");
      for (const string_view target : {string_view("/none/"), string_view("/.hidden"), string_view("/%2ehidden"),
                                       string_view("/sub/../index.html"), string_view("/..%2f..%2fetc/passwd"),
                                       string_view("/outside"), string_view("/pipe"), string_view("/nowhere"),
                                       string_view("/index.html/"), string_view("/%zz"), string_view("/a%00")}) {
        EXPECT_EQ(fetch(*at, str(target)), "404 ") << str(target);
      }
      asked.store(true);
    });
    EXPECT_TRUE(r.run());
  });
  RELOCO_UNSAFE("test code: C functions on live strings") {
    ASSERT_EQ(std::system(("rm -rf '" + dir + "'").c_str()), 0);
  }
}

#endif

} // namespace

#endif
