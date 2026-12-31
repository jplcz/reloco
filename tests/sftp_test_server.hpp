// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// A server of SFTP with files in memory, for the tests of sftp.hpp and io/sftp.hpp.

#include <reloco/byte_cursor.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/sftp.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <map>
#include <string>
#include <vector>

namespace sftp_test {

namespace sftp = reloco::sftp;
namespace wire = reloco::sftp::detail;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;

inline void append(bytes &to, span<const std::byte> what) {
  for (const std::byte b : what) {
    to.push_back(b);
  }
}
inline bytes to_bytes(string_view s) {
  bytes b;
  append(b, s.as_bytes());
  return b;
}
inline std::string text_of(string_view s) {
  std::string t;
  for (const char c : s) {
    t.push_back(c);
  }
  return t;
}

class server {
public:
  std::map<std::string, bytes> files{};
  bool extended{true};
  bytes said{}; // to the client

  void hear(span<const std::byte> b) {
    append(heard_, b);
    while (heard_.size() >= 4) {
      reloco::byte_reader in(heard_);
      const auto size = in.try_read_be<std::uint32_t>();
      ASSERT_TRUE(size);
      if (heard_.size() < 4 + std::size_t{*size}) {
        return;
      }
      bytes one;
      append(one, span<const std::byte>(heard_).subspan(4, *size));
      bytes rest;
      append(rest, span<const std::byte>(heard_).subspan(4 + std::size_t{*size}));
      heard_ = rest;
      answer(one);
    }
  }

private:
  /** @brief Sends a message whose parts @p fill writes. */
  template <typename Fill> void say(std::uint8_t type, const Fill &fill) {
    bytes room(70000);
    std::size_t size = 0;
    {
      wire::writer w(span<std::byte>(room).subspan(5));
      fill(w);
      ASSERT_TRUE(w.ok());
      size = w.size();
      wire::writer head(span<std::byte>(room).first(5));
      head.number(static_cast<std::uint32_t>(size + 1));
      head.byte(type);
    }
    append(said, span<const std::byte>(room).first(size + 5));
  }
  void status(std::uint32_t id, std::uint32_t code) {
    say(wire::msg_status, [id, code](wire::writer &w) {
      w.number(id);
      w.number(code);
      w.text(code == 0 ? "Success" : "No");
      w.text("en");
    });
  }
  void handle(std::uint32_t id, const std::string &name) {
    say(wire::msg_handle, [id, &name](wire::writer &w) {
      w.number(id);
      w.text(string_view(name.data(), name.size()));
    });
  }
  static sftp::attributes what_of(std::size_t size) {
    sftp::attributes a;
    a.size = size;
    a.mode = 0100644U;
    a.accessed = 5U;
    a.modified = 6U;
    return a;
  }
  void answer(const bytes &one) {
    reloco::byte_reader in(one);
    const auto type = in.try_read_u8();
    const auto id = in.try_read_be<std::uint32_t>();
    ASSERT_TRUE(type && id);
    if (*type == wire::msg_init) {
      EXPECT_EQ(*id, 3U);
      const bool more = extended;
      say(wire::msg_version, [more](wire::writer &w) {
        w.number(3);
        w.text("something@example.org");
        w.text("7");
        if (more) {
          w.text(wire::rename_name);
          w.text("1");
          w.text(wire::sync_name);
          w.text("1");
        }
      });
      return;
    }
    const auto first = wire::read_text(in);
    ASSERT_TRUE(first);
    const std::string name = text_of(*first);
    const auto file = files.find(name);
    const bool there = file != files.end();
    switch (*type) {
    case wire::msg_open: {
      const auto flags = in.try_read_be<std::uint32_t>();
      sftp::attributes what;
      const auto had = wire::read_attributes(in, what);
      ASSERT_TRUE(flags && had);
      if ((*flags & 8U) == 0 && !there) {
        status(*id, 2);
        return;
      }
      if ((*flags & 16U) != 0 || !there) {
        files[name] = bytes();
      }
      handle(*id, name);
      return;
    }
    case wire::msg_opendir:
      left_ = files.size();
      handle(*id, name);
      return;
    case wire::msg_readdir:
      list(*id);
      return;
    case wire::msg_close:
      status(*id, 0);
      return;
    case wire::msg_read: {
      const auto at = in.try_read_be<std::uint64_t>();
      const auto size = in.try_read_be<std::uint32_t>();
      ASSERT_TRUE(at && size && there);
      read(*id, name, *at, *size);
      return;
    }
    case wire::msg_write: {
      const auto at = in.try_read_be<std::uint64_t>();
      const auto data = wire::read_bytes(in);
      ASSERT_TRUE(at && data && there);
      put(name, static_cast<std::size_t>(*at), *data);
      status(*id, 0);
      return;
    }
    case wire::msg_stat:
    case wire::msg_lstat:
    case wire::msg_fstat:
      if (there) {
        const auto a = what_of(files[name].size());
        const std::uint32_t to = *id;
        say(wire::msg_attributes, [to, &a](wire::writer &w) {
          w.number(to);
          w.all_of(a);
        });
      } else {
        status(*id, 2);
      }
      return;
    case wire::msg_realpath: {
      const std::uint32_t to = *id;
      say(wire::msg_name, [to](wire::writer &w) {
        w.number(to);
        w.number(1);
        w.text("/home/me");
        w.text("");
        w.all_of({});
      });
      return;
    }
    case wire::msg_remove:
      status(*id, there ? 0 : 2);
      files.erase(name);
      return;
    case wire::msg_rename: {
      const auto to = wire::read_text(in);
      ASSERT_TRUE(to);
      rename(*id, name, text_of(*to), false);
      return;
    }
    case wire::msg_extended: {
      const auto a = wire::read_text(in);
      ASSERT_TRUE(a);
      if (name == text_of(wire::sync_name)) {
        status(*id, 0);
        return;
      }
      ASSERT_EQ(name, text_of(wire::rename_name));
      const auto b = wire::read_text(in);
      ASSERT_TRUE(b);
      rename(*id, text_of(*a), text_of(*b), true);
      return;
    }
    default:
      status(*id, 8);
      return;
    }
  }
  void rename(std::uint32_t id, const std::string &from, const std::string &to, bool replace) {
    if (files.count(from) == 0) {
      status(id, 2);
    } else if (!replace && files.count(to) != 0) {
      status(id, 4);
    } else {
      const bytes what = files[from];
      files.erase(from);
      files[to] = what;
      status(id, 0);
    }
  }
  void put(const std::string &name, std::size_t at, span<const std::byte> data) {
    bytes &f = files[name];
    f.resize(std::max(f.size(), at + data.size()));
    for (std::size_t i = 0; i < data.size(); ++i) {
      f.at(at + i) = data[i];
    }
  }
  void read(std::uint32_t id, const std::string &name, std::uint64_t at, std::uint32_t size) {
    const bytes f = files[name];
    if (at >= f.size()) {
      status(id, 1);
      return;
    }
    const auto from = static_cast<std::size_t>(at);
    const auto part = span<const std::byte>(f).subspan(from).first(std::min<std::size_t>(size, f.size() - from));
    say(wire::msg_data, [id, part](wire::writer &w) {
      w.number(id);
      w.bytes(part);
    });
  }
  /** @brief Two files at a time. */
  void list(std::uint32_t id) {
    if (left_ == 0) {
      status(id, 1);
      return;
    }
    std::vector<std::string> names;
    for (const auto &f : files) {
      names.push_back(f.first);
    }
    const std::size_t from = names.size() - left_;
    const std::size_t count = std::min<std::size_t>(left_, 2);
    left_ -= count;
    say(wire::msg_name, [id, from, count, &names](wire::writer &w) {
      w.number(id);
      w.number(static_cast<std::uint32_t>(count));
      for (std::size_t i = 0; i < count; ++i) {
        const std::string &n = names.at(from + i);
        w.text(string_view(n.data(), n.size()));
        w.text("-rw-r--r--");
        w.all_of(what_of(1));
      }
    });
  }

  bytes heard_{};
  std::size_t left_{0};
};

} // namespace sftp_test
