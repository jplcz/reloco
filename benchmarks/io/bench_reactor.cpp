// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Times the reactor and what is built on it, on every backend this system has: posting, timers, switching between
// tasks, channels, round trips over a socket pair, copying, and HTTP and WebSocket parsing.
//
//   jplcz_reloco_io_bench [name]          only the rows whose name contains it
//
// Each row is the best of several rounds: integer nanoseconds for one operation, and how far the middle round was from
// the best. A row with a large spread was disturbed; run it again on a quiet machine.

#include <reloco/array.hpp>
#include <reloco/http.hpp>
#include <reloco/io/async_channel.hpp>
#include <reloco/io/async_fd.hpp>
#include <reloco/io/copy.hpp>
#include <reloco/io/coroutine.hpp>
#include <reloco/io/memory_stream.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/stream.hpp>
#include <reloco/io/uring_platform.hpp>
#include <reloco/websocket.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if RELOCO_IO_HAS_POSIX
#include <reloco/posix/socket.hpp>
#endif

namespace {

namespace http = reloco::http;
namespace io = reloco::io;
namespace ws = reloco::websocket;
using reloco::span;
using reloco::string_view;

std::string_view only; // the rows asked for

[[noreturn]] void fail(const char *what) {
  std::fprintf(stderr, "%s failed\n", what);
  std::exit(1);
}
void must(bool ok, const char *what) {
  if (!ok) {
    fail(what);
  }
}

/** Runs @p round, which does @p count operations, until the best time is steady. */
template <typename Fn> void measure(const std::string &name, std::uint64_t count, Fn round, std::uint64_t bytes = 0) {
  if (name.find(only) == std::string::npos) {
    return;
  }
  using clock = std::chrono::steady_clock;
  std::vector<std::uint64_t> times;
  round(); // warms up
  const auto begin = clock::now();
  while (times.size() < 9 || (times.size() < 200 && clock::now() - begin < std::chrono::milliseconds(300))) {
    const auto from = clock::now();
    round();
    times.push_back(
        static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(clock::now() - from).count()));
  }
  std::sort(times.begin(), times.end());
  const std::uint64_t best = std::max<std::uint64_t>(times.front(), 1);
  const std::uint64_t middle = times[times.size() / 2];
  std::printf("%-62s %8llu ns  +%llu%%", name.c_str(), static_cast<unsigned long long>(best / count),
              static_cast<unsigned long long>((middle - best) * 100U / best));
  if (bytes != 0) {
    std::printf("  %llu MB/s", static_cast<unsigned long long>(bytes * 1000U / best));
  }
  std::printf("\n");
  std::fflush(stdout);
}

// ---- the reactor --------------------------------------------------------------------------------------------------

template <typename Reactor> struct repost {
  explicit repost(const Reactor &r) : done(r) {
    done.on_run([this]() noexcept {
      if (--left != 0) {
        (void)done.post();
      }
    });
  }
  std::uint64_t left{0};
  typename Reactor::completion done;
};

template <typename Reactor> reloco::task<void> reschedules(const Reactor &r, std::uint64_t n) {
  for (std::uint64_t i = 0; i < n; ++i) {
    (void)co_await io::schedule(r);
  }
}

template <typename Reactor>
reloco::task<void> send_all(const Reactor &, const io::async_channel<Reactor, std::uint64_t> &to, std::uint64_t n) {
  for (std::uint64_t i = 0; i < n; ++i) {
    must((co_await io::async_send(to, i)).has_value(), "send");
  }
}
template <typename Reactor>
reloco::task<void> receive_all(const Reactor &, const io::async_channel<Reactor, std::uint64_t> &from,
                               std::uint64_t n) {
  for (std::uint64_t i = 0; i < n; ++i) {
    must((co_await io::async_receive(from)).has_value(), "receive");
  }
}

template <typename Reactor, typename Stream>
reloco::task<void> answer(const Reactor &r, const Stream &peer, std::uint64_t n) {
  reloco::array<std::byte, 64> buf{};
  for (std::uint64_t i = 0; i < n; ++i) {
    must((co_await io::async_read(r, peer, buf.as_span())).has_value(), "read");
    must((co_await io::async_write(r, peer, span<const std::byte>(buf))).has_value(), "write");
  }
}
template <typename Reactor, typename Stream>
reloco::task<void> ask(const Reactor &r, const Stream &peer, std::uint64_t n) {
  reloco::array<std::byte, 64> buf{};
  for (std::uint64_t i = 0; i < n; ++i) {
    must((co_await io::async_write(r, peer, span<const std::byte>(buf))).has_value(), "write");
    must((co_await io::async_read(r, peer, buf.as_span())).has_value(), "read");
  }
}

template <typename Reactor> void run_threads(const Reactor &r, unsigned threads) {
  std::vector<std::thread> all;
  for (unsigned i = 1; i < threads; ++i) {
    all.emplace_back([&r] { must(r.run().has_value(), "run"); });
  }
  must(r.run().has_value(), "run");
  for (auto &t : all) {
    t.join();
  }
}

/** Rows for one kind of reactor, whose handlers run on @p threads threads. */
template <typename Reactor> void bench_reactor(const std::string &name, unsigned threads) {
  Reactor r;
  if (!r.open()) {
    std::printf("%s: not available here\n", name.c_str());
    return;
  }
  const std::string prefix = name + (threads == 1 ? "" : ", " + std::to_string(threads) + " threads") + ": ";
  constexpr std::uint64_t n = 20'000;
  constexpr std::uint64_t tasks = 16;

  {
    repost<Reactor> p(r);
    measure(prefix + "post", n, [&] {
      p.left = n;
      must(p.done.post(), "post");
      run_threads(r, threads);
    });
  }
  measure(prefix + "schedule, 16 tasks", n, [&] {
    for (std::uint64_t i = 0; i < tasks; ++i) {
      must(io::spawn(r, reschedules(r, n / tasks)).has_value(), "spawn");
    }
    run_threads(r, threads);
  });
  measure(prefix + "spawn", n, [&] {
    for (std::uint64_t i = 0; i < n; ++i) {
      must(io::spawn(r, reschedules(r, 0)).has_value(), "spawn");
    }
    run_threads(r, threads);
  });
  for (const std::size_t capacity : {std::size_t{1}, std::size_t{128}}) {
    io::async_channel<Reactor, std::uint64_t> c(r);
    must(c.open(capacity).has_value(), "open");
    measure(prefix + "channel of " + std::to_string(capacity) + ", 1 to 1", n, [&] {
      must(io::spawn(r, send_all(r, c, n)).has_value(), "spawn");
      must(io::spawn(r, receive_all(r, c, n)).has_value(), "spawn");
      run_threads(r, threads);
    });
    measure(prefix + "channel of " + std::to_string(capacity) + ", 4 to 4", n, [&] {
      for (int i = 0; i < 4; ++i) {
        must(io::spawn(r, send_all(r, c, n / 4)).has_value(), "spawn");
        must(io::spawn(r, receive_all(r, c, n / 4)).has_value(), "spawn");
      }
      run_threads(r, threads);
    });
  }
  {
    io::memory_stream_pair<Reactor> pair(r);
    must(pair.open(4096).has_value(), "open");
    const auto a = pair.first();
    const auto b = pair.second();
    measure(prefix + "memory stream, round trip of 64 B", n / 4, [&] {
      must(io::spawn(r, answer(r, a, n / 4)).has_value(), "spawn");
      must(io::spawn(r, ask(r, b, n / 4)).has_value(), "spawn");
      run_threads(r, threads);
    });
  }
#if RELOCO_IO_HAS_POSIX
  for (const unsigned pairs : {1U, 32U}) {
    std::vector<reloco::posix::unix_stream> near_ends;
    std::vector<reloco::posix::unix_stream> far_ends;
    for (unsigned i = 0; i < pairs; ++i) {
      auto p = reloco::posix::unix_stream::make_pair();
      must(p.has_value(), "make_pair");
      must(p->first.set_nonblocking(true).has_value() && p->second.set_nonblocking(true).has_value(), "nonblocking");
      near_ends.push_back(std::move(p->first));
      far_ends.push_back(std::move(p->second));
    }
    const std::uint64_t each = n / 4 / pairs;
    measure(prefix + "socket, round trip of 64 B, " + std::to_string(pairs) + (pairs == 1 ? " pair" : " pairs"),
            each * pairs, [&] {
              for (unsigned i = 0; i < pairs; ++i) {
                must(io::spawn(r, answer(r, near_ends[i], each)).has_value(), "spawn");
                must(io::spawn(r, ask(r, far_ends[i], each)).has_value(), "spawn");
              }
              run_threads(r, threads);
            });
  }
#endif
}

// ---- parsing ------------------------------------------------------------------------------------------------------

template <typename T> void keep(const T &value) {
  static std::atomic<const void *> seen;
  seen.store(std::addressof(value), std::memory_order_release);
}

void bench_parsing() {
  const std::string head = "GET /assets/app.js?v=17 HTTP/1.1\r\nHost: example.com\r\n"
                           "User-Agent: Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36\r\n"
                           "Accept: text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8\r\n"
                           "Accept-Language: en-US,en;q=0.5\r\nAccept-Encoding: gzip, deflate, br\r\n"
                           "Connection: keep-alive\r\nCookie: session=0123456789abcdef0123456789abcdef\r\n\r\n";
  const auto bytes = string_view(head.data(), head.size()).as_bytes();
  constexpr std::uint64_t n = 2000;
  measure(
      "http: request head of 7 headers", n,
      [&] {
        for (std::uint64_t i = 0; i < n; ++i) {
          reloco::array<http::header, 16> storage{};
          const auto at = http::find_head(bytes);
          const auto r = http::parse_request(bytes.subspan(at->begin, at->size), storage.as_span());
          must(r.has_value(), "parse_request");
          keep(*r);
        }
      },
      n * head.size());

  std::string body;
  constexpr std::size_t chunk = 1000;
  for (int i = 0; i < 100; ++i) {
    body += std::string(http::chunk_header(chunk).text().data(), http::chunk_header(chunk).text().size());
    body += std::string(chunk, 'x') + "\r\n";
  }
  body += "0\r\n\r\n";
  measure("http: chunk of 1000 B", 100U * 100U, [&] {
    for (int i = 0; i < 100; ++i) {
      http::body_decoder d({http::body_framing::kind::chunked, 0});
      auto in = string_view(body.data(), body.size()).as_bytes();
      while (!d.ended()) {
        const auto part = d.next(in);
        must(part.has_value(), "body_decoder");
        in = in.subspan(part->consumed);
      }
    }
  });

  for (const std::size_t size : {std::size_t{64}, std::size_t{64} * 1024}) {
    ws::frame_header h;
    h.op = ws::opcode::binary;
    h.mask = ws::mask_key{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
    h.length = size;
    const ws::frame_prefix prefix(h);
    std::vector<std::byte> frame(prefix.bytes().begin(), prefix.bytes().end());
    frame.resize(frame.size() + size);
    std::vector<std::byte> storage(size);
    const std::uint64_t count = size > 1000 ? 200 : 20'000;
    measure(
        "websocket: masked message of " + std::to_string(size) + " B", count,
        [&] {
          ws::message_reader reader(ws::role::server, span<std::byte>(storage.data(), storage.size()));
          for (std::uint64_t i = 0; i < count; ++i) {
            const auto part = reader.next(span<const std::byte>(frame.data(), frame.size()));
            must(part.has_value() && part->message.has_value(), "message_reader");
          }
        },
        count * size);
  }
}

} // namespace

int main(int argc, char **argv) {
  if (argc > 1) {
    only = argv[1];
  }
  bench_reactor<io::reactor>("default", 1);
#if RELOCO_IO_HAS_URING
  bench_reactor<io::basic_reactor<io::uring_platform>>("io_uring", 1);
#endif
  using shared = io::basic_reactor<io::default_platform, io::multi_threaded>;
  bench_reactor<shared>("default, multi_threaded", 1);
  bench_reactor<shared>("default, multi_threaded", 4);
  bench_parsing();
  return 0;
}
