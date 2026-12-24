// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/buf_io.hpp>
#include <reloco/cell.hpp>
#include <reloco/posix/pipe.hpp>
#include <reloco/rc.hpp>

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>

namespace {

using reloco::buf_reader;
using reloco::buf_writer;
using reloco::error;
using reloco::result;
using reloco::string_view;

std::string text_of(reloco::span<const std::byte> bytes) {
  std::string text;
  for (const std::byte b : bytes) {
    text.push_back(static_cast<char>(b));
  }
  return text;
}

std::string text_of(const reloco::string &s) { return text_of(reloco::span<const char>(s).as_bytes()); }

// Gives out a text at most `step` bytes at a time, with an interruption before each part, and counts the reads.
class RELOCO_POINTER text_source {
public:
  text_source(string_view text RELOCO_LIFETIMEBOUND, std::size_t step) noexcept : text_(text), step_(step) {}
  result<std::size_t> read(reloco::span<std::byte> out) const noexcept {
    interrupt_.set(!interrupt_.get());
    if (interrupt_.get()) {
      return reloco::unexpected(error::interrupted);
    }
    reads_.set(reads_.get() + 1);
    const auto left = reloco::span<const char>(text_).as_bytes().subspan(at_.get());
    const auto part = left.first(std::min({step_, left.size(), out.size()}));
    std::copy(part.begin(), part.end(), out.begin());
    at_.set(at_.get() + part.size());
    return part.size();
  }
  [[nodiscard]] int reads() const noexcept { return reads_.get(); }

private:
  string_view text_;
  std::size_t step_;
  reloco::cell<std::size_t> at_{0};
  reloco::cell<bool> interrupt_{false};
  reloco::cell<int> reads_{0};
};

TEST(BufReader, ReadsLinesAcrossRefills) {
  auto in = buf_reader<text_source>::try_create(text_source("one\r\n\ntwo\rx\nlast", 2), 3);
  ASSERT_TRUE(in);
  reloco::string line;
  for (const char *const expected : {"one", "", "two\rx", "last"}) {
    ASSERT_EQ(in->next_line(line).value(), true);
    EXPECT_EQ(text_of(line), expected);
  }
  EXPECT_EQ(in->next_line(line).value(), false);
  EXPECT_TRUE(line.empty());
}

TEST(BufReader, LimitsALine) {
  auto in = buf_reader<text_source>::try_create(text_source("abcdefgh\nab\n", 100));
  ASSERT_TRUE(in);
  reloco::string line;
  EXPECT_EQ(in->next_line(line, 5).error(), error::capacity_exceeded);
  EXPECT_EQ(text_of(line), "abcde");
  EXPECT_EQ(in->next_line(line, 5).value(), true);
  EXPECT_EQ(text_of(line), "fgh");
  EXPECT_EQ(in->next_line(line, 3).value(), true); // the terminator counts
  EXPECT_EQ(text_of(line), "ab");
}

TEST(BufReader, ReadsBytes) {
  EXPECT_EQ(buf_reader<text_source>::try_create(text_source("", 1), 0).error(), error::invalid_argument);
  auto in = buf_reader<text_source>::try_create(text_source("0123456789;rest", 100), 4);
  ASSERT_TRUE(in);
  reloco::array<std::byte, 3> three{};
  ASSERT_TRUE(in->read_exact(three));
  EXPECT_EQ(text_of(three), "012");
  EXPECT_EQ(text_of(in->buffered()), "3");
  EXPECT_EQ(in->source().reads(), 1);
  EXPECT_EQ(in->read(three).value(), 1U); // only what is there
  {
    const auto have = in->fill_buf();
    ASSERT_TRUE(have);
    EXPECT_EQ(text_of(*have), "4567");
  }
  in->consume(2);
  reloco::vector<std::byte> out;
  EXPECT_EQ(in->read_until(std::byte{';'}, out).value(), 5U);
  EXPECT_EQ(text_of(out), "6789;");
  EXPECT_EQ(in->read_until(std::byte{';'}, out).value(), 4U);
  EXPECT_EQ(text_of(out), "6789;rest");
  EXPECT_EQ(in->read_until(std::byte{';'}, out).value(), 0U);
  EXPECT_EQ(in->read(three).value(), 0U);
  EXPECT_EQ(in->read_exact(three).error(), error::out_of_bounds);
}

TEST(BufReader, ReadsLargePartsDirectly) {
  auto in = buf_reader<text_source>::try_create(text_source("0123456789", 100), 4);
  ASSERT_TRUE(in);
  reloco::array<std::byte, 8> eight{};
  EXPECT_EQ(in->read(eight).value(), 8U);
  EXPECT_TRUE(in->buffered().empty());
}

struct sink_state {
  std::string got;
  std::size_t room = 1000; // then try_again
  int writes = 0;
  bool stuck = false;
};

// Takes at most 3 bytes a time, and shares what it got with the test.
class text_sink {
public:
  explicit text_sink(reloco::rc<reloco::ref_cell<sink_state>> state) noexcept : state_(std::move(state)) {}
  result<std::size_t> write(reloco::span<const std::byte> bytes) const noexcept {
    auto s = state_->borrow_mut();
    if (s->stuck) {
      return std::size_t{0};
    }
    if (++s->writes % 2 == 0) {
      return reloco::unexpected(error::interrupted);
    }
    const std::size_t n = std::min({bytes.size(), s->room, std::size_t{3}});
    if (n == 0) {
      return reloco::unexpected(error::try_again);
    }
    s->got += text_of(bytes.first(n));
    s->room -= n;
    return n;
  }

private:
  reloco::rc<reloco::ref_cell<sink_state>> state_;
};

class BufWriter : public ::testing::Test {
protected:
  void SetUp() override {
    auto made = reloco::try_create_rc<reloco::ref_cell<sink_state>>();
    ASSERT_TRUE(made);
    state_ = std::move(*made);
  }
  [[nodiscard]] result<buf_writer<text_sink>> writer(std::size_t capacity) const {
    return buf_writer<text_sink>::try_create(text_sink(state_), capacity);
  }
  [[nodiscard]] std::string got() const {
    const auto s = state_->borrow();
    return s->got;
  }

  void set_room(std::size_t room) const {
    auto s = state_->borrow_mut();
    s->room = room;
  }
  void get_stuck() const {
    auto s = state_->borrow_mut();
    s->stuck = true;
  }

  reloco::rc<reloco::ref_cell<sink_state>> state_;
};

TEST_F(BufWriter, HoldsBackSmallWrites) {
  auto out = writer(8);
  ASSERT_TRUE(out);
  EXPECT_TRUE(out->write_all("abc"));
  EXPECT_TRUE(out->write_all("defgh"));
  EXPECT_EQ(got(), "");
  EXPECT_EQ(out->buffered(), 8U);
  EXPECT_TRUE(out->write_all("i"));
  EXPECT_EQ(got(), "abcdefgh");
  EXPECT_TRUE(out->write_all("0123456789")); // more than the buffer: written at once, in order
  EXPECT_EQ(got(), "abcdefghi0123456789");
  EXPECT_TRUE(out->write_all("z"));
  EXPECT_TRUE(out->flush());
  EXPECT_EQ(got(), "abcdefghi0123456789z");
}

TEST_F(BufWriter, KeepsWhatCouldNotBeWritten) {
  auto out = writer(16);
  ASSERT_TRUE(out);
  EXPECT_TRUE(out->write_all("0123456789"));
  set_room(4);
  EXPECT_EQ(out->flush().error(), error::try_again);
  EXPECT_EQ(out->buffered(), 6U);
  set_room(100);
  EXPECT_TRUE(out->write_all("0123456789ab")); // does not fit behind the rest
  EXPECT_TRUE(out->flush());
  EXPECT_EQ(got(), "01234567890123456789ab");
  get_stuck();
  EXPECT_TRUE(out->write_all("x"));
  EXPECT_EQ(out->flush().error(), error::io_error);
}

TEST_F(BufWriter, WritesTheRestOnceWhenItEnds) {
  {
    auto out = writer(16);
    ASSERT_TRUE(out);
    EXPECT_TRUE(out->write_all("abc"));
    auto moved = std::move(*out);
    EXPECT_TRUE(moved.write_all("def"));
  }
  EXPECT_EQ(got(), "abcdef");
  auto out = writer(16);
  ASSERT_TRUE(out);
  EXPECT_TRUE(out->write_all("ghi"));
  EXPECT_TRUE(std::move(*out).into_inner());
  EXPECT_EQ(got(), "abcdefghi");
}

#if RELOCO_HAS_POSIX_OS
TEST(BufIo, WorksOnDescriptors) {
  const auto ends = reloco::posix::make_pipe();
  ASSERT_TRUE(ends);
  {
    auto out = buf_writer<reloco::c_fd>::try_create(ends->writer.borrow());
    ASSERT_TRUE(out);
    for (int i = 0; i < 100; ++i) {
      EXPECT_TRUE(out->write_all("line\n"));
    }
    EXPECT_TRUE(out->flush());
    EXPECT_TRUE(out->write_all("end\n"));
  }
  auto in = buf_reader<reloco::c_fd>::try_create(ends->reader.borrow(), 7);
  ASSERT_TRUE(in);
  reloco::string line;
  for (int i = 0; i < 100; ++i) {
    ASSERT_EQ(in->next_line(line).value(), true);
    EXPECT_EQ(text_of(line), "line");
  }
  ASSERT_EQ(in->next_line(line).value(), true);
  EXPECT_EQ(text_of(line), "end");
}
#endif

} // namespace
