// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// raft.hpp: whatever another member sends, one node never asks its log for what is not there, does not take back what
// was agreed on, and always comes to an end. The input is a list of messages and of moments that pass.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/byte_cursor.hpp>
#include <reloco/duration.hpp>
#include <reloco/instant.hpp>
#include <reloco/raft.hpp>
#include <reloco/span.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

namespace raft = reloco::raft;
using reloco::error;
using reloco::result;
using reloco::span;

/** @brief Keeps only terms and kinds, and the data as vectors, so that asan sees each access. */
class log {
public:
  explicit log(const raft::members &all) { base_.members = all; }
  result<raft::ballot> ballot() const { return ballot_; }
  result<void> save(const raft::ballot &b) {
    RELOCO_FUZZ_CHECK(b.term >= ballot_.term);
    RELOCO_FUZZ_CHECK(b.term != ballot_.term || ballot_.vote == 0 || b.vote == ballot_.vote);
    ballot_ = b;
    return {};
  }
  const raft::snapshot &snapshot() const { return base_; }
  std::uint64_t last() const { return base_.index + entries_.size(); }
  result<std::uint64_t> term_at(std::uint64_t i) const {
    return i == base_.index ? base_.term : entries_.at(static_cast<std::size_t>(i - base_.index - 1)).term;
  }
  result<raft::entry> at(std::uint64_t i) const {
    const one &o = entries_.at(static_cast<std::size_t>(i - base_.index - 1));
    raft::entry e;
    e.term = o.term;
    e.kind = o.kind;
    e.data = reloco_fuzz::in_span(o.data, o.data.size());
    return e;
  }
  result<void> append(const raft::entry &e) {
    one o{e.term, e.kind, {}};
    for (const std::byte b : e.data) {
      o.data.push_back(b);
    }
    entries_.push_back(o);
    return {};
  }
  result<void> cut(std::uint64_t i) {
    RELOCO_FUZZ_CHECK(i > base_.index && i <= last());
    entries_.resize(static_cast<std::size_t>(i - base_.index - 1));
    return {};
  }
  result<void> sync() { return {}; }
  result<std::size_t> read_snapshot(std::uint64_t offset, span<std::byte> to) {
    RELOCO_FUZZ_CHECK(offset < base_.size && to.size() <= base_.size - offset);
    std::fill(to.begin(), to.end(), std::byte{1});
    return to.size();
  }
  result<void> write_snapshot(const raft::snapshot &s, std::uint64_t offset, span<const std::byte> part, bool end) {
    RELOCO_FUZZ_CHECK(offset == 0 || offset == got_);
    got_ = offset + part.size();
    RELOCO_FUZZ_CHECK(end == (got_ == s.size));
    if (end) {
      base_ = s;
      entries_.clear();
    }
    return {};
  }

private:
  struct one {
    std::uint64_t term;
    raft::entry_kind kind;
    std::vector<std::byte> data;
  };
  raft::ballot ballot_{};
  raft::snapshot base_{};
  std::vector<one> entries_{};
  std::uint64_t got_{0};
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  raft::members all;
  for (raft::node_id id = 1; id <= 3; ++id) {
    RELOCO_FUZZ_CHECK_OK(all.set({id, true}));
  }
  log disk(all);
  raft::node<log> node(1, disk, 1);
  reloco::instant now = reloco::instant() + reloco::duration::from_secs(1000);
  RELOCO_FUZZ_CHECK_OK(node.start(now));
  std::vector<std::byte> room(raft::node<log>::overhead + 300);
  std::uint64_t agreed = 0;
  while (in.size() != 0) {
    const std::uint8_t what = in.take_byte();
    now = now + reloco::duration::from_millis(std::uint64_t{what & 0x0FU} * 100U);
    if (what >= 0xF0) {
      const std::vector<std::byte> command(what & 0x0FU);
      (void)node.propose(reloco_fuzz::in_span(command, command.size()), room.size());
    } else if (what >= 0xE0) {
      (void)(what % 2 == 0 ? node.add_member({what % 7U + 1U, what % 3 == 0}) : node.remove_member(what % 5U + 1U));
    } else if (what >= 0x80) {
      // A message with small numbers, which are the ones that fit together.
      std::vector<std::byte> one(4096);
      reloco::byte_writer w(reloco_fuzz::out_span(one));
      bool ok = w.try_write_u8(in.take_byte() % 10U) && w.try_write_u8(in.take_byte() % 2U) &&
                w.try_write_be<std::uint32_t>(2U + (what >> 4U & 1U)) && w.try_write_be<std::uint32_t>(1);
      for (int i = 0; i < 5; ++i) {
        ok = ok && w.try_write_be<std::uint64_t>(in.take_byte());
      }
      const std::size_t rest = std::min<std::size_t>(in.take_byte(), in.size());
      for (std::size_t i = 0; i < rest; ++i) {
        ok = ok && w.try_write_u8(in.take_byte());
      }
      RELOCO_FUZZ_CHECK(ok);
      const std::vector<std::byte> exact(one.begin(), one.begin() + static_cast<std::ptrdiff_t>(w.position()));
      (void)node.receive(reloco_fuzz::in_span(exact, exact.size()), now);
    } else {
      (void)node.tick(now);
    }
    for (int i = 0;; ++i) {
      RELOCO_FUZZ_CHECK(i < 1000);
      const auto o = node.output(reloco_fuzz::out_span(room));
      if (!o || !o->has_value()) {
        break;
      }
      RELOCO_FUZZ_CHECK((*o)->to != 1 && (*o)->to != 0);
    }
    for (auto e = node.next(); e && e->has_value(); e = node.next()) {
      RELOCO_FUZZ_CHECK((*e)->index > agreed);
      agreed = (*e)->index;
    }
    RELOCO_FUZZ_CHECK(node.committed() >= agreed && node.committed() <= node.log().last());
  }
  return 0;
}
