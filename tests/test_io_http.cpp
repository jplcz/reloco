// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// io/http.hpp and io/websocket.hpp, in memory and over sockets. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/cell.hpp>
#include <reloco/io/coroutine.hpp>
#include <reloco/io/http.hpp>
#include <reloco/io/memory_stream.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/sockets.hpp>
#include <reloco/io/websocket.hpp>
#include <reloco/lifetime.hpp>

#if RELOCO_IO_HAS_DEFAULT_PLATFORM

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace http = reloco::http;
namespace io = reloco::io;
namespace ws = reloco::websocket;
using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
using reactor = io::reactor;
using stream = io::memory_stream<reactor>;

std::string str(string_view s) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    return std::string(s.begin(), s.end());
  }
}
std::string str(span<const std::byte> b) { return str(string_view::from_bytes(b)); }
string_view sv(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }

/** The value of @p r, which has one. */
template <typename T> T get(const result<T> &r) {
  EXPECT_TRUE(r);
  return *r;
}

class IoHttpTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_TRUE(r.open());
    ASSERT_TRUE(pair.open(7)); // everything arrives in small pieces
  }
  reactor r;
  io::memory_stream_pair<reactor> pair{r};
};

struct reads_requests {
  const reactor &r;
  const stream &peer;
  const test_cell<result<io::read_buffer>> &in;
  const test_cell<io::stream_read_head_operation<stream>> head{r};
  const test_cell<io::stream_read_body_operation<stream>> body{r};
  const test_cell<http::body_decoder> decoder{http::body_framing{}};
  const test_cell<std::vector<std::string>> targets{};
  const test_cell<std::vector<std::string>> bodies{};
  const test_cell<error> e{};
  reloco::cell<bool> ended{false};

  void next() const noexcept {
    io::async_read_head(*head, peer, **in, [this](result<reloco::optional<span<const std::byte>>> got) noexcept {
      if (!got || !got->has_value()) {
        *e = got ? error{} : got.error();
        ended.set(got.has_value());
        return;
      }
      reloco::array<http::header, 8> storage{};
      const auto request = http::parse_request(**got, storage.as_span());
      ASSERT_TRUE(request);
      targets->push_back(str(request->target));
      bodies->emplace_back();
      *decoder = http::body_decoder(get(http::framing_of(*request)));
      more();
    });
  }
  void more() const noexcept {
    RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test "
                  "made, within their bounds") {
      io::async_read_body(*body, peer, **in, *decoder, [this](result<span<const std::byte>> part) noexcept {
        ASSERT_TRUE(part);
        if (part->empty()) {
          next();
          return;
        }
        bodies->back() += str(*part);
        more();
      });
    }
  }
};

TEST_F(IoHttpTest, Handlers) {
  const stream a = pair.first();
  const stream b = pair.second();
  const test_cell<result<io::read_buffer>> in(io::read_buffer::try_create(64));
  auto out = io::write_buffer::try_create(512);
  ASSERT_TRUE(*in && out);
  ASSERT_TRUE(out->append("GET /1 HTTP/1.1\r\nHost: a\r\n\r\n"));
  ASSERT_TRUE(out->append("PUT /2 HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n\r\nhello"));
  ASSERT_TRUE(out->append("PUT /3 HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n"));
  ASSERT_TRUE(io::append_chunk(*out, string_view("some ").as_bytes()));
  ASSERT_TRUE(io::append_chunk(*out, {}));
  ASSERT_TRUE(io::append_chunk(*out, string_view("chunks").as_bytes()));
  ASSERT_TRUE(out->append(http::last_chunk));
  ASSERT_TRUE(out->append("GET /4 HTTP/1.1\r\nHost: a\r\n\r\n"));
  io::stream_write_buffered_operation<stream> write(r);
  io::async_flush(write, a, *out, [&a](result<void> ok) noexcept {
    EXPECT_TRUE(ok);
    a.close();
  });
  reads_requests server{r, b, in};
  server.next();
  ASSERT_TRUE(r.run());
  EXPECT_TRUE(server.ended.get());
  EXPECT_EQ(*server.targets, (std::vector<std::string>{"/1", "/2", "/3", "/4"}));
  EXPECT_EQ(*server.bodies, (std::vector<std::string>{"", "hello", "some chunks", ""}));

  auto tiny = io::write_buffer::try_create(10);
  EXPECT_EQ(io::append_chunk(*tiny, string_view("123456").as_bytes()).error(), error::capacity_exceeded);
  EXPECT_TRUE(tiny->pending().empty());
  EXPECT_TRUE(io::append_chunk(*tiny, string_view("12345").as_bytes()));
}

TEST_F(IoHttpTest, LongHead) {
  const stream a = pair.first();
  const stream b = pair.second();
  const test_cell<result<io::read_buffer>> in(io::read_buffer::try_create(20));
  io::stream_write_operation<stream> write(r);
  io::async_write(write, a, string_view("GET /much-too-long HTTP/1.1\r\n").as_bytes(),
                  [](result<std::size_t>) noexcept {});
  reads_requests server{r, b, in};
  server.next();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*server.e, error::capacity_exceeded);
}

TEST(IoWebSocketTest, AppendsCompressedMessages) {
  auto out = io::write_buffer::try_create(64);
  ASSERT_TRUE(out);
  const string_view hello("\xf2\x48\xcd\xc9\xc9\x07\x00", 7); // from RFC 7692
  ASSERT_TRUE(io::append_compressed_message(*out, ws::message_kind::text, hello.as_bytes()));
  const test_cell<reloco::inflate_workspace> work;
  reloco::array<std::byte, 16> storage{};
  reloco::array<std::byte, 16> unpacked{};
  ws::message_reader reader(ws::role::client, storage.as_span(), {unpacked.as_span(), *work});
  const auto part = reader.next(out->pending());
  ASSERT_TRUE(part && part->message.has_value());
  EXPECT_EQ(str(part->message->text()), "Hello");
}

TEST_F(IoHttpTest, MessagesWithHandlers) {
  const stream a = pair.first();
  const stream b = pair.second();
  const test_cell<result<io::read_buffer>> in(io::read_buffer::try_create(16));
  auto out = io::write_buffer::try_create(256);
  const ws::mask_key key{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
  const std::string longer(150, 'x');
  ASSERT_TRUE(io::append_message(*out, ws::message_kind::text, sv(longer).as_bytes(), key));
  ASSERT_TRUE(io::append_message(*out, ws::message_kind::ping, {}, key));
  EXPECT_EQ(io::append_message(*out, ws::message_kind::ping, sv(longer).as_bytes(), key).error(),
            error::invalid_argument);
  EXPECT_EQ(io::append_compressed_message(*out, ws::message_kind::ping, {}, key).error(), error::invalid_argument);
  EXPECT_EQ(io::append_message(*out, ws::message_kind::text, sv(longer).as_bytes(), key).error(),
            error::capacity_exceeded);
  io::stream_write_buffered_operation<stream> write(r);
  io::async_flush(write, a, *out, [&a](result<void>) noexcept { a.close(); });

  std::vector<std::byte> storage(200);
  const test_cell<ws::message_reader> messages(ws::role::server, span<std::byte>(storage.data(), storage.size()));
  struct all_messages {
    all_messages(const reactor &on RELOCO_LIFETIMEBOUND, const stream &from RELOCO_LIFETIMEBOUND,
                 const test_cell<result<io::read_buffer>> &buffer RELOCO_LIFETIMEBOUND,
                 const test_cell<ws::message_reader> &reader RELOCO_LIFETIMEBOUND)
        : peer(from), in(buffer), by(reader), op(on) {}
    const stream &peer;
    const test_cell<result<io::read_buffer>> &in;
    const test_cell<ws::message_reader> &by;
    test_cell<io::stream_read_message_operation<stream>> op;
    const test_cell<std::vector<std::string>> got{};
    reloco::cell<bool> ended{false};
    void next() const noexcept {
      io::async_read_message(*op, peer, **in, *by, [this](result<reloco::optional<ws::message>> m) noexcept {
        ASSERT_TRUE(m);
        if (!m->has_value()) {
          ended.set(true);
          return;
        }
        got->push_back(str((*m)->data));
        next();
      });
    }
  };
  const all_messages all(r, b, in, messages);
  all.next();
  ASSERT_TRUE(r.run());
  EXPECT_TRUE(all.ended.get());
  EXPECT_EQ(*all.got, (std::vector<std::string>{longer, ""}));
}

#if RELOCO_HAS_COROUTINES

// One WebSocket server and client, for streams and for sockets.
template <typename Reactor, typename Stream> reloco::task<void> echo(const Reactor &r, const Stream &peer) {
  auto in = io::read_buffer::try_create(512);
  auto out = io::write_buffer::try_create(512);
  auto head = co_await io::async_read_head(r, peer, *in);
  EXPECT_TRUE(head && head->has_value());
  {
    reloco::array<http::header, 8> headers{};
    const auto request = http::parse_request(**head, headers.as_span());
    EXPECT_TRUE(request);
    const auto key = ws::check_request(*request);
    EXPECT_TRUE(key);
    reloco::array<std::byte, 256> text{};
    http::head_writer w(text.as_span());
    ws::write_response(w, *key);
    EXPECT_TRUE(out->append(get(w.finish())));
  }
  auto sent = co_await io::async_flush(r, peer, *out);
  EXPECT_TRUE(sent);
  std::vector<std::byte> storage(100);
  ws::message_reader messages(ws::role::server, span<std::byte>(storage.data(), storage.size()));
  for (;;) {
    auto m = co_await io::async_read_message(r, peer, *in, messages);
    EXPECT_TRUE(m);
    if (!m || !m->has_value()) {
      break;
    }
    const ws::message &got = **m;
    EXPECT_TRUE(
        io::append_message(*out, got.kind == ws::message_kind::ping ? ws::message_kind::pong : got.kind, got.data));
    sent = co_await io::async_flush(r, peer, *out);
    EXPECT_TRUE(sent);
  }
  EXPECT_TRUE(messages.closed());
}

template <typename Reactor, typename Stream>
reloco::task<void> talk(const Reactor &r, const Stream &peer, std::vector<std::string> &got) {
  auto in = io::read_buffer::try_create(512);
  auto out = io::write_buffer::try_create(512);
  const auto key = ws::make_key({});
  {
    reloco::array<std::byte, 256> text{};
    http::head_writer w(text.as_span());
    ws::write_request(w, "/", "localhost", string_view(key.as_span()));
    EXPECT_TRUE(out->append(get(w.finish())));
  }
  // The first message goes along with the request, so the server finds it in its buffer.
  const ws::mask_key mask{std::byte{9}, std::byte{8}, std::byte{7}, std::byte{6}};
  EXPECT_TRUE(io::append_message(*out, ws::message_kind::text, string_view("early").as_bytes(), mask));
  auto sent = co_await io::async_flush(r, peer, *out);
  EXPECT_TRUE(sent);
  auto head = co_await io::async_read_head(r, peer, *in);
  EXPECT_TRUE(head && head->has_value());
  {
    reloco::array<http::header, 8> headers{};
    const auto response = http::parse_response(**head, headers.as_span());
    EXPECT_TRUE(response);
    EXPECT_TRUE(ws::check_response(*response, string_view(key.as_span())));
  }
  EXPECT_TRUE(io::append_message(*out, ws::message_kind::ping, string_view("you there?").as_bytes(), mask));
  EXPECT_TRUE(io::append_message(*out, ws::message_kind::close, ws::close_data(1000, "bye").bytes(), mask));
  sent = co_await io::async_flush(r, peer, *out);
  EXPECT_TRUE(sent);
  std::vector<std::byte> storage(100);
  ws::message_reader messages(ws::role::client, span<std::byte>(storage.data(), storage.size()));
  for (;;) {
    auto m = co_await io::async_read_message(r, peer, *in, messages);
    EXPECT_TRUE(m);
    if (!m || !m->has_value()) {
      break;
    }
    got.push_back(std::to_string(static_cast<int>((*m)->kind)) + str((*m)->data));
  }
}

const std::vector<std::string> conversation{"0early", "4you there?",
                                            "2\x03\xE8"
                                            "bye"};

TEST_F(IoHttpTest, WebSocketInMemory) {
  const stream a = pair.first();
  const stream b = pair.second();
  std::vector<std::string> got;
  ASSERT_TRUE(io::spawn(r, echo(r, a)));
  ASSERT_TRUE(io::spawn(r, talk(r, b, got)));
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got, conversation);
}

#if RELOCO_IO_HAS_SOCKETS
TEST_F(IoHttpTest, WebSocketOnSockets) {
  using socket_type = reloco::net::tcp_stream;
  auto l = reloco::net::tcp_listener::bind({reloco::net::ipv4_address::loopback(), 0});
  ASSERT_TRUE(l);
  auto address = l->local_address();
  ASSERT_TRUE(address);
  auto near_end = socket_type::connect(*address);
  ASSERT_TRUE(near_end);
  auto far_end = l->accept();
  ASSERT_TRUE(far_end);
  ASSERT_TRUE(near_end->set_nonblocking(true) && far_end->stream.set_nonblocking(true));
  std::vector<std::string> got;
  ASSERT_TRUE(io::spawn(r, echo(r, far_end->stream)));
  ASSERT_TRUE(io::spawn(r, talk(r, *near_end, got)));
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got, conversation);
}
#endif

#endif // RELOCO_HAS_COROUTINES

} // namespace

#endif
