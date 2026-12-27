// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// uring_stream.hpp, uring_files.hpp and zero-copy sends. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include "scoped_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/cell.hpp>
#include <reloco/io/op.hpp>
#include <reloco/io/uring_files.hpp>
#include <reloco/io/uring_stream.hpp>
#include <reloco/lifetime.hpp>

#if RELOCO_IO_HAS_URING_STREAMS && RELOCO_HAS_POSIX_FD

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

using reloco::error;
using reloco::owned_c_fd;
using reloco::result;
namespace io = reloco::io;
using request = io::uring_request;
using reactor = io::basic_reactor<io::uring_platform>;
using shared_reactor = io::basic_reactor<io::uring_platform, io::multi_threaded>;

template <typename T> error error_of(const result<T> &v) noexcept { return v ? error{} : v.error(); }

reloco::span<std::byte> bytes_of(std::string &s RELOCO_LIFETIMEBOUND) {
  RELOCO_UNSAFE("a string's characters are its size() bytes") {
    return {reinterpret_cast<std::byte *>(s.data()), s.size()};
  }
}
reloco::span<const std::byte> bytes_of(const std::string &s RELOCO_LIFETIMEBOUND) {
  RELOCO_UNSAFE("a string's characters are its size() bytes") {
    return {reinterpret_cast<const std::byte *>(s.data()), s.size()};
  }
}
std::string text_of(const io::uring_buffer &b) {
  const reloco::span<const std::byte> bytes = b.bytes();
  RELOCO_UNSAFE("the span's bytes, read as characters") {
    return std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  }
}

owned_c_fd own(int fd) {
  EXPECT_GE(fd, 0);
  RELOCO_UNSAFE("fd is new and nobody else's") { return owned_c_fd::from_raw(fd); }
}
int raw(const owned_c_fd &fd) { return fd.borrow().as_raw(); }

struct pair {
  std::optional<owned_c_fd> a;
  std::optional<owned_c_fd> b;
  explicit pair(int type = SOCK_STREAM) {
    RELOCO_UNSAFE("socketpair writes exactly two ints") {
      int fds[2] = {-1, -1}; // NOLINT
      EXPECT_EQ(::socketpair(AF_UNIX, type, 0, fds), 0);
      a.emplace(own(fds[0]));
      b.emplace(own(fds[1]));
    }
  }
};

void put(int fd, std::string_view text) {
  RELOCO_UNSAFE("text holds the bytes given") {
    EXPECT_EQ(::send(fd, text.data(), text.size(), MSG_NOSIGNAL), static_cast<ssize_t>(text.size()));
  }
}

struct listener {
  std::optional<owned_c_fd> fd;
  sockaddr_in at{};
  listener() {
    RELOCO_UNSAFE("at is a live address of the size given") {
      fd.emplace(own(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)));
      at.sin_family = AF_INET;
      at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      EXPECT_EQ(::bind(raw(*fd), reinterpret_cast<const sockaddr *>(&at), sizeof(at)), 0);
      EXPECT_EQ(::listen(raw(*fd), 512), 0);
      socklen_t size = sizeof(at);
      EXPECT_EQ(::getsockname(raw(*fd), reinterpret_cast<sockaddr *>(&at), &size), 0);
    }
  }
  [[nodiscard]] owned_c_fd connect() const {
    owned_c_fd c = own(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    RELOCO_UNSAFE("at is a live address of the size given") {
      EXPECT_EQ(::connect(raw(c), reinterpret_cast<const sockaddr *>(&at), sizeof(at)), 0);
    }
    return c;
  }
};

class IoUringStreamTest : public ::testing::Test {
protected:
  void SetUp() override {
    if (!r.open()) {
      GTEST_SKIP() << "io_uring is not available here";
    }
    io::uring_buffer_pool probe;
    if (error_of(probe.open(r, 1, 1)) == error::unsupported_operation) {
      GTEST_SKIP() << "the kernel is too old";
    }
  }
  reactor r;
};

/** Takes items until `stop_after` have come or one is an error. */
template <typename Source> struct taker {
  const test_cell<Source> &source;
  std::size_t stop_after;
  test_pinned pinned{};
  const test_cell<std::vector<typename Source::item_type>> items{};
  const test_cell<error> end{};
  void go() const noexcept {
    source->async_next([this](result<typename Source::item_type> i) noexcept {
      if (!i) {
        *end = i.error();
        return;
      }
      items->push_back(std::move(*i));
      if (items->size() < stop_after) {
        go();
      } else {
        source->stop();
      }
    });
  }
};

} // namespace

TEST_F(IoUringStreamTest, AcceptsOneConnectionAfterAnother) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const listener l;
    const test_cell<io::uring_acceptor<reactor>> clients(r, raw(*l.fd));
    std::vector<owned_c_fd> peers;
    for (int i = 0; i < 5; ++i) {
      peers.push_back(l.connect());
    }
    taker<io::uring_acceptor<reactor>> t{clients, 5};
    t.go();
    ASSERT_TRUE(r.run()); // returns: taker stops the acceptor
    ASSERT_EQ(t.items->size(), 5U);
    for (std::size_t i = 0; i < 5; ++i) {
      put(raw(peers[i]), std::to_string(i));
      std::string got(4, ' ');
      RELOCO_UNSAFE("got has the room given") { ASSERT_EQ(::recv(raw((*t.items)[i]), got.data(), got.size(), 0), 1); }
      EXPECT_EQ(got[0], static_cast<char>('0' + i));
    }
    // Starts again after a stop.
    peers.push_back(l.connect());
    t.stop_after = 6;
    t.go();
    ASSERT_TRUE(r.run());
    EXPECT_EQ(t.items->size(), 6U);
  }
}

TEST_F(IoUringStreamTest, AFullAcceptorLeavesConnectionsToTheListener) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    using small = io::uring_acceptor<reactor, 4>;
    const listener l;
    const test_cell<small> clients(r, raw(*l.fd));
    constexpr std::size_t count = 200;
    std::vector<owned_c_fd> peers;
    const test_cell<taker<small>> t{clients, std::size_t{1}};
    clients->async_next([&t](result<owned_c_fd> c) noexcept { t->items->push_back(std::move(*c)); });
    peers.push_back(l.connect());
    while (clients->busy()) {
      ASSERT_TRUE(r.run_one());
    }
    while (peers.size() < count) { // while nobody takes them
      peers.push_back(l.connect());
      ASSERT_TRUE(r.poll());
    }
    t->stop_after = count;
    t->go();
    ASSERT_TRUE(r.run());
    EXPECT_EQ(*t->end, error{});
    ASSERT_EQ(t->items->size(), count);
    // None was dropped: every peer reaches its own connection.
    for (std::size_t i = 0; i < count; ++i) {
      char c = static_cast<char>(i);
      char back = 0;
      RELOCO_UNSAFE("c and back are live locals of one byte") {
        ASSERT_EQ(::send(raw(peers[i]), &c, 1, MSG_NOSIGNAL), 1);
        ASSERT_EQ(::recv(raw((*t->items)[i]), &back, 1, 0), 1);
      }
      EXPECT_EQ(back, c);
    }
  }
}

TEST_F(IoUringStreamTest, ReceivesIntoBuffersOfThePool) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    io::uring_buffer_pool pool;
    ASSERT_TRUE(pool.open(r, 8, 16));
    EXPECT_EQ(pool.buffer_count(), 8U);
    pair p;
    const test_cell<io::uring_receiver<reactor>> in(r, raw(*p.a), pool);
    const test_cell<std::string> all{};
    const test_cell<std::size_t> items{std::size_t{0}};
    const test_cell<bool> ended{false};
    std::string sent;
    struct loop {
      const test_cell<io::uring_receiver<reactor>> &in;
      const test_cell<std::string> &all;
      const test_cell<std::size_t> &items;
      const test_cell<bool> &ended;
      void go() const noexcept {
        in->async_next([this](result<io::uring_buffer> b) noexcept {
          if (!b) {
            ADD_FAILURE() << static_cast<int>(b.error());
            in->stop();
            return;
          }
          ++*items;
          if (b->empty()) {
            *ended = true;
            return;
          }
          *all += text_of(*b);
          go();
        });
      }
      test_pinned pinned{};
    };
    const loop lp{in, all, items, ended};
    lp.go();
    with_threads([&](scoped_threads &writer) {
      writer.spawn([&]() noexcept {
        for (int i = 0; i < 500; ++i) {
          const std::string text = "message " + std::to_string(i) + ";";
          put(raw(*p.b), text);
          sent += text;
        }
        p.b.reset();
      });
      ASSERT_TRUE(r.run());
    });
    EXPECT_TRUE(*ended);
    EXPECT_EQ(*all, sent);
    EXPECT_GT(*items, 8U);
    EXPECT_EQ(pool.in_use(), 0U);
  }
}

TEST_F(IoUringStreamTest, DatagramsKeepTheirBounds) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    io::uring_buffer_pool pool;
    ASSERT_TRUE(pool.open(r, 4, 64));
    const pair p(SOCK_DGRAM);
    const test_cell<io::uring_receiver<reactor>> in(r, raw(*p.a), pool);
    put(raw(*p.b), "one");
    put(raw(*p.b), "three");
    taker<io::uring_receiver<reactor>> t{in, 2};
    t.go();
    ASSERT_TRUE(r.run());
    ASSERT_EQ(t.items->size(), 2U);
    EXPECT_EQ(text_of((*t.items)[0]), "one");
    EXPECT_EQ(text_of((*t.items)[1]), "three");
    EXPECT_EQ(pool.in_use(), 2U);
    io::uring_buffer moved = std::move((*t.items)[0]);
    moved.bytes_mut()[0] = std::byte{'O'};
    EXPECT_EQ(text_of(moved), "One");
    moved.release();
    EXPECT_TRUE(moved.empty());
    t.items->clear();
    EXPECT_EQ(pool.in_use(), 0U);
  }
}

TEST_F(IoUringStreamTest, AnEmptyPoolIsAnErrorThatPasses) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    io::uring_buffer_pool pool;
    ASSERT_TRUE(pool.open(r, 2, 4));
    const pair p;
    const test_cell<io::uring_receiver<reactor>> in(r, raw(*p.a), pool);
    put(raw(*p.b), "aaaabbbbcccc");
    taker<io::uring_receiver<reactor>> t{in, 100};
    t.go();
    ASSERT_TRUE(r.run());
    ASSERT_EQ(t.items->size(), 2U); // both buffers held here
    EXPECT_NE(*t.end, error{});
    EXPECT_EQ(text_of((*t.items)[0]) + text_of((*t.items)[1]), "aaaabbbb");
    t.items->clear();
    t.stop_after = 1;
    t.go();
    ASSERT_TRUE(r.run());
    ASSERT_EQ(t.items->size(), 1U);
    EXPECT_EQ(text_of((*t.items)[0]), "cccc"); // it had stayed in the socket
  }
}

TEST_F(IoUringStreamTest, CancelEndsTheWaitAndLosesNothing) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    io::uring_buffer_pool pool;
    ASSERT_TRUE(pool.open(r, 4, 16));
    const pair p;
    const test_cell<error> got{};
    const test_cell<io::uring_receiver<reactor>> in(r, raw(*p.a), pool);
    reactor::cancel_signal stop(r);
    in->async_next([&got](result<io::uring_buffer> b) noexcept { *got = error_of(b); }, stop);
    (void)stop.emit();
    while (in->busy()) {
      ASSERT_TRUE(r.run_one());
    }
    EXPECT_EQ(*got, error::operation_canceled);
    put(raw(*p.b), "kept"); // the kernel goes on receiving
    while (pool.in_use() == 0) {
      ASSERT_TRUE(r.poll());
    }
    taker<io::uring_receiver<reactor>> t{in, 1};
    t.go();
    ASSERT_TRUE(r.run());
    ASSERT_EQ(t.items->size(), 1U);
    EXPECT_EQ(text_of((*t.items)[0]), "kept");
  }
}

TEST_F(IoUringStreamTest, DestroyedWhileItRuns) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    io::uring_buffer_pool pool;
    ASSERT_TRUE(pool.open(r, 4, 16));
    const pair p;
    const test_cell<bool> handled{false};
    for (int i = 0; i < 10; ++i) {
      io::uring_receiver<reactor> in(r, raw(*p.a), pool);
      in.async_next([&handled](result<io::uring_buffer>) noexcept { *handled = true; });
      put(raw(*p.b), "x");
      if (i % 2 == 0) {
        ASSERT_TRUE(r.poll());
        *handled = false;
      }
    }
    ASSERT_TRUE(r.run());
    EXPECT_FALSE(*handled);
    EXPECT_EQ(pool.in_use(), 0U);
  }
}

TEST_F(IoUringStreamTest, PoolsAreSeparate) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    io::uring_buffer_pool one;
    io::uring_buffer_pool two;
    EXPECT_EQ(error_of(one.open(r, 3, 16)), error::invalid_argument);
    EXPECT_EQ(error_of(one.open(r, 4, 0)), error::invalid_argument);
    ASSERT_TRUE(one.open(r, 2, 16));
    EXPECT_EQ(error_of(one.open(r, 2, 16)), error::busy);
    ASSERT_TRUE(two.open(r, 2, 32));
    one.close();
    ASSERT_TRUE(one.open(r, 4, 8));
    const pair p;
    const test_cell<io::uring_receiver<reactor>> in(r, raw(*p.a), one);
    put(raw(*p.b), "0123456789");
    taker<io::uring_receiver<reactor>> t{in, 2};
    t.go();
    ASSERT_TRUE(r.run());
    ASSERT_EQ(t.items->size(), 2U);
    EXPECT_EQ(text_of((*t.items)[0]), "01234567");
    EXPECT_EQ(one.in_use(), 2U);
    EXPECT_EQ(two.in_use(), 0U);
  }
}

TEST_F(IoUringStreamTest, RegisteredFiles) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    io::uring_file_table table;
    EXPECT_EQ(error_of(table.add(0)), error::not_initialized);
    ASSERT_TRUE(table.open(r, 2));
    EXPECT_EQ(error_of(table.open(r, 2)), error::busy);
    pair p;
    {
      auto a = table.add(raw(*p.a));
      auto b = table.add(raw(*p.b));
      ASSERT_TRUE(a);
      ASSERT_TRUE(b);
      EXPECT_EQ(error_of(table.add(raw(*p.a))), error::capacity_exceeded);
      p.a.reset(); // the table holds the files itself
      p.b.reset();
      const std::string text = "by slot";
      std::string back(16, ' ');
      io::io_op<reactor> out(r);
      const test_cell<std::size_t> n{0};
      io::io_op<reactor> in(r);
      out.start(request::send(*b, bytes_of(text)), [](result<std::size_t> v) noexcept { EXPECT_EQ(*v, 7U); });
      in.start(request::recv(*a, bytes_of(back)), [&n](result<std::size_t> v) noexcept { *n = v ? *v : 999U; });
      ASSERT_TRUE(r.run());
      EXPECT_EQ(*n, 7U);
      EXPECT_EQ(back.substr(0, 7), text);

      io::uring_buffer_pool pool;
      ASSERT_TRUE(pool.open(r, 2, 16));
      const test_cell<io::uring_receiver<reactor>> stream(r, *a, pool);
      out.start(request::send(*b, bytes_of(text)), [](result<std::size_t> v) noexcept { EXPECT_TRUE(v); });
      taker<io::uring_receiver<reactor>> t{stream, 1};
      t.go();
      ASSERT_TRUE(r.run());
      ASSERT_EQ(t.items->size(), 1U);
      EXPECT_EQ(text_of((*t.items)[0]), text);
    }
    const pair q; // the slots are free again
    auto again = table.add(raw(*q.a));
    EXPECT_TRUE(again);
  }
}

TEST_F(IoUringStreamTest, ZeroCopySend) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const listener l;
    const owned_c_fd client = l.connect();
    const owned_c_fd server = own(::accept4(raw(*l.fd), nullptr, nullptr, SOCK_CLOEXEC));
    const std::string text(200000, 'z');
    std::size_t received = 0;
    const reloco::cell<std::size_t> sent{0};
    with_threads([&](scoped_threads &reader) {
      reader.spawn([&]() noexcept {
        std::string buf(65536, ' ');
        while (received < text.size()) {
          ssize_t n = 0;
          RELOCO_UNSAFE("buf has the room given") { n = ::recv(raw(server), buf.data(), buf.size(), 0); }
          if (n <= 0) {
            break;
          }
          received += static_cast<std::size_t>(n);
        }
      });
      struct loop {
        loop(const reactor &reactor RELOCO_LIFETIMEBOUND, int to, const std::string &t RELOCO_LIFETIMEBOUND,
             const reloco::cell<std::size_t> &s RELOCO_LIFETIMEBOUND)
            : fd(to), text(t), sent(s), op(reactor) {}
        int fd;
        const std::string &text;
        const reloco::cell<std::size_t> &sent;
        test_cell<io::io_op<reactor>> op;
        void go() const noexcept {
          op->start(request::send_zero_copy(fd, bytes_of(text).subspan(sent.get())),
                    [this](result<std::size_t> n) noexcept {
                      if (!n) {
                        ADD_FAILURE() << static_cast<int>(n.error());
                        return;
                      }
                      sent.set(sent.get() + *n);
                      if (sent.get() < text.size()) {
                        go();
                      }
                    });
        }
      };
      const loop lp(r, raw(client), text, sent);
      lp.go();
      ASSERT_TRUE(r.run());
      RELOCO_UNSAFE("client is open") { (void)::shutdown(raw(client), SHUT_WR); }
    });
    EXPECT_EQ(sent.get(), text.size());
    EXPECT_EQ(received, text.size());

    const test_cell<error> got{};
    io::io_op<reactor> bad(r);
    bad.start(request::send_zero_copy(-1, bytes_of(text)),
              [&got](result<std::size_t> n) noexcept { *got = error_of(n); });
    ASSERT_TRUE(r.run());
    EXPECT_EQ(*got, error::bad_file_descriptor);
  }
}

TEST(IoUringStreamThreadsTest, SeveralThreadsRunTheReactor) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    shared_reactor r;
    if (!r.open()) {
      GTEST_SKIP() << "io_uring is not available here";
    }
    io::uring_buffer_pool pool;
    if (!pool.open(r, 16, 64)) {
      GTEST_SKIP() << "the kernel is too old";
    }
    struct end {
      end(const shared_reactor &reactor RELOCO_LIFETIMEBOUND, const io::uring_buffer_pool &pool RELOCO_LIFETIMEBOUND)
          : in(reactor, raw(*p.a), pool) {}
      void go() const noexcept {
        in->async_next([this](result<io::uring_buffer> b) noexcept {
          if (b && b->empty()) {
            return;
          }
          if (b) {
            *all += text_of(*b);
          }
          go(); // also after an error: the pool was empty
        });
      }
      pair p;
      test_chain_cell<std::string> all{};
      test_chain_cell<io::uring_receiver<shared_reactor>> in;
    };
    std::string sent;
    std::vector<std::unique_ptr<end>> ends;
    for (int i = 0; i < 8; ++i) {
      ends.push_back(std::make_unique<end>(r, pool));
      ends.back()->go();
    }
    with_threads([&](scoped_threads &threads) {
      for (int i = 0; i < 4; ++i) {
        threads.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
      }
      for (int i = 0; i < 300; ++i) {
        const std::string text = std::to_string(i) + ",";
        sent += text;
        for (auto &e : ends) {
          put(raw(*e->p.b), text);
        }
      }
      for (auto &e : ends) {
        e->p.b.reset();
      }
    });
    for (auto &e : ends) {
      EXPECT_EQ(*e->all, sent);
    }
    EXPECT_EQ(pool.in_use(), 0U);
  }
}

#if RELOCO_HAS_COROUTINES

namespace {

reloco::task<void> echo(const reactor &r, owned_c_fd fd, const io::uring_buffer_pool &pool) {
  io::uring_receiver<reactor> in(r, raw(fd), pool);
  for (;;) {
    auto got = co_await io::next(in);
    const io::uring_buffer data = co_await std::move(got);
    if (data.empty()) {
      co_return;
    }
    auto sent = co_await io::submit(r, request::send(raw(fd), data.bytes()));
    (void)co_await std::move(sent);
  }
}

reloco::task<void> serve(const reactor &r, int listener, const io::uring_buffer_pool &pool, std::size_t count) {
  io::uring_acceptor<reactor> clients(r, listener);
  for (std::size_t i = 0; i < count; ++i) {
    auto c = co_await io::next(clients);
    EXPECT_TRUE(io::spawn(r, echo(r, co_await std::move(c), pool)));
  }
}

reloco::task<void> wait_for_none(io::uring_acceptor<reactor> &clients, const reactor::cancel_signal &stop, error &got) {
  auto c = co_await io::next(clients, stop);
  got = error_of(c);
  clients.stop();
}

} // namespace

TEST_F(IoUringStreamTest, EchoServer) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    io::uring_buffer_pool pool;
    ASSERT_TRUE(pool.open(r, 8, 32));
    const listener l;
    ASSERT_TRUE(io::spawn(r, serve(r, raw(*l.fd), pool, 3)));
    with_threads([&](scoped_threads &peers) {
      peers.spawn([&l]() noexcept {
        std::vector<owned_c_fd> fds;
        for (int i = 0; i < 3; ++i) {
          fds.push_back(l.connect());
        }
        for (int round = 0; round < 20; ++round) {
          for (const owned_c_fd &fd : fds) {
            const std::string text = "round " + std::to_string(round);
            put(raw(fd), text);
            std::string back(text.size(), ' ');
            RELOCO_UNSAFE("back has the room given") {
              EXPECT_EQ(::recv(raw(fd), back.data(), back.size(), MSG_WAITALL), static_cast<ssize_t>(back.size()));
            }
            EXPECT_EQ(back, text);
          }
        }
      });
      ASSERT_TRUE(r.run());
    });
    EXPECT_EQ(pool.in_use(), 0U);
  }
}

TEST_F(IoUringStreamTest, CancelledCoroutine) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const listener l;
    io::uring_acceptor<reactor> clients(r, raw(*l.fd));
    reactor::cancel_signal stop(r);
    error got{};
    ASSERT_TRUE(io::spawn(r, wait_for_none(clients, stop, got)));
    reactor::timer t; // this reactor is for one thread, and so is its signal
    t.on_expiry([&stop]() noexcept { (void)stop.emit(); });
    t.start_after(r, reloco::duration::from_millis(1));
    ASSERT_TRUE(r.run());
    EXPECT_EQ(got, error::operation_canceled);
  }
}

#endif // RELOCO_HAS_COROUTINES

#endif // RELOCO_IO_HAS_URING_STREAMS && RELOCO_HAS_POSIX_FD
