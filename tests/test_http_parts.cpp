// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/http_auth.hpp>
#include <reloco/http_cookies.hpp>
#include <reloco/http_multipart.hpp>
#include <reloco/int_ops.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace {

namespace http = reloco::http;
using reloco::civil_time;
using reloco::error;
using reloco::span;
using reloco::string_view;

std::string str(string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}
std::string str(span<const std::byte> s) { return str(string_view::from_bytes(s)); }
civil_time at(std::int64_t t) {
  const auto v = civil_time::from_unix(t);
  return v ? *v : civil_time();
}
template <typename T> std::string text(const reloco::result<T> &r) {
  if (!r) {
    EXPECT_TRUE(r.error() == error::invalid_argument || r.error() == error::capacity_exceeded);
    return r.error() == error::invalid_argument ? std::string("wrong") : std::string("full");
  }
  return str(*r);
}

// ---- forms

TEST(Multipart, Boundary) {
  const auto of = [](const std::string &s) {
    const auto b = http::multipart_boundary(string_view(s));
    if (b) {
      return str(*b);
    }
    return b.error() == error::bad_message ? std::string("bad") : std::string("other");
  };
  EXPECT_EQ(of("multipart/form-data; boundary=abc"), "abc");
  EXPECT_EQ(of("Multipart/Form-Data ;charset=\"x;y\"; Boundary=\"a b:c\""), "a b:c");
  EXPECT_EQ(of("text/plain; boundary=abc"), "other");
  EXPECT_EQ(of("multipart/form-data"), "bad");
  EXPECT_EQ(of("multipart/form-data; boundary="), "bad");
  EXPECT_EQ(of("multipart/form-data; boundary=" + std::string(71, 'a')), "bad");
  EXPECT_EQ(of("multipart/form-data; boundary=\"a\r\nb\""), "bad");
}

/** Everything in a form, in one text; the body comes in pieces of @p step. */
std::string read_form(const std::string &body, std::size_t step, std::size_t memory = 128,
                      string_view boundary = "XX") {
  std::vector<std::byte> room(memory);
  http::multipart_reader form(boundary, span<std::byte>(room.data(), room.size()));
  std::string out;
  span<const std::byte> all = string_view(body).as_bytes();
  while (!all.empty()) {
    span<const std::byte> piece = all.first(std::min(step, all.size()));
    all = all.subspan(piece.size());
    while (!piece.empty()) {
      const std::size_t n = form.fill(piece);
      EXPECT_NE(n, 0U);
      piece = piece.subspan(n);
      for (;;) {
        const auto e = form.next();
        if (!e) {
          return out + (e.error() == error::bad_message ? "!bad" : "!full");
        }
        if (e->what == http::multipart_event::need_more || e->what == http::multipart_event::end) {
          break;
        }
        if (e->what == http::multipart_event::part) {
          out += "[" + str(e->name) + (e->filename ? "," + str(*e->filename) : "") +
                 (e->type.empty() ? "" : "," + str(e->type)) + "]";
        } else {
          EXPECT_FALSE(e->data.empty());
          out += str(e->data);
        }
      }
    }
  }
  return out + (form.ended() ? "." : "?");
}

TEST(Multipart, SpacesAfterABoundary) {
  const std::string rest = "\r\nContent-Disposition: form-data; name=\"a\"\r\n\r\none\r\n--XX--";
  for (const std::size_t step : {std::size_t{1}, std::size_t{7}, std::size_t{500}}) {
    EXPECT_EQ(read_form("--XX" + std::string(64, ' ') + rest, step, 256), "[a]one.");
    EXPECT_EQ(read_form("--XX" + std::string(65, ' ') + rest, step, 256), "!bad");
  }
}

TEST(Multipart, Read) {
  const std::string body =
      "--XX\r\nContent-Disposition: form-data; name=\"a\"\r\n\r\none\r\n--XY\r\n\r\n--XX  \r\n"
      "content-type:text/plain\r\nContent-Disposition: form-data; name=\"f\"; filename=\"x;\\\"y.txt\"\r\n\r\n"
      "\r\n-\r\n--X\r\n--XX\r\nContent-Disposition: form-data; name=e\r\n\r\n\r\n--XX--\r\nepilogue\r\n--XX\r\n";
  const std::string wanted = "[a]one\r\n--XY\r\n[f,x;\\\"y.txt,text/plain]\r\n-\r\n--X[e].";
  for (std::size_t step = 1; step < body.size() + 1; ++step) {
    EXPECT_EQ(read_form(body, step), wanted) << step;
    EXPECT_EQ(read_form("some text\r\n" + body, step), wanted) << step;
  }
  for (std::size_t size = 0; size < reloco::saturating_sum(body.find("--XX--"), 6U); ++size) {
    const std::string part = read_form(body.substr(0, size), 7);
    EXPECT_EQ(part.substr(part.size() - 1), "?") << size;
  }
}

TEST(Multipart, Refused) {
  EXPECT_EQ(read_form("--XX\r\n\r\nx\r\n--XX--", 9), "!bad");
  EXPECT_EQ(read_form("--XX\r\nContent-Disposition: form-data\r\n\r\nx", 9), "!bad");
  EXPECT_EQ(read_form("--XX\r\nContent-Disposition: attachment; name=x\r\n\r\nx", 9), "!bad");
  EXPECT_EQ(read_form("--XX\r\nno header\r\n\r\nx", 9), "!bad");
  EXPECT_EQ(read_form("--XXyy\r\n", 9), "!bad");
  EXPECT_EQ(read_form("--XX" + std::string(100, ' '), 9), "!bad");
  EXPECT_EQ(read_form("--XX\r\nX: " + std::string(200, 'a'), 9), "!full");
}

TEST(Multipart, Write) {
  reloco::splitmix64 random(4);
  const auto mark = http::make_multipart_boundary(random);
  EXPECT_FALSE(mark.view() == http::make_multipart_boundary(random).view());
  std::vector<std::byte> room(600);
  const span<std::byte> out(room.data(), room.size());
  http::multipart_writer w(out, mark.view());
  w.field("a\"b\r\n", "1").file("f", "x.bin", "image/png", string_view("\r\n--").as_bytes());
  w.begin_file("g", "", "");
  std::string body = text(w.take()) + "large";
  body += text(w.finish());
  reloco::array<char, 80> type{};
  const auto header = w.content_type(type.as_span());
  ASSERT_TRUE(header);
  const auto boundary = http::multipart_boundary(*header);
  ASSERT_TRUE(boundary);
  EXPECT_EQ(read_form(body, 50, 200, *boundary), "[a%22b%0D%0A]1[f,x.bin,image/png]\r\n--[g,]large.");
  http::multipart_writer none(out, "XX");
  EXPECT_EQ(read_form(text(none.finish()), 50), ".");
  http::multipart_writer small(out.first(20), "XX");
  small.field("a", "b");
  EXPECT_EQ(text(small.finish()), "full");
  http::multipart_writer wrong(out, "X\r\nX");
  EXPECT_EQ(text(wrong.finish()), "wrong");
  http::multipart_writer lines(out, "XX");
  lines.file("a", "b", "x\r\ny", {});
  EXPECT_EQ(text(lines.finish()), "wrong");
}

// ---- cookies

TEST(Cookies, Find) {
  static_assert(http::find_cookie("a=1; b=2;c=\"3\"", "b") == string_view("2"));
  EXPECT_EQ(http::find_cookie("a=1; b=2;c=\"3\"; b=4", "c"), string_view("\"3\""));
  EXPECT_FALSE(http::find_cookie("a=1; bb=2; b", "b").has_value());
  EXPECT_EQ(http::find_cookie("a==", "a"), string_view("="));
}

TEST(Cookies, Dates) {
  const auto read = [](string_view s) {
    const auto t = http::detail::read_cookie_date(s);
    return t ? str(t->to_rfc3339().view()) : std::string("none");
  };
  EXPECT_EQ(read("Wed, 21 Oct 2015 07:28:00 GMT"), "2015-10-21T07:28:00Z");
  EXPECT_EQ(read("Wed, 21-Oct-2015 07:28:00 GMT"), "2015-10-21T07:28:00Z");
  EXPECT_EQ(read("Wednesday, 21-Oct-15 7:28:00 GMT"), "2015-10-21T07:28:00Z");
  EXPECT_EQ(read("Wed Oct  1 07:28:00 1999"), "1999-10-01T07:28:00Z");
  EXPECT_EQ(read("1 january 70 00:00:01"), "1970-01-01T00:00:01Z");
  for (const string_view bad : {"", "Oct 2015 07:28:00", "21 Oct 07:28:00", "21 Oct 2015", "31 Feb 2015 07:28:00",
                                "21 Oct 1500 07:28:00", "21 Oct 2015 24:28:00", "21 Foo 2015 07:28:00"}) {
    EXPECT_EQ(read(bad), "none") << str(bad);
  }
}

TEST(Cookies, SetCookie) {
  const auto c = http::set_cookie::parse("id = a=b ; Domain=.example.org; path=/x; MAX-AGE=-5; Expires=Wed, 21 Oct "
                                         "2015 07:28:00 GMT; secure; HttpOnly; SameSite=Strict; new");
  ASSERT_TRUE(c);
  EXPECT_EQ(str(c->name), "id");
  EXPECT_EQ(str(c->value), "a=b");
  EXPECT_EQ(str(c->domain), "example.org");
  EXPECT_EQ(str(c->path), "/x");
  EXPECT_EQ(c->max_age, -5);
  EXPECT_TRUE(c->expires.has_value() && c->secure && c->http_only);
  EXPECT_EQ(c->same_site, http::same_site::strict);
  const auto plain = http::set_cookie::parse("a=; Max-Age=1x; path=x; expires=never");
  ASSERT_TRUE(plain);
  EXPECT_TRUE(!plain->secure && !plain->http_only && !plain->max_age && !plain->expires && plain->path.empty());
  EXPECT_FALSE(http::set_cookie::parse("=x"));
  EXPECT_FALSE(http::set_cookie::parse("x; a=b"));
  EXPECT_FALSE(http::set_cookie::parse("x=1\r\ny=2"));

  std::vector<char> memory(200);
  const span<char> room(memory.data(), memory.size());
  http::set_cookie w;
  w.name = "s";
  w.value = "1";
  EXPECT_EQ(text(w.write(room)), "s=1; Secure; HttpOnly; SameSite=Lax");
  w.path = "/";
  w.domain = "a.b";
  w.max_age = 3600;
  w.expires = at(1445412480);
  w.http_only = false;
  w.same_site = http::same_site::none;
  EXPECT_EQ(text(w.write(room)),
            "s=1; Domain=a.b; Path=/; Max-Age=3600; Expires=Wed, 21 Oct 2015 07:28:00 GMT; Secure; SameSite=None");
  EXPECT_EQ(text(w.write(room.first(50))), "full");
  w.secure = false;
  EXPECT_EQ(text(w.write(room)), "wrong"); // SameSite=None needs Secure
  const auto wrong = [&room](string_view name, string_view value, string_view path) {
    http::set_cookie x;
    x.name = name;
    x.value = value;
    x.path = path;
    return text(x.write(room)) == "wrong";
  };
  EXPECT_TRUE(wrong("a b", "1", "") && wrong("", "1", "") && wrong("a", "1;2", "") && wrong("a", "1\r\n", "") &&
              wrong("a", "1", "/\n"));
  EXPECT_TRUE(wrong("__Host-a", "1", "") && !wrong("__Host-a", "1", "/"));
}

TEST(Cookies, Jar) {
  http::cookie_jar jar(reloco::default_allocator(), 5);
  std::vector<char> memory(200);
  const span<char> room(memory.data(), memory.size());
  const auto now = at(1000);
  const auto put = [&now](http::cookie_jar &to, string_view header, string_view host, string_view path,
                          bool secure = true) {
    const auto c = http::set_cookie::parse(header);
    EXPECT_TRUE(c);
    if (!c) {
      return false;
    }
    const auto done = to.try_store(*c, host, path, secure, now);
    EXPECT_TRUE(done);
    return done.value_or(false);
  };
  EXPECT_TRUE(put(jar, "a=1", "www.example.org", "/x/y?z=/q/"));
  EXPECT_TRUE(put(jar, "b=2; Domain=example.org; Path=/; Secure", "www.example.org", "/"));
  EXPECT_TRUE(put(jar, "c=3; Max-Age=10; Path=/x/y", "www.example.org", "/"));
  EXPECT_FALSE(put(jar, "d=4; Domain=org", "www.example.org", "/"));
  EXPECT_FALSE(put(jar, "d=4; Domain=other.org", "www.example.org", "/"));
  EXPECT_FALSE(put(jar, "d=4; Domain=ww.example.org", "www.example.org", "/"));
  EXPECT_FALSE(put(jar, "d=4; Secure", "www.example.org", "/", false));
  EXPECT_FALSE(put(jar, "__Host-d=4; Secure", "www.example.org", "/"));
  EXPECT_FALSE(put(jar, "d=4; Domain=0.0.1", "127.0.0.1", "/"));
  EXPECT_EQ(jar.size(), 3U);
  EXPECT_EQ(text(jar.write("WWW.example.org", "/x/y", true, now, room)), "c=3; a=1; b=2");
  EXPECT_EQ(text(jar.write("www.example.org", "/x/y", false, now, room)), "c=3; a=1");
  EXPECT_EQ(text(jar.write("www.example.org", "/x/yy", true, now, room)), "a=1; b=2");
  EXPECT_EQ(text(jar.write("www.example.org", "/xx", true, now, room)), "b=2");
  EXPECT_EQ(text(jar.write("a.example.org", "/x/y", true, now, room)), "b=2");
  EXPECT_EQ(text(jar.write("example.com", "/x/y", true, now, room)), "");
  EXPECT_EQ(text(jar.write("www.example.org", "/x/y", true, at(1010), room)), "a=1; b=2");
  EXPECT_EQ(text(jar.write("www.example.org", "/x/y", true, now, room.first(5))), "full");
  EXPECT_TRUE(put(jar, "a=9; Path=/x", "www.example.org", "/"));
  EXPECT_EQ(jar.size(), 3U);
  EXPECT_TRUE(put(jar, "a=; Path=/x; Max-Age=0", "www.example.org", "/"));
  EXPECT_EQ(jar.size(), 2U);
  for (const string_view more : {"p=1", "q=1", "r=1", "s=1"}) {
    EXPECT_TRUE(put(jar, more, "h.net", "/"));
  }
  EXPECT_EQ(jar.size(), 5U);
  EXPECT_EQ(text(jar.write("www.example.org", "/x/y", true, now, room)), "c=3"); // b was the oldest
}

// ---- logging in

TEST(HttpAuth, Basic) {
  std::vector<char> memory(400);
  const span<char> room(memory.data(), memory.size());
  EXPECT_EQ(text(http::write_basic(room, {"Aladdin", "open sesame"})), "Basic QWxhZGRpbjpvcGVuIHNlc2FtZQ==");
  EXPECT_EQ(text(http::write_basic(room.first(30), {"Aladdin", "open sesame"})), "full");
  EXPECT_EQ(text(http::write_basic(room, {"a:b", "c"})), "wrong");
  EXPECT_EQ(text(http::write_basic(room, {"a", "c\n"})), "wrong");
  const std::string password(150, 'p');
  const std::string made = text(http::write_basic(room, {"user", string_view(password)}));
  const auto back = http::parse_basic(string_view(made), room);
  ASSERT_TRUE(back);
  EXPECT_EQ(str(back->user), "user");
  EXPECT_EQ(str(back->password), password);
  EXPECT_EQ(http::parse_basic("Digest x", room).error(), error::not_found);
  EXPECT_EQ(http::parse_basic("Basic !", room).error(), error::bad_message);
  EXPECT_EQ(http::parse_basic("Basic YWJj", room).error(), error::bad_message);
}

// The example of RFC 7616, 3.9.1, with the number that its client chose.
constexpr string_view rfc_nonce = "7ypf/xlj9XXwfDPEoM4URrv/xwf94BcCAzFZH4GiTo0v";
constexpr string_view rfc_own = "f2/wE4q74E6zIJEtWaHKaf5wv/H5QzzpXusqGemxURZJ";

TEST(HttpAuth, Rfc7616) {
  for (const bool sha : {false, true}) {
    const auto algorithm = sha ? http::digest_algorithm::sha256 : http::digest_algorithm::md5;
    const std::string right = sha ? std::string("753927fa0e85d155564e2e272a28d1802ca10daf4496794697cf8db5856cb6c1")
                                  : std::string("8ca523f5e9506fed4657c9700eebdbec");
    const auto secret = http::digest_secret({"Mufasa", "Circle of Life"}, "http-auth@example.org", algorithm);
    ASSERT_TRUE(secret);
    const std::string header =
        "Digest username=\"Mufasa\", realm=\"http-auth@example.org\", uri=\"/dir/index.html\", algorithm=" +
        (sha ? std::string("SHA-256") : std::string("MD5")) + ", nonce=\"" + str(rfc_nonce) +
        "\", nc=00000001, cnonce=\"" + str(rfc_own) + "\", qop=auth, response=\"" + right + "\", opaque=\"x\"";
    const auto a = http::digest_answer::parse(string_view(header));
    ASSERT_TRUE(a);
    EXPECT_EQ(str(a->user), "Mufasa");
    EXPECT_TRUE(a->check(secret->view(), "GET", "/dir/index.html"));
    EXPECT_EQ(a->check(secret->view(), "POST", "/dir/index.html").error(), error::security_violation);
    EXPECT_EQ(a->check(secret->view(), "GET", "/dir/index").error(), error::security_violation);
    EXPECT_EQ(a->check("", "GET", "/dir/index.html").error(), error::security_violation);
  }
}

TEST(HttpAuth, DigestBothWays) {
  std::vector<char> memory(600);
  const span<char> room(memory.data(), memory.size());
  std::vector<char> others(600);
  const span<char> more(others.data(), others.size());
  const reloco::array<std::byte, 32> key{};
  reloco::splitmix64 random(5);
  const auto nonce = http::digest_nonce::make(key.as_span(), at(1000));
  ASSERT_TRUE(nonce);
  for (const auto algorithm : {http::digest_algorithm::md5, http::digest_algorithm::sha256}) {
    for (const bool session : {false, true}) {
      std::string header = "Basic realm=\"a, Digest b\", " +
                           text(http::write_digest_challenge(room, "it, em", nonce->view(), true, algorithm));
      if (session) {
        const std::string name = algorithm == http::digest_algorithm::md5 ? std::string("MD5") : std::string("SHA-256");
        const std::size_t at = header.find(name);
        ASSERT_NE(at, std::string::npos);
        header.insert(at + name.size(), "-sess");
      }
      header += ", Other x=1, nonce=5";
      const auto c = http::digest_challenge::parse(string_view(header));
      ASSERT_TRUE(c);
      EXPECT_TRUE(c->stale && c->with_count);
      EXPECT_EQ(c->values.session, session);
      EXPECT_EQ(str(c->values.realm), "it, em");
      const std::string sent =
          text(http::write_digest_answer(more, *c, {"ann", "pw"}, "GET", "/a?b=c,d", 0x1A, random));
      const auto a = http::digest_answer::parse(string_view(sent));
      ASSERT_TRUE(a) << sent;
      EXPECT_EQ(str(a->count), "0000001a");
      EXPECT_TRUE(http::digest_nonce::is_fresh(a->values.nonce, key.as_span(), at(1300)));
      EXPECT_FALSE(http::digest_nonce::is_fresh(a->values.nonce, key.as_span(), at(1301)));
      EXPECT_FALSE(http::digest_nonce::is_fresh(a->values.nonce, key.as_span(), at(999)));
      const auto secret = http::digest_secret({"ann", "pw"}, "it, em", algorithm);
      ASSERT_TRUE(secret);
      EXPECT_TRUE(a->check(secret->view(), "GET", "/a?b=c,d"));
      const auto wrong = http::digest_secret({"ann", "pW"}, "it, em", algorithm);
      ASSERT_TRUE(wrong);
      EXPECT_FALSE(a->check(wrong->view(), "GET", "/a?b=c,d"));
    }
  }
}

TEST(HttpAuth, DigestRefused) {
  const auto why = [](string_view s) {
    const auto c = http::digest_challenge::parse(s);
    error out{};
    if (!c) {
      out = c.error();
    }
    return out;
  };
  EXPECT_EQ(why("Basic realm=x"), error::not_found);
  EXPECT_EQ(why(""), error::not_found);
  EXPECT_EQ(why("Digest realm=x"), error::bad_message);
  EXPECT_EQ(why("Digest nonce=x"), error{});
  // What would end the quotes in the answer, and begin a field of its own there.
  EXPECT_EQ(why("Digest nonce=x\"y\""), error::bad_message);
  EXPECT_EQ(why(R"(Digest nonce="a\\"b"")"), error::bad_message);
  EXPECT_EQ(why(R"(Digest nonce="a\")"), error::bad_message);
  EXPECT_EQ(why(R"(Digest nonce="a\"b\\")"), error{});
  EXPECT_EQ(why("Digest nonce=\"a\rb\""), error::bad_message);
  EXPECT_EQ(why("Digest nonce=x, algorithm=SHA-512-256"), error::unsupported_operation);
  EXPECT_EQ(why("Digest nonce=x, qop=\"auth-int\""), error::unsupported_operation);
  EXPECT_EQ(why("Digest nonce=x, qop=\"auth-int, auth\""), error{});
  EXPECT_EQ(http::digest_answer::parse("Digest username=x").error(), error::bad_message);
  EXPECT_EQ(http::digest_answer::parse("Basic x").error(), error::not_found);
  EXPECT_FALSE(http::digest_nonce::is_fresh("x", {}, at(0)));
  // Without qop, as RFC 2069 has it; the digest is that of "u:r:p", "n" and "GET:/", by Python's hashlib.
  const auto old = http::digest_challenge::parse("Digest realm=r, nonce=n");
  ASSERT_TRUE(old);
  std::vector<char> memory(300);
  const span<char> room(memory.data(), memory.size());
  reloco::splitmix64 random(5);
  const std::string sent = text(http::write_digest_answer(room, *old, {"u", "p"}, "GET", "/", 1, random));
  EXPECT_NE(sent.find("response=\"f23121ca97143c6b358da620220c83b4\""), std::string::npos) << sent;
  EXPECT_EQ(sent.find("cnonce"), std::string::npos);
  EXPECT_EQ(text(http::write_digest_answer(room, *old, {"u\"", "p"}, "GET", "/", 1, random)), "wrong");
  EXPECT_EQ(text(http::write_digest_answer(room.first(20), *old, {"u", "p"}, "GET", "/", 1, random)), "full");
}

TEST(HttpAuth, Md5) {
  const auto of = [](const std::string &s) {
    reloco::detail::md5_hasher h;
    h.update(string_view(s).as_bytes());
    const auto d = h.finish();
    reloco::array<char, 32> out{};
    EXPECT_TRUE(reloco::hex_encode(d.as_span(), out.as_span()));
    return str(string_view(span<const char>(out.as_span())));
  };
  EXPECT_EQ(of(""), "d41d8cd98f00b204e9800998ecf8427e");
  EXPECT_EQ(of("abc"), "900150983cd24fb0d6963f7d28e17f72");
  EXPECT_EQ(of("12345678901234567890123456789012345678901234567890123456789012345678901234567890"),
            "57edf4a22be3c955ac49da2e2107b67a");
}

} // namespace
