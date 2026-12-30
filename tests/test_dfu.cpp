// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// dfu.hpp, with a host as dfu-util is one.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/dfu.hpp>
#include <reloco/hex.hpp>
#include <reloco/int_ops.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace {

using reloco::dfu_device;
using reloco::dfu_options;
using reloco::dfu_request;
using reloco::dfu_state;
using reloco::dfu_status;
using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;

span<const std::byte> view(const bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
span<std::byte> room(bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }

struct memory {
  bytes data{};
  std::size_t largest{5000};
  bool finished{false};
  bool good{true};

  result<void> write(std::size_t offset, span<const std::byte> piece) noexcept {
    EXPECT_FALSE(piece.empty());
    if (offset == 0) {
      data.clear();
    }
    EXPECT_EQ(offset, data.size());
    if (reloco::saturating_sum(offset, piece.size()) > largest) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    for (const std::byte b : piece) {
      data.push_back(b);
    }
    return {};
  }
  result<void> finish(std::size_t size) noexcept {
    EXPECT_EQ(size, data.size());
    finished = true;
    return good ? result<void>() : result<void>(reloco::unexpected(error::security_violation));
  }
  result<std::size_t> read(std::size_t offset, span<std::byte> out) noexcept {
    const auto rest = view(data).subspan(std::min(offset, data.size()));
    const std::size_t n = std::min(rest.size(), out.size());
    out.first(n).copy_from(rest.first(n));
    return n;
  }
};
struct write_only {
  result<void> write(std::size_t, span<const std::byte>) noexcept { return {}; }
  result<void> finish(std::size_t) noexcept { return reloco::unexpected(error::io_error); }
};

template <typename Device>
result<std::size_t> ask(Device &d, dfu_request r, std::uint16_t value, span<std::byte> data) {
  return d.control(static_cast<std::uint8_t>(r), value, data);
}
/** The state after GET_STATUS, which must not be an error of the request. */
template <typename Device> dfu_state status(Device &d) {
  reloco::array<std::byte, 6> s{};
  EXPECT_EQ(ask(d, dfu_request::get_status, 0, s.as_span()).value_or(0), 6U);
  EXPECT_EQ(s[0], static_cast<std::byte>(d.status()));
  EXPECT_EQ(s[4], static_cast<std::byte>(d.state()));
  return d.state();
}
template <typename Device> dfu_state download(Device &d, bytes file, std::size_t piece) {
  std::uint16_t block = 0;
  for (std::size_t at = 0; at < file.size(); at += piece) {
    if (!ask(d, dfu_request::download, block, room(file).subspan(at, std::min(piece, file.size() - at)))) {
      return dfu_state::error;
    }
    ++block;
    if (const auto s = status(d); s != dfu_state::download_idle) {
      return s;
    }
  }
  EXPECT_TRUE(ask(d, dfu_request::download, block, {}));
  return status(d);
}
template <typename Device> bytes upload(Device &d, std::size_t piece) {
  bytes out;
  bytes part(piece);
  for (std::uint16_t block = 0;; ++block) {
    const auto n = ask(d, dfu_request::upload, block, room(part));
    EXPECT_TRUE(n);
    if (!n) {
      return out;
    }
    for (const std::byte b : view(part).first(*n)) {
      out.push_back(b);
    }
    if (*n < piece) {
      return out;
    }
  }
}
bytes some(std::size_t n) {
  bytes out;
  for (std::size_t i = 0; i < n; ++i) {
    out.push_back(static_cast<std::byte>(i * 7 + i / 256));
  }
  return out;
}

TEST(Dfu, SendsAndReads) {
  for (const std::size_t size : {1U, 63U, 64U, 65U, 5000U}) {
    memory m;
    dfu_options o;
    o.transfer_size = 64;
    dfu_device<memory> d(m, o);
    EXPECT_TRUE(d.options().can_upload);
    EXPECT_EQ(download(d, some(size), 64), dfu_state::manifest_wait_reset);
    EXPECT_TRUE(d.restart_wanted());
    EXPECT_TRUE(m.finished);
    EXPECT_EQ(m.data, some(size));
    d.bus_reset();
    EXPECT_TRUE(d.restart_wanted()); // still

    dfu_device<memory> again(m, o);
    EXPECT_EQ(upload(again, 64), some(size));
    EXPECT_EQ(again.state(), dfu_state::idle);
  }
}
TEST(Dfu, StaysIfItCan) {
  memory m;
  dfu_options o;
  o.tolerates_manifestation = true;
  dfu_device<memory> d(m, o);
  EXPECT_EQ(download(d, some(2000), 1024), dfu_state::idle);
  EXPECT_EQ(download(d, some(1000), 1024), dfu_state::idle);
  EXPECT_FALSE(d.restart_wanted());
  EXPECT_EQ(m.data, some(1000));
}
TEST(Dfu, SaysWhatIsWrong) {
  memory m;
  m.largest = 100;
  dfu_device<memory> d(m);
  EXPECT_EQ(download(d, some(200), 64), dfu_state::error);
  EXPECT_EQ(d.status(), dfu_status::err_address);
  EXPECT_FALSE(m.finished);
  EXPECT_FALSE(ask(d, dfu_request::abort, 0, {}));
  EXPECT_TRUE(ask(d, dfu_request::clear_status, 0, {}));
  EXPECT_EQ(status(d), dfu_state::idle);

  memory other;
  other.good = false;
  dfu_device<memory> e(other);
  EXPECT_EQ(download(e, some(80), 64), dfu_state::error);
  EXPECT_EQ(e.status(), dfu_status::err_file);
  EXPECT_FALSE(e.restart_wanted());
  EXPECT_TRUE(ask(e, dfu_request::clear_status, 0, {}));

  write_only w;
  dfu_device<write_only> none(w);
  EXPECT_FALSE(none.options().can_upload);
  bytes part(64);
  EXPECT_FALSE(ask(none, dfu_request::upload, 0, room(part)));
  EXPECT_EQ(status(none), dfu_state::error);
  EXPECT_EQ(none.status(), dfu_status::err_stalled_packet);
  EXPECT_TRUE(ask(none, dfu_request::clear_status, 0, {}));
  EXPECT_EQ(download(none, some(80), 64), dfu_state::error);
  EXPECT_EQ(none.status(), dfu_status::err_write);
}
TEST(Dfu, RefusesWhatIsOutOfOrder) {
  bytes piece = some(64);
  const auto fails = [&piece](auto &&steps) {
    memory m;
    dfu_options o;
    o.transfer_size = 64;
    dfu_device<memory> d(m, o);
    EXPECT_FALSE(steps(d, room(piece)));
    EXPECT_EQ(d.state(), dfu_state::error);
    EXPECT_EQ(d.status(), dfu_status::err_stalled_packet);
    EXPECT_FALSE(m.finished);
  };
  using device = dfu_device<memory>;
  using data = span<std::byte>;
  fails([](device &d, data) { return ask(d, dfu_request::download, 0, {}); }); // an empty file
  fails([](device &d, data p) {
    EXPECT_TRUE(ask(d, dfu_request::download, 0, p));
    return ask(d, dfu_request::download, 1, p); // without asking for the status
  });
  fails([](device &d, data p) {
    EXPECT_TRUE(ask(d, dfu_request::download, 0, p));
    EXPECT_EQ(status(d), dfu_state::download_idle);
    return ask(d, dfu_request::download, 0, p); // the same block again
  });
  fails([](device &d, data p) {
    EXPECT_TRUE(ask(d, dfu_request::download, 0, p));
    EXPECT_EQ(status(d), dfu_state::download_idle);
    return ask(d, dfu_request::upload, 0, p);
  });
  fails([](device &d, data) {
    bytes more(65);
    return ask(d, dfu_request::download, 0, room(more));
  });
  fails([](device &d, data p) { return ask(d, dfu_request::get_status, 0, p.first(5)); });
  fails([](device &d, data) { return ask(d, dfu_request::detach, 0, {}); });
  fails([](device &d, data) { return ask(d, dfu_request::clear_status, 0, {}); });
  fails([](device &d, data) { return d.control(77, 0, {}); });

  memory m;
  device d(m);
  EXPECT_TRUE(ask(d, dfu_request::download, 5, room(piece)));
  EXPECT_EQ(status(d), dfu_state::download_idle);
  EXPECT_EQ(d.received(), 64U);
  d.bus_reset();
  EXPECT_EQ(d.state(), dfu_state::idle);
  EXPECT_TRUE(ask(d, dfu_request::download, 0, room(piece)));
  EXPECT_TRUE(ask(d, dfu_request::abort, 0, {}));
  EXPECT_EQ(download(d, some(80), 64), dfu_state::manifest_wait_reset);
  EXPECT_EQ(m.data, some(80));
  EXPECT_FALSE(ask(d, dfu_request::download, 0, room(piece)));
  EXPECT_TRUE(d.restart_wanted());
}
TEST(Dfu, Runtime) {
  reloco::dfu_runtime d;
  reloco::array<std::byte, 6> s{};
  EXPECT_EQ(d.control(3, s.as_span()).value_or(0), 6U);
  EXPECT_EQ(s[4], std::byte{0});
  EXPECT_FALSE(d.control(1, s.as_span()));
  EXPECT_FALSE(d.detach_wanted());
  EXPECT_TRUE(d.control(0, {}));
  EXPECT_TRUE(d.detach_wanted());
  EXPECT_EQ(d.control(5, s.as_span()).value_or(0), 1U);
  EXPECT_EQ(s[0], std::byte{1});
  EXPECT_FALSE(d.control(3, s.as_span().first(5)));
  dfu_options o;
  o.transfer_size = 0x1234;
  EXPECT_EQ(reloco::dfu_functional_descriptor(o),
            (reloco::array<std::uint8_t, 9>{9, 0x21, 9, 255, 0, 0x34, 0x12, 0x10, 0x01}));
}
TEST(Dfu, Files) {
  bytes file;
  for (const char c : string_view("firmware")) {
    file.push_back(static_cast<std::byte>(c));
  }
  EXPECT_EQ(reloco::read_dfu_file(view(file)).error(), error::not_found);
  const auto suffix = reloco::make_dfu_suffix(view(file), {0x1234, 0x5678, 0x0102});
  reloco::array<std::byte, 16> expected{}; // the checksum by Python's zlib
  ASSERT_TRUE(reloco::hex_decode("020178563412000155464410d61f0186", expected.as_span()));
  EXPECT_EQ(suffix, expected);
  for (const std::byte b : suffix) {
    file.push_back(b);
  }
  const auto r = reloco::read_dfu_file(view(file));
  ASSERT_TRUE(r);
  EXPECT_EQ(string_view::from_bytes(r->firmware), "firmware");
  EXPECT_EQ(r->suffix.vendor, 0x1234);
  EXPECT_EQ(r->suffix.product, 0x5678);
  EXPECT_EQ(r->suffix.release, 0x0102);
  for (std::size_t i = 0; i < file.size(); ++i) {
    bytes bad = file;
    bad.at(i) ^= std::byte{4};
    EXPECT_FALSE(reloco::read_dfu_file(view(bad))) << i;
  }
  EXPECT_FALSE(reloco::read_dfu_file(view(file).last(16))); // another file's
}

} // namespace
