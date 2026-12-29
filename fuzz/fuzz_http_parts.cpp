// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// http_multipart.hpp, http_cookies.hpp, http_auth.hpp and net/proxy.hpp.
//
// Input: a byte for the size of the pieces, one for what is tried, and text.
// Checked: a form reads the same whole and in pieces; a cookie and a form that were written read the same; an answer to
// any challenge is one that a server can read and finds right; what a proxy says is taken the same whole and in pieces,
// and nothing behind it is read.

#include "fuzz_common.hpp"

#include <reloco/http_auth.hpp>
#include <reloco/http_cookies.hpp>
#include <reloco/http_multipart.hpp>
#include <reloco/net/proxy.hpp>

#include <algorithm>
#include <vector>

namespace http = reloco::http;
using reloco::span;
using reloco::string_view;

namespace {

void add(std::vector<char> &to, string_view s) {
  for (const char c : s) {
    to.push_back(c);
  }
}

/** All events as one text; how it ended is the last character. */
std::vector<char> read_form(span<const std::byte> body, std::size_t step) {
  std::vector<std::byte> room(256);
  http::multipart_reader form("XX", span<std::byte>(room.data(), room.size()));
  std::vector<char> out;
  while (!body.empty()) {
    span<const std::byte> piece = body.first(std::min(step, body.size()));
    body = body.subspan(piece.size());
    while (!piece.empty()) {
      const std::size_t n = form.fill(piece);
      RELOCO_FUZZ_CHECK(n != 0);
      piece = piece.subspan(n);
      for (;;) {
        const auto e = form.next();
        if (!e) {
          out.push_back('!');
          return out;
        }
        if (e->what == http::multipart_event::need_more || e->what == http::multipart_event::end) {
          break;
        }
        if (e->what == http::multipart_event::part) {
          add(out, "\n[");
          add(out, e->name);
          add(out, e->filename.value_or(string_view("-")));
          add(out, e->type);
          add(out, "]");
        } else {
          add(out, string_view::from_bytes(e->data));
        }
      }
    }
  }
  out.push_back(form.ended() ? '.' : '?');
  return out;
}

void cookies(string_view text) {
  const auto now = reloco::civil_time::from_unix(1'000'000);
  const auto c = http::set_cookie::parse(text);
  (void)http::find_cookie(text, "a");
  if (!c || !now) {
    return;
  }
  std::vector<char> room(text.size() * 2 + 200);
  const span<char> out(room.data(), room.size());
  const auto written = c->write(out);
  RELOCO_FUZZ_CHECK(written || written.error() != reloco::error::capacity_exceeded);
  if (written) {
    const auto again = http::set_cookie::parse(*written);
    RELOCO_FUZZ_CHECK(again && again->name == c->name && again->value == c->value && again->path == c->path &&
                      again->secure == c->secure && again->http_only == c->http_only &&
                      again->same_site == c->same_site && again->expires.has_value() == c->expires.has_value());
  }
  http::cookie_jar jar;
  const auto stored = jar.try_store(*c, "www.example.org", "/a/b", true, *now);
  RELOCO_FUZZ_CHECK(stored.has_value());
  const auto sent = jar.write("www.example.org", "/a/b", true, *now, out);
  RELOCO_FUZZ_CHECK(sent && (sent->empty() || jar.size() == 1));
  const auto elsewhere = jar.write("example.com", "/a/b", true, *now, out);
  RELOCO_FUZZ_CHECK(elsewhere && elsewhere->empty());
}

void login(string_view text) {
  std::vector<char> room(text.size() * 2 + 500);
  const span<char> out(room.data(), room.size());
  (void)http::parse_basic(text, out);
  (void)http::digest_answer::parse(text);
  const auto c = http::digest_challenge::parse(text);
  if (!c) {
    return;
  }
  reloco::splitmix64 random(1);
  const auto sent = http::write_digest_answer(out, *c, {"ann", "pw"}, "GET", "/x", 7, random);
  RELOCO_FUZZ_CHECK(sent.has_value());
  if (c->with_count) {
    const auto a = http::digest_answer::parse(*sent);
    const auto secret = http::digest_secret({"ann", "pw"}, c->values.realm, c->values.algorithm);
    RELOCO_FUZZ_CHECK(a && secret && a->check(secret->view(), "GET", "/x"));
  }
}

/** How it ended: 0, or the error; and how many bytes of @p answers it took. */
struct outcome {
  int end;
  std::size_t used;
};
template <typename Proxy> outcome ask(const Proxy &proxy, span<const std::byte> answers, std::size_t step) {
  std::vector<std::byte> room(600);
  typename Proxy::handshake h(span<std::byte>(room.data(), room.size()), proxy, "example.org", 443);
  std::size_t received = 0;
  std::size_t used = 0;
  for (;;) {
    const auto next = h.next(received);
    if (!next) {
      return {static_cast<int>(next.error()), used};
    }
    if (next->what == reloco::net::proxy_action::ready) {
      return {0, used};
    }
    RELOCO_FUZZ_CHECK(!next->bytes.empty());
    received = 0;
    if (next->what == reloco::net::proxy_action::receive) {
      received = std::min({step, next->bytes.size(), answers.size() - used});
      next->bytes.first(received).copy_from(answers.subspan(used, received));
      used += received;
    }
  }
}
template <typename Proxy> void proxies(const Proxy &proxy, span<const std::byte> answers, std::size_t step) {
  const outcome a = ask(proxy, answers, step);
  const outcome b = ask(proxy, answers, 1);
  RELOCO_FUZZ_CHECK(a.end == b.end && (a.end != 0 || a.used == b.used));
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const std::size_t step = std::size_t{in.take_byte()} + 1;
  const unsigned what = in.take_byte() % 5U;
  if (what == 1) {
    cookies(in.text());
  } else if (what == 2) {
    login(in.text());
  } else if (what == 3) {
    reloco::net::socks5_proxy proxy;
    proxy.user = step % 2 == 0 ? string_view("ann") : string_view();
    proxies(proxy, in.bytes(), step);
  } else if (what == 4) {
    proxies(reloco::net::http_proxy{}, in.bytes(), step);
  } else {
    RELOCO_FUZZ_CHECK(read_form(in.bytes(), step) == read_form(in.bytes(), 256));
  }
  return 0;
}
