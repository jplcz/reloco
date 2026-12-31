// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file raft.hpp
 * @brief Raft: several machines agree on one sequence of commands, and go on as long as more than half of them do.
 * What each of them applies in that order (settings, locks, a table) is the same on all.
 *
 * Without I/O, clock or allocation: messages are bytes that you carry, by whatever means, and the log is a class of
 * yours. Messages may be lost, doubled, late or in any order.
 *
 * @code
 * my_log log(...);                                      // see below
 * raft::node<my_log> node(1, log, seed);                // this one is number 1; the seed differs on each
 * auto ok = node.start(now);
 * for (;;) {
 *   ok = node.tick(now);                                // at node.due(), or more often
 *   for each message that came: (void)node.receive(bytes, now);          // an error says it was none
 *   while (auto m = node.output(room)) {                // result<optional<raft::outgoing>>
 *     if (!m->has_value()) break;
 *     send((*m)->to, (*m)->bytes);
 *   }
 *   while (auto e = node.next()) {                      // result<optional<raft::event>>
 *     if (!e->has_value()) break;
 *     if ((*e)->kind == raft::event_kind::apply) table.apply((*e)->data);
 *     if ((*e)->kind == raft::event_kind::restore) table.load(node.log());         // from its snapshot
 *   }
 * }
 * auto where = node.propose(command);                   // by the leader; it counts once `next` gives that place
 * @endcode
 *
 * - `propose` is for the leader; others say who that is: `leader()`. A command may be lost if the leader changes: it is
 *   agreed on when `next` gives it with the `term` and `index` of `propose`, and gone if that index comes with another
 *   term. If neither is known, such as after a crash, ask again; commands should bear being applied twice, or have
 *   numbers.
 * - Reading the state of the leader may give something old, as another might lead by now. `read` and `can_read` tell
 * when it is safe, without a new entry in the log.
 * - If the log gets long: save the state after what was applied last, and let your log forget all up to there; see
 *   `applied_snapshot`. Others that are too far behind get that snapshot.
 * - Members are added and removed one by one while it runs. A new one is best added without a vote until it has caught
 *   up (`progress`).
 * - An error of the log ends it: all calls give that error, and nothing is sent any more. Start again from what is
 *   stored.
 * - A crash is no problem as long as the log keeps what it was told to. Members do not lie: whoever can send messages
 *   in their name can break everything, so authenticate them (`noise.hpp`, TLS).
 *
 * The log, `Log`; its errors are `result`s, and all has to be on the disk when `sync` returns:
 *
 * | Member | What it does |
 * |---|---|
 * | `result<raft::ballot> ballot() const` | What `save` was given last, `{}` at first |
 * | `result<void> save(const raft::ballot &)` | Remembers it instead of the last |
 * | `const raft::snapshot &snapshot() const` | What the log begins after. At first `{}` with `members`, the same on all
 * | | `std::uint64_t last() const` | The index of the last entry, or that of the snapshot | | `result<std::uint64_t>
 * term_at(std::uint64_t index) const` | From the snapshot, with it, to the last | | `result<raft::entry>
 * at(std::uint64_t index) const` | An entry after the snapshot; a view until the log changes | | `result<void>
 * append(const raft::entry &)` | Adds it at `last() + 1` | | `result<void> cut(std::uint64_t index)` | Forgets that one
 * and all after it | | `result<void> sync()` | Makes all that durable. An `append` or `save` before it may be lost in a
 * crash | | `result<std::size_t> read_snapshot(std::uint64_t offset, span<std::byte> to)` | A part of the saved state |
 * | `result<void> write_snapshot(const raft::snapshot &, std::uint64_t offset, span<const std::byte>, bool last)` | A
 * part of one from the leader; 0 begins. See below |
 *
 * With the last part a snapshot replaces the one before and all entries, durably and at once: after a crash there is
 * the one or the other.
 */

#include "array.hpp"
#include "byte_cursor.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "instant.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "optional_ref.hpp"
#include "random.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::raft {

/** @brief Who a member is: unique for all time, not 0. */
using node_id = std::uint32_t;
inline constexpr std::size_t max_members = 9;

struct member {
  node_id id{0};
  bool votes{true};
};

/** @brief Who takes part. */
class members {
public:
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] span<const member> all() const noexcept RELOCO_LIFETIMEBOUND { return list_.as_span().first(size_); }
  [[nodiscard]] bool contains(node_id id) const noexcept {
    for (const member &m : all()) {
      if (m.id == id) {
        return true;
      }
    }
    return false;
  }
  [[nodiscard]] bool votes(node_id id) const noexcept {
    for (const member &m : all()) {
      if (m.id == id) {
        return m.votes;
      }
    }
    return false;
  }
  [[nodiscard]] std::size_t voters() const noexcept {
    std::size_t n = 0;
    for (const member &m : all()) {
      n += m.votes ? 1U : 0U;
    }
    return n;
  }
  /** @brief Adds one, or changes whether it votes. `capacity_exceeded` for more than `max_members`. */
  [[nodiscard]] result<void> set(member m) noexcept {
    if (m.id == 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    for (std::size_t i = 0; i < size_; ++i) {
      if (list_[i].id == m.id) {
        list_[i] = m;
        return {};
      }
    }
    if (size_ == list_.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    list_[size_++] = m;
    return {};
  }
  void remove(node_id id) noexcept {
    std::size_t n = 0;
    for (std::size_t i = 0; i < size_; ++i) {
      const member m = list_[i];
      if (m.id != id) {
        list_[n++] = m;
      }
    }
    size_ = n;
  }

  static constexpr std::size_t max_bytes = 1 + max_members * 5;
  /** @brief For a log on a disk. */
  [[nodiscard]] result<void> write(byte_writer &to) const noexcept {
    RELOCO_RETURN_IF_ERROR(to.try_write_u8(static_cast<std::uint8_t>(size_)));
    for (const member &m : all()) {
      RELOCO_RETURN_IF_ERROR(to.try_write_be(m.id));
      RELOCO_RETURN_IF_ERROR(to.try_write_u8(m.votes ? 1 : 0));
    }
    return {};
  }
  [[nodiscard]] static result<members> read(byte_reader &from) noexcept {
    members all;
    RELOCO_ASSIGN_OR_RETURN(const std::uint8_t count, from.try_read_u8());
    for (std::uint8_t i = 0; i < count; ++i) {
      member m;
      RELOCO_ASSIGN_OR_RETURN(m.id, from.try_read_be<std::uint32_t>());
      RELOCO_ASSIGN_OR_RETURN(const std::uint8_t votes, from.try_read_u8());
      m.votes = votes == 1;
      if (votes > 1 || all.contains(m.id) || !all.set(m)) {
        return reloco::unexpected(error::bad_message);
      }
    }
    return all;
  }

private:
  array<member, max_members> list_{};
  std::size_t size_{0};
};

/** @brief The time in terms, which go up with each election, and whom this one voted for in it. */
struct ballot {
  std::uint64_t term{0};
  node_id vote{0};
};

enum class entry_kind : std::uint8_t {
  command = 0,
  nothing = 1, ///< What a new leader begins with.
  members = 2,
};
struct RELOCO_POINTER entry {
  std::uint64_t term{0};
  entry_kind kind{entry_kind::command};
  span<const std::byte> data{};
};

/** @brief What a saved state stands for: all entries up to `index`. */
struct snapshot {
  std::uint64_t index{0};
  std::uint64_t term{0};
  std::uint64_t size{0}; ///< In bytes.
  raft::members members{};
};

struct settings {
  duration heartbeat{duration::from_millis(100)}; ///< How often a leader is heard at least.
  /** @brief Without a leader for this long, and up to twice of it, another is elected. Several heartbeats, and much
   * more than a message and a `sync` take. */
  duration election{duration::from_secs(1)};
  std::uint32_t ahead{256}; ///< How many entries are sent to a member before it has confirmed any of them.
};

enum class role : std::uint8_t { follower, candidate, leader };

struct RELOCO_POINTER outgoing {
  node_id to{0};
  span<const std::byte> bytes{};
};

enum class event_kind : std::uint8_t {
  apply,   ///< `data` is agreed on: apply it.
  restore, ///< Forget the state, and load that of the log's snapshot.
  members, ///< The members are those of `node::members()` from here on, for sure.
};
struct RELOCO_POINTER event {
  event_kind kind{event_kind::apply};
  std::uint64_t index{0};
  std::uint64_t term{0};
  span<const std::byte> data{};
};

/** @brief Where in the log something is. */
struct place {
  std::uint64_t term{0};
  std::uint64_t index{0};
};

/** @brief What `read` gives and `can_read` takes. */
struct read_ticket {
  std::uint64_t term{0};
  std::uint64_t index{0};
  std::uint64_t round{0};
};

/** @brief One of the machines; see the file comment. */
template <typename Log> class RELOCO_POINTER node {
public:
  /** @brief The least that a message has room for, besides the data of an entry. */
  static constexpr std::size_t overhead = 128;

  node(node_id self, Log &log RELOCO_LIFETIMEBOUND, std::uint64_t seed, const settings &s = {}) noexcept
      : self_(self), log_(log), settings_(s), random_(seed) {
    RELOCO_ASSERT(self != 0, "raft: 0 is nobody");
    RELOCO_ASSERT(s.election >= s.heartbeat.saturating_mul(2) && !s.heartbeat.is_zero() && s.ahead != 0,
                  "raft: an election has to take several heartbeats");
  }
  node(const node &) = delete;
  node &operator=(const node &) = delete;
  ~node() = default;

  /** @brief Begins, once, with what the log has. All that was agreed on after its snapshot comes again. */
  [[nodiscard]] result<void> start(instant now) noexcept {
    if (started_) {
      return reloco::unexpected(error::invalid_state);
    }
    started_ = true;
    now_ = now;
    const result<void> done = load();
    return note(done);
  }

  [[nodiscard]] raft::role role() const noexcept { return role_; }
  [[nodiscard]] std::uint64_t term() const noexcept { return ballot_.term; }
  /** @brief Who leads, as far as this one knows. */
  [[nodiscard]] optional<node_id> leader() const noexcept {
    return leader_ == 0 ? optional<node_id>() : optional<node_id>(leader_);
  }
  /** @brief The last entry that is agreed on, and the last one that `next` gave. */
  [[nodiscard]] std::uint64_t committed() const noexcept { return commit_; }
  [[nodiscard]] std::uint64_t applied() const noexcept { return applied_; }
  /** @brief The members, also if they are not agreed on yet. */
  [[nodiscard]] const raft::members &members() const noexcept RELOCO_LIFETIMEBOUND { return members_; }
  [[nodiscard]] Log &log() noexcept RELOCO_LIFETIMEBOUND { return log_; }
  [[nodiscard]] const Log &log() const noexcept RELOCO_LIFETIMEBOUND { return log_; }
  /** @brief Up to where the log of @p id is known to be that of the leader; by the leader only. */
  [[nodiscard]] optional<std::uint64_t> progress(node_id id) const noexcept {
    for (const peer &p : peers()) {
      if (role_ == raft::role::leader && p.id == id) {
        return p.match;
      }
    }
    return nullopt;
  }

  /** @brief When `tick` has something to do, if nothing comes before. */
  [[nodiscard]] optional<instant> due() const noexcept {
    if (role_ == raft::role::leader) {
      return std::min(heartbeat_at_, election_at_);
    }
    return may_lead() ? optional<instant>(election_at_) : optional<instant>();
  }
  [[nodiscard]] result<void> tick(instant now) noexcept {
    RELOCO_RETURN_IF_ERROR(usable());
    now_ = now;
    if (role_ != raft::role::leader) {
      const result<void> asked = now >= election_at_ && may_lead() ? ask_first() : result<void>();
      return note(asked);
    }
    if (now >= election_at_) {
      transfer_to_ = 0;
      if (!heard_most()) {
        follow(); // another may lead by now
        return {};
      }
      election_at_ = now + settings_.election;
    }
    if (now >= heartbeat_at_) {
      call_all();
      heartbeat_at_ = now + settings_.heartbeat;
    }
    return {};
  }

  /** @brief Adds a command to what all agree on. `invalid_state` unless this one leads; `busy` while it hands that
   * over; `message_too_large` if it does not fit into a message of @p room bytes, the least that `output` gets. */
  [[nodiscard]] result<place> propose(span<const std::byte> command, std::size_t room = SIZE_MAX) noexcept {
    RELOCO_RETURN_IF_ERROR(can_lead());
    if (command.size() > UINT32_MAX || room < overhead || command.size() > room - overhead) {
      return reloco::unexpected(error::message_too_large);
    }
    const result<void> kept = add(entry_kind::command, command);
    RELOCO_RETURN_IF_ERROR(note(kept));
    return place{ballot_.term, log_.last()};
  }

  /** @brief Adds a member or changes whether it votes; `busy` until the last such change is agreed on. */
  [[nodiscard]] result<place> add_member(member m) noexcept {
    raft::members changed = members_;
    RELOCO_RETURN_IF_ERROR(changed.set(m));
    return change(changed);
  }
  /** @brief Removes one. If that is the leader, it leads until this is agreed on. */
  [[nodiscard]] result<place> remove_member(node_id id) noexcept {
    raft::members changed = members_;
    changed.remove(id);
    return change(changed);
  }
  /** @brief Lets @p to lead, such as before this one is switched off. If that takes longer than an election nothing
   * changes. */
  [[nodiscard]] result<void> hand_over(node_id to, instant now) noexcept {
    RELOCO_RETURN_IF_ERROR(can_lead());
    if (to == self_ || !members_.votes(to)) {
      return reloco::unexpected(error::invalid_argument);
    }
    transfer_to_ = to;
    election_at_ = now + settings_.election;
    call_all();
    return {};
  }

  /** @brief For reading the state as it is now, by the leader: once `can_read` is true, it has all that anybody was
   * told of before this. */
  [[nodiscard]] result<read_ticket> read() noexcept {
    if (role_ != raft::role::leader || failure_.has_value()) {
      return reloco::unexpected(failure_.value_or(error::invalid_state));
    }
    ++round_;
    call_all();
    return read_ticket{ballot_.term, std::max(commit_, begin_), round_};
  }
  /** @brief Whether that can be done now. `invalid_state`: this one does not lead any more, ask the one who does. */
  [[nodiscard]] result<bool> can_read(const read_ticket &t) const noexcept {
    if (role_ != raft::role::leader || t.term != ballot_.term || failure_.has_value()) {
      return reloco::unexpected(failure_.value_or(error::invalid_state));
    }
    return applied_ >= t.index && most(true, [&t](const peer &p) noexcept { return p.round >= t.round; });
  }

  /** @brief What to save with the state after all that `next` gave, but for its `size`. */
  [[nodiscard]] result<raft::snapshot> applied_snapshot() const noexcept {
    raft::snapshot s;
    s.index = applied_;
    RELOCO_ASSIGN_OR_RETURN(s.term, log_.term_at(applied_));
    s.members = applied_members_;
    return s;
  }

  /** @brief Takes a message. `bad_message` if it is none for this one; nothing has changed then. */
  [[nodiscard]] result<void> receive(span<const std::byte> bytes, instant now) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const message m, parse(bytes));
    RELOCO_RETURN_IF_ERROR(usable());
    now_ = now;
    const result<void> done = take(m);
    return note(done);
  }

  /** @brief The next message to send, in @p room, or nothing. The room has to be that of the largest command and
   * `overhead`; what a network takes in one go is best. */
  [[nodiscard]] result<optional<outgoing>> output(span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_RETURN_IF_ERROR(usable());
    if (room.size() < overhead) {
      return reloco::unexpected(error::invalid_argument);
    }
    const result<void> kept = flush(); // nothing is promised before it is on the disk
    RELOCO_RETURN_IF_ERROR(note(kept));
    std::size_t size = 0;
    const auto to = write_next(room, size);
    if (!to) {
      failure_ = to.error();
      return reloco::unexpected(to.error());
    }
    return *to == 0 ? optional<outgoing>() : optional<outgoing>(outgoing{*to, room.first(size)});
  }

  /** @brief The next thing to do with the state, or nothing. It is good until something else is called. */
  [[nodiscard]] result<optional<event>> next() noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_RETURN_IF_ERROR(usable());
    const result<void> kept = flush();
    RELOCO_RETURN_IF_ERROR(note(kept));
    if (restored_) {
      restored_ = false;
      return optional<event>(event{event_kind::restore, applied_, log_.snapshot().term, {}});
    }
    while (applied_ < commit_) {
      const auto e = log_.at(applied_ + 1);
      if (!e) {
        failure_ = e.error();
        return reloco::unexpected(e.error());
      }
      ++applied_;
      if (e->kind == entry_kind::command) {
        return optional<event>(event{event_kind::apply, applied_, e->term, e->data});
      }
      if (e->kind == entry_kind::members) {
        byte_reader in(e->data);
        RELOCO_ASSIGN_OR_RETURN(applied_members_, raft::members::read(in));
        return optional<event>(event{event_kind::members, applied_, e->term, e->data});
      }
    }
    return optional<event>();
  }

private:
  enum class kind : std::uint8_t {
    ask_first = 1, // whether an election would be won, before one is held (pre-vote)
    ask = 2,
    vote_first = 3,
    vote = 4,
    append = 5,
    appended = 6,
    part = 7, // of a snapshot
    part_taken = 8,
    go = 9, // hold an election now
  };
  struct RELOCO_POINTER message {
    raft::node<Log>::kind kind{};
    bool flag{false}; // ask: at the leader's wish; votes and appended: yes
    node_id from{0};
    std::uint64_t term{0};
    std::uint64_t index{0};
    std::uint64_t index_term{0};
    std::uint64_t extra{0}; // append: what is agreed on; appended: the refused index; parts: the offset
    std::uint64_t round{0};
    span<const std::byte> rest{};
  };
  static constexpr std::size_t head_size = 1 + 1 + 4 + 4 + 5 * 8;
  static constexpr std::size_t entry_head = 8 + 1 + 4;

  struct peer {
    node_id id{0};
    bool votes{false};
    bool granted{false};
    bool to_ask{false};
    bool to_go{false};
    bool active{false};  // heard of since the last look
    bool due{false};     // gets something, also if there is nothing new
    bool probing{true};  // it is not known where its log is like this one: one message at a time
    bool waiting{false}; // for the answer to that
    std::uint64_t next{1};
    std::uint64_t match{0};
    std::uint64_t round{0};
    std::uint64_t told{0}; // up to where it knows what is agreed on
    std::uint64_t snapshot{0};
    std::uint64_t offset{0};
  };
  struct reply {
    node_id to{0};
    raft::node<Log>::kind kind{};
    bool flag{false};
    std::uint64_t index{0};
    std::uint64_t index_term{0};
    std::uint64_t extra{0};
    std::uint64_t round{0};
  };

  [[nodiscard]] span<peer> peers() noexcept RELOCO_LIFETIMEBOUND { return peers_.as_span().first(peer_count_); }
  [[nodiscard]] span<const peer> peers() const noexcept RELOCO_LIFETIMEBOUND {
    return peers_.as_span().first(peer_count_);
  }

  [[nodiscard]] result<void> usable() const noexcept {
    if (failure_.has_value()) {
      return reloco::unexpected(*failure_);
    }
    return started_ ? result<void>() : reloco::unexpected(error::invalid_state);
  }
  /** @brief If something fails nothing goes on. */
  [[nodiscard]] result<void> note(const result<void> &ok) noexcept {
    if (!ok) {
      failure_ = ok.error();
    }
    return ok;
  }
  [[nodiscard]] result<void> can_lead() const noexcept {
    RELOCO_RETURN_IF_ERROR(usable());
    if (role_ != raft::role::leader) {
      return reloco::unexpected(error::invalid_state);
    }
    return transfer_to_ == 0 ? result<void>() : reloco::unexpected(error::busy);
  }
  [[nodiscard]] bool may_lead() const noexcept {
    // Whoever loses its vote may have to win once more: it could be the only one that knows of that.
    return members_.votes(self_) || members_index_ > commit_;
  }
  template <typename Has> [[nodiscard]] bool most(bool self, const Has &has) const noexcept {
    std::size_t n = self && members_.votes(self_) ? 1 : 0;
    for (const peer &p : peers()) {
      n += p.votes && has(p) ? 1U : 0U;
    }
    return n > members_.voters() / 2;
  }
  [[nodiscard]] bool has_won() const noexcept {
    return most(true, [](const peer &p) noexcept { return p.granted; });
  }
  [[nodiscard]] bool heard_most() noexcept {
    const bool heard = most(true, [](const peer &p) noexcept { return p.active; });
    for (peer &p : peers()) {
      p.active = false;
    }
    return heard;
  }
  void call_all() noexcept {
    for (peer &p : peers()) {
      p.due = true;
      p.waiting = false;
    }
  }

  // The log and the members.

  [[nodiscard]] RELOCO_NOINLINE result<void> load() noexcept {
    RELOCO_ASSIGN_OR_RETURN(ballot_, log_.ballot());
    commit_ = log_.snapshot().index;
    applied_ = commit_;
    applied_members_ = log_.snapshot().members;
    RELOCO_RETURN_IF_ERROR(find_members());
    wait_for_leader();
    return {};
  }
  /** @brief The members are those of the last entry that has some, agreed on or not. */
  [[nodiscard]] RELOCO_NOINLINE result<void> find_members() noexcept {
    const std::uint64_t base = log_.snapshot().index;
    for (std::uint64_t i = log_.last(); i > base; --i) {
      RELOCO_ASSIGN_OR_RETURN(const entry e, log_.at(i));
      if (e.kind == entry_kind::members) {
        return use_members(e.data, i);
      }
    }
    set_members(log_.snapshot().members, base);
    return {};
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> use_members(span<const std::byte> data, std::uint64_t index) noexcept {
    byte_reader in(data);
    RELOCO_ASSIGN_OR_RETURN(const raft::members all, raft::members::read(in));
    set_members(all, index);
    return {};
  }
  RELOCO_NOINLINE void set_members(const raft::members &all, std::uint64_t index) noexcept {
    members_ = all;
    members_index_ = index;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < peer_count_; ++i) {
      if (all.contains(peers_[i].id)) {
        peers_[kept] = peers_[i];
        ++kept;
      }
    }
    peer_count_ = kept;
    for (const member &m : all.all()) {
      if (m.id == self_) {
        continue;
      }
      std::size_t i = 0;
      while (i < peer_count_ && peers_[i].id != m.id) {
        ++i;
      }
      if (i == peer_count_) {
        peers_[i] = peer();
        peers_[i].id = m.id;
        peers_[i].next = log_.last() + 1U;
        peers_[i].due = true;
        peers_[i].active = true;
        ++peer_count_;
      }
      peers_[i].votes = m.votes;
    }
  }
  [[nodiscard]] result<void> add(entry_kind k, span<const std::byte> data) noexcept {
    entry e;
    e.term = ballot_.term;
    e.kind = k;
    e.data = data;
    dirty_ = true;
    return log_.append(e);
  }
  [[nodiscard]] result<place> change(const raft::members &to) noexcept {
    RELOCO_RETURN_IF_ERROR(can_lead());
    if (to.voters() == 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (members_index_ > commit_ || commit_ < begin_) {
      return reloco::unexpected(error::busy);
    }
    array<std::byte, raft::members::max_bytes> room{};
    byte_writer w(room.as_span());
    RELOCO_RETURN_IF_ERROR(to.write(w));
    const std::size_t size = w.position();
    const result<void> kept = add(entry_kind::members, span<const std::byte>(room).first(size));
    RELOCO_RETURN_IF_ERROR(note(kept));
    set_members(to, log_.last());
    return place{ballot_.term, log_.last()};
  }
  [[nodiscard]] result<void> flush() noexcept {
    if (dirty_) {
      RELOCO_RETURN_IF_ERROR(log_.sync());
      dirty_ = false;
    }
    if (role_ != raft::role::leader) {
      return {};
    }
    synced_ = log_.last();
    return agree();
  }
  /** @brief Looks what most have by now. */
  [[nodiscard]] result<void> agree() noexcept {
    std::uint64_t best = reached_by_most(synced_) ? synced_ : 0;
    for (const peer &p : peers()) {
      if (p.match > best && reached_by_most(p.match)) {
        best = p.match;
      }
    }
    if (best <= commit_) {
      return {};
    }
    RELOCO_ASSIGN_OR_RETURN(const std::uint64_t term, log_.term_at(best));
    if (term != ballot_.term) {
      return {}; // it could still be replaced; what this leader has added settles it
    }
    commit_ = best;
    if (members_index_ <= commit_ && !members_.votes(self_)) {
      follow();
    }
    return {};
  }
  [[nodiscard]] bool reached_by_most(std::uint64_t index) const noexcept {
    return most(synced_ >= index, [index](const peer &p) noexcept { return p.match >= index; });
  }

  // Elections.

  void wait_for_leader() noexcept {
    const std::uint64_t more = uniform_below(random_, settings_.election.as_nanos());
    election_at_ = now_ + settings_.election + duration::from_nanos(more);
  }
  void follow() noexcept {
    role_ = raft::role::follower;
    leader_ = 0;
    transfer_to_ = 0;
    wait_for_leader();
  }
  [[nodiscard]] result<void> new_term(std::uint64_t term) noexcept {
    reply_count_ = 0; // they were for the last one
    ballot_ = ballot{term, 0};
    dirty_ = true;
    follow();
    return log_.save(ballot_);
  }
  /** @brief Asks whether it would win. So whoever was cut off for a while does not disturb the others. */
  [[nodiscard]] result<void> ask_first() noexcept {
    first_ = true;
    ask();
    return count_votes();
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> hold_election(bool wished) noexcept {
    reply_count_ = 0;
    ballot_ = ballot{ballot_.term + 1U, self_};
    dirty_ = true;
    first_ = false;
    wished_ = wished;
    RELOCO_RETURN_IF_ERROR(log_.save(ballot_));
    ask();
    return has_won() ? lead() : result<void>();
  }
  void ask() noexcept {
    role_ = raft::role::candidate;
    leader_ = 0;
    wait_for_leader();
    for (peer &p : peers()) {
      p.granted = false;
      p.to_ask = p.votes;
    }
  }
  [[nodiscard]] result<void> count_votes() noexcept {
    if (!has_won()) {
      return {};
    }
    return first_ ? hold_election(false) : lead();
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> lead() noexcept {
    role_ = raft::role::leader;
    leader_ = self_;
    transfer_to_ = 0;
    round_ = 0;
    synced_ = 0;
    RELOCO_RETURN_IF_ERROR(add(entry_kind::nothing, {}));
    begin_ = log_.last();
    for (std::size_t i = 0; i < peer_count_; ++i) {
      const node_id id = peers_[i].id;
      const bool votes = peers_[i].votes;
      peers_[i] = peer();
      peers_[i].id = id;
      peers_[i].votes = votes;
      peers_[i].next = begin_;
      peers_[i].due = true;
      peers_[i].active = true;
    }
    heartbeat_at_ = now_ + settings_.heartbeat;
    election_at_ = now_ + settings_.election;
    return {};
  }

  // Messages.

  [[nodiscard]] RELOCO_NOINLINE result<message> parse(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) const noexcept {
    byte_reader in(bytes);
    message m;
    RELOCO_ASSIGN_OR_RETURN(const std::uint8_t what, in.try_read_u8());
    RELOCO_ASSIGN_OR_RETURN(const std::uint8_t flag, in.try_read_u8());
    RELOCO_ASSIGN_OR_RETURN(m.from, in.try_read_be<std::uint32_t>());
    RELOCO_ASSIGN_OR_RETURN(const node_id to, in.try_read_be<std::uint32_t>());
    RELOCO_ASSIGN_OR_RETURN(m.term, in.try_read_be<std::uint64_t>());
    RELOCO_ASSIGN_OR_RETURN(m.index, in.try_read_be<std::uint64_t>());
    RELOCO_ASSIGN_OR_RETURN(m.index_term, in.try_read_be<std::uint64_t>());
    RELOCO_ASSIGN_OR_RETURN(m.extra, in.try_read_be<std::uint64_t>());
    RELOCO_ASSIGN_OR_RETURN(m.round, in.try_read_be<std::uint64_t>());
    if (what < 1 || what > 9 || flag > 1 || to != self_ || m.from == 0 || m.from == self_ || m.index_term > m.term ||
        m.index > most_entries || m.term > most_entries) {
      return reloco::unexpected(error::bad_message);
    }
    m.kind = static_cast<raft::node<Log>::kind>(what);
    m.flag = flag == 1;
    m.rest = in.remaining_bytes();
    if (m.kind == kind::append) {
      RELOCO_RETURN_IF_ERROR(check_entries(m));
    } else if (m.kind == kind::part) {
      RELOCO_RETURN_IF_ERROR(check_part(m));
    } else if (!m.rest.empty()) {
      return reloco::unexpected(error::bad_message);
    }
    return m;
  }
  [[nodiscard]] static RELOCO_NOINLINE result<entry> read_entry(byte_reader &in) noexcept {
    entry e;
    RELOCO_ASSIGN_OR_RETURN(e.term, in.try_read_be<std::uint64_t>());
    RELOCO_ASSIGN_OR_RETURN(const std::uint8_t what, in.try_read_u8());
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t size, in.try_read_be<std::uint32_t>());
    RELOCO_ASSIGN_OR_RETURN(e.data, in.try_read_bytes(size));
    if (what > static_cast<std::uint8_t>(entry_kind::members)) {
      return reloco::unexpected(error::bad_message);
    }
    e.kind = static_cast<entry_kind>(what);
    if (e.kind == entry_kind::members) {
      byte_reader all(e.data);
      RELOCO_RETURN_IF_ERROR(raft::members::read(all));
      if (!all.at_end()) {
        return reloco::unexpected(error::bad_message);
      }
    }
    return e;
  }
  [[nodiscard]] static RELOCO_NOINLINE result<void> read_info(byte_reader &in, const message &m,
                                                              raft::snapshot &s) noexcept {
    s.index = m.index;
    s.term = m.index_term;
    RELOCO_ASSIGN_OR_RETURN(s.size, in.try_read_be<std::uint64_t>());
    RELOCO_ASSIGN_OR_RETURN(s.members, raft::members::read(in));
    return {};
  }
  [[nodiscard]] static RELOCO_NOINLINE result<void> check_part(const message &m) noexcept {
    byte_reader in(m.rest);
    raft::snapshot s;
    RELOCO_RETURN_IF_ERROR(read_info(in, m, s));
    if (m.index == 0 || m.extra > s.size || in.remaining() > s.size - m.extra) {
      return reloco::unexpected(error::bad_message);
    }
    return {};
  }
  [[nodiscard]] static RELOCO_NOINLINE result<void> check_entries(const message &m) noexcept {
    byte_reader in(m.rest);
    while (!in.at_end()) {
      RELOCO_ASSIGN_OR_RETURN(const entry e, read_entry(in));
      if (e.term > m.term) {
        return reloco::unexpected(error::bad_message);
      }
    }
    return {};
  }

  /** @brief Has an answer sent. Without room for it, it is as if it was lost, or the message was. */
  void answer(const reply &r) noexcept {
    for (std::size_t i = 0; i < reply_count_; ++i) {
      if (replies_[i].to == r.to && replies_[i].kind == r.kind) {
        replies_[i] = r;
        return;
      }
    }
    if (reply_count_ < replies_.size()) {
      replies_[reply_count_] = r;
      ++reply_count_;
    }
  }
  void answer(const message &m, kind k, bool yes, std::uint64_t index = 0, std::uint64_t index_term = 0,
              std::uint64_t extra = 0) noexcept {
    answer(reply{m.from, k, yes, index, index_term, extra, m.round});
  }

  [[nodiscard]] result<void> take(const message &m) noexcept {
    if (m.kind == kind::ask_first || m.kind == kind::ask) {
      return take_ask(m);
    }
    if (m.term > ballot_.term) {
      RELOCO_RETURN_IF_ERROR(new_term(m.term));
    }
    if (m.kind == kind::append || m.kind == kind::part) {
      return take_from_leader(m);
    }
    if (m.kind == kind::vote_first) { // from whom had a lower term, maybe
      if (role_ == raft::role::candidate && first_ && m.flag && m.extra == ballot_.term) {
        return take_vote(m);
      }
      return {};
    }
    if (m.term < ballot_.term) {
      return {};
    }
    if (m.kind == kind::go) {
      return role_ == raft::role::follower && may_lead() ? hold_election(true) : result<void>();
    }
    if (m.kind == kind::vote) {
      return role_ == raft::role::candidate && !first_ && m.flag ? take_vote(m) : result<void>();
    }
    for (std::size_t i = 0; role_ == raft::role::leader && i < peer_count_; ++i) {
      if (peers_[i].id == m.from) {
        return take_answer(i, m);
      }
    }
    return {};
  }
  [[nodiscard]] result<void> take_vote(const message &m) noexcept {
    for (peer &p : peers()) {
      p.granted = p.granted || p.id == m.from;
    }
    return count_votes();
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> take_ask(const message &m) noexcept {
    const bool first = m.kind == kind::ask_first;
    const kind back = first ? kind::vote_first : kind::vote;
    if (m.term < ballot_.term) {
      answer(m, back, false); // tells it the term
      return {};
    }
    const bool led = role_ == raft::role::leader || (leader_ != 0 && now_ < heard_at_ + settings_.election);
    if (led && !m.flag) {
      return {}; // there is no need for another: that one has been cut off, or removed
    }
    if (!first && m.term > ballot_.term) {
      RELOCO_RETURN_IF_ERROR(new_term(m.term));
    }
    const std::uint64_t last = log_.last();
    RELOCO_ASSIGN_OR_RETURN(const std::uint64_t last_term, log_.term_at(last));
    bool yes = m.index_term > last_term || (m.index_term == last_term && m.index >= last);
    if (yes && !first) {
      yes = role_ == raft::role::follower && (ballot_.vote == 0 || ballot_.vote == m.from);
      if (yes) {
        ballot_.vote = m.from;
        dirty_ = true;
        RELOCO_RETURN_IF_ERROR(log_.save(ballot_));
        wait_for_leader();
      }
    }
    answer(m, back, yes, 0, 0, m.term);
    return {};
  }

  [[nodiscard]] result<void> take_from_leader(const message &m) noexcept {
    if (m.term < ballot_.term) {
      answer(m, kind::appended, false); // it leads no more
      return {};
    }
    if (role_ == raft::role::leader) {
      return {}; // there are no two in a term
    }
    role_ = raft::role::follower;
    leader_ = m.from;
    heard_at_ = now_;
    wait_for_leader();
    return m.kind == kind::part ? take_part(m) : take_entries(m);
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> take_entries(const message &m) noexcept {
    const std::uint64_t base = log_.snapshot().index;
    if (m.index > log_.last()) {
      RELOCO_ASSIGN_OR_RETURN(const std::uint64_t term, log_.term_at(log_.last()));
      answer(m, kind::appended, false, log_.last(), term, m.index);
      return {};
    }
    if (m.index >= base) {
      RELOCO_ASSIGN_OR_RETURN(std::uint64_t term, log_.term_at(m.index));
      if (term != m.index_term) {
        std::uint64_t i = m.index;
        while (i > base && term > m.index_term) {
          --i;
          RELOCO_ASSIGN_OR_RETURN(term, log_.term_at(i));
        }
        answer(m, kind::appended, false, i, term, m.index);
        return {};
      }
    }
    std::uint64_t index = m.index;
    byte_reader in(m.rest);
    while (!in.at_end()) {
      RELOCO_ASSIGN_OR_RETURN(const entry e, read_entry(in));
      ++index;
      if (index > base) {
        RELOCO_RETURN_IF_ERROR(take_entry(e, index));
      }
    }
    index = std::max(index, base);
    commit_ = std::max(commit_, std::min(m.extra, index));
    answer(m, kind::appended, true, index);
    return {};
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> take_entry(const entry &e, std::uint64_t index) noexcept {
    if (index <= log_.last()) {
      RELOCO_ASSIGN_OR_RETURN(const std::uint64_t term, log_.term_at(index));
      if (term == e.term) {
        return {};
      }
      if (index <= commit_) {
        return reloco::unexpected(error::protocol_error); // two different things were agreed on: a log has lost some
      }
      dirty_ = true;
      RELOCO_RETURN_IF_ERROR(log_.cut(index));
      if (members_index_ >= index) {
        RELOCO_RETURN_IF_ERROR(find_members());
      }
    }
    dirty_ = true;
    RELOCO_RETURN_IF_ERROR(log_.append(e));
    return e.kind == entry_kind::members ? use_members(e.data, index) : result<void>();
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> take_part(const message &m) noexcept {
    if (m.index <= commit_) {
      answer(m, kind::appended, true, commit_);
      return {};
    }
    if (m.index <= log_.last()) {
      RELOCO_ASSIGN_OR_RETURN(const std::uint64_t term, log_.term_at(m.index));
      if (term == m.index_term) { // all of that is here
        commit_ = m.index;
        answer(m, kind::appended, true, commit_);
        return {};
      }
    }
    if (part_index_ != m.index || part_term_ != ballot_.term) {
      part_index_ = m.index;
      part_term_ = ballot_.term;
      part_offset_ = 0;
    }
    if (m.extra == part_offset_) {
      byte_reader in(m.rest);
      raft::snapshot s;
      RELOCO_RETURN_IF_ERROR(read_info(in, m, s));
      const std::uint64_t end = m.extra + in.remaining();
      RELOCO_RETURN_IF_ERROR(log_.write_snapshot(s, m.extra, in.remaining_bytes(), end == s.size));
      part_offset_ = end;
      if (end == s.size) {
        part_index_ = 0;
        commit_ = m.index;
        applied_ = m.index;
        applied_members_ = s.members;
        restored_ = true;
        set_members(s.members, m.index);
        answer(m, kind::appended, true, m.index);
        return {};
      }
    }
    answer(m, kind::part_taken, true, m.index, 0, part_offset_);
    return {};
  }

  /** @brief What a follower says to its leader. */
  [[nodiscard]] RELOCO_NOINLINE result<void> take_answer(std::size_t which, const message &m) noexcept {
    peers_[which].active = true;
    peers_[which].round = std::max(peers_[which].round, std::min(m.round, round_));
    if (m.kind == kind::part_taken && m.index == peers_[which].snapshot) {
      peers_[which].offset = m.extra;
      peers_[which].waiting = false;
      peers_[which].due = true;
    }
    if (m.kind != kind::appended) {
      return {};
    }
    if (!m.flag) {
      return look_back(which, m);
    }
    const std::uint64_t last = log_.last();
    if (m.index > last) {
      return {};
    }
    peer &p = peers_[which];
    p.match = std::max(p.match, m.index);
    p.next = std::max(p.next, p.match + 1U);
    p.probing = false;
    p.waiting = false;
    p.to_go = p.to_go || (transfer_to_ == p.id && p.match == last);
    return agree();
  }
  /** @brief The log is another one there: finds where to go on. */
  [[nodiscard]] RELOCO_NOINLINE result<void> look_back(std::size_t which, const message &m) noexcept {
    peer &p = peers_[which];
    const bool old = p.probing ? m.extra + 1U != p.next : m.extra <= p.match;
    if (old || m.extra == 0) {
      return {};
    }
    const std::uint64_t base = log_.snapshot().index;
    std::uint64_t i = std::min({m.index, m.extra - 1U, log_.last()});
    while (i > base) {
      RELOCO_ASSIGN_OR_RETURN(const std::uint64_t term, log_.term_at(i));
      if (term <= m.index_term) {
        break;
      }
      --i;
    }
    p.next = std::max(i, p.match) + 1U;
    p.probing = true;
    p.waiting = false;
    p.due = true;
    return {};
  }

  /** @brief Writes a message, and gives whom it is for and its @p size; 0 if there is none. */
  [[nodiscard]] result<node_id> write_next(span<std::byte> room, std::size_t &size) noexcept {
    if (reply_count_ != 0) {
      --reply_count_;
      const reply r = replies_[reply_count_];
      size = write_head(room, r);
      return r.to;
    }
    for (std::size_t n = 0; n < peer_count_; ++n) {
      turn_ = turn_ + 1U < peer_count_ ? turn_ + 1U : 0;
      RELOCO_RETURN_IF_ERROR(write_for(turn_, room, size));
      if (size != 0) {
        return peers_[turn_].id;
      }
    }
    return node_id{0};
  }
  [[nodiscard]] std::size_t write_head(span<std::byte> room, const reply &r) const noexcept {
    byte_writer w(room);
    const bool ok = w.try_write_u8(static_cast<std::uint8_t>(r.kind)) && w.try_write_u8(r.flag ? 1 : 0) &&
                    w.try_write_be(self_) && w.try_write_be(r.to) && w.try_write_be(ballot_.term) &&
                    w.try_write_be(r.index) && w.try_write_be(r.index_term) && w.try_write_be(r.extra) &&
                    w.try_write_be(r.round);
    RELOCO_ASSERT(ok, "raft: output() has checked the room");
    return w.position();
  }
  [[nodiscard]] result<void> write_for(std::size_t which, span<std::byte> room, std::size_t &size) noexcept {
    const peer p = peers_[which];
    if (role_ == raft::role::candidate && p.to_ask) {
      peers_[which].to_ask = false;
      const std::uint64_t last = log_.last();
      RELOCO_ASSIGN_OR_RETURN(const std::uint64_t term, log_.term_at(last));
      size = write_head(room, reply{p.id, first_ ? kind::ask_first : kind::ask, !first_ && wished_, last, term});
      return {};
    }
    if (role_ != raft::role::leader) {
      return {};
    }
    if (p.to_go) {
      peers_[which].to_go = false;
      size = write_head(room, reply{p.id, kind::go});
      return {};
    }
    const std::uint64_t base = log_.snapshot().index;
    const bool more = p.next <= base || (p.next <= log_.last() && p.next - p.match <= settings_.ahead);
    if (!p.due && (p.waiting || (!more && p.told >= commit_))) {
      return {};
    }
    peers_[which].due = false;
    return p.next <= base ? write_part(which, room, size) : write_entries(which, room, size);
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> write_entries(std::size_t which, span<std::byte> room,
                                                           std::size_t &size) noexcept {
    const peer p = peers_[which];
    const std::uint64_t before = p.next - 1U;
    RELOCO_ASSIGN_OR_RETURN(const std::uint64_t term, log_.term_at(before));
    size = write_head(room, reply{p.id, kind::append, false, before, term, commit_, round_});
    byte_writer w(room.subspan(size));
    std::uint64_t next = p.next;
    while (next <= log_.last() && next - p.match <= settings_.ahead) {
      RELOCO_ASSIGN_OR_RETURN(const entry e, log_.at(next));
      if (w.remaining() < entry_head || w.remaining() - entry_head < e.data.size()) {
        if (next == p.next) {
          return reloco::unexpected(error::message_too_large); // it would never go on
        }
        break;
      }
      RELOCO_RETURN_IF_ERROR(w.try_write_be(e.term));
      RELOCO_RETURN_IF_ERROR(w.try_write_u8(static_cast<std::uint8_t>(e.kind)));
      RELOCO_RETURN_IF_ERROR(w.try_write_be(static_cast<std::uint32_t>(e.data.size())));
      RELOCO_RETURN_IF_ERROR(w.try_write_bytes(e.data));
      ++next;
    }
    size += w.position();
    peers_[which].told = commit_;
    peers_[which].waiting = p.probing;
    if (!p.probing) {
      peers_[which].next = next; // the next ones may follow at once
    }
    return {};
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> write_part(std::size_t which, span<std::byte> room,
                                                        std::size_t &size) noexcept {
    const peer p = peers_[which];
    const raft::snapshot &s = log_.snapshot();
    const std::uint64_t offset = p.snapshot == s.index && p.offset <= s.size ? p.offset : 0;
    peers_[which].snapshot = s.index;
    peers_[which].offset = offset;
    size = write_head(room, reply{p.id, kind::part, false, s.index, s.term, offset, round_});
    byte_writer w(room.subspan(size));
    RELOCO_RETURN_IF_ERROR(w.try_write_be(s.size));
    RELOCO_RETURN_IF_ERROR(s.members.write(w));
    size += w.position();
    const std::uint64_t left = s.size - offset;
    if (left != 0) {
      const span<std::byte> to = room.subspan(size);
      const std::size_t most = left < to.size() ? static_cast<std::size_t>(left) : to.size();
      RELOCO_ASSIGN_OR_RETURN(const std::size_t n, log_.read_snapshot(offset, to.first(most)));
      if (n == 0 || n > most) {
        return reloco::unexpected(error::io_error);
      }
      size += n;
    }
    peers_[which].waiting = true;
    return {};
  }

  static constexpr std::uint64_t most_entries = std::uint64_t{1} << 62U;

  node_id self_;
  Log &log_;
  settings settings_;
  xoshiro256ss random_;
  optional<error> failure_{};
  raft::role role_{raft::role::follower};
  bool started_{false};
  bool dirty_{false};    // the log has something that is not durable yet
  bool first_{false};    // a candidate: only asks whether it would win
  bool wished_{false};   // a candidate: the leader wanted it
  bool restored_{false}; // to be told by next()
  ballot ballot_{};
  node_id leader_{0};
  node_id transfer_to_{0};
  std::uint64_t commit_{0};
  std::uint64_t applied_{0};
  std::uint64_t begin_{0};  // a leader's first entry
  std::uint64_t synced_{0}; // a leader's own log
  std::uint64_t round_{0};
  instant now_{};
  instant heard_at_{};
  instant election_at_{}; // a leader: when to look whether most are there
  instant heartbeat_at_{};
  raft::members members_{};
  raft::members applied_members_{};
  std::uint64_t members_index_{0};
  std::uint64_t part_index_{0}; // the snapshot that is coming
  std::uint64_t part_term_{0};
  std::uint64_t part_offset_{0};
  array<peer, max_members> peers_{};
  std::size_t peer_count_{0};
  std::size_t turn_{0};
  array<reply, max_members> replies_{};
  std::size_t reply_count_{0};
};

} // namespace reloco::raft
