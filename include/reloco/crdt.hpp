// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file crdt.hpp
 * @brief Data that several devices change, each for itself and also without a connection, and that is the same on all
 * once they have heard from each other, in whatever order (conflict-free replicated data types): a counter, and a map
 * in which the last change of a key counts. For text that several people edit see `crdt_text.hpp`.
 *
 * @code
 * reloco::crdt_map settings(my_number, alloc);               // each device has a number that no other one has
 * (void)settings.try_set("name", value);
 * (void)settings.erase("color");
 *
 * // To another device, which has sent its settings.version():
 * (void)settings.try_encode_since(their_version, message);   // only what it does not know; or `{}` for all
 * // and there:
 * auto changed = settings.try_merge(message);                // result<bool>; twice does no harm
 *
 * reloco::crdt_counter seen(my_number, alloc);
 * (void)seen.try_add(3);                                     // seen.value() is the sum over all devices
 * @endcode
 *
 * - **Numbers of devices.** If two use the same one, they will differ for ever. A device that lost its data, or went
 *   back to an old copy, needs a new number: draw it from 64 random bits each time.
 * - **The last change** of a key is the one whose device had heard of more changes; no clock is needed, and one after
 *   another always wins, as does either, the same everywhere, of two that did not know of each other.
 * - **Removed keys** leave a note, as an older change might still come. `forget_removed` drops these once everybody has
 *   heard of them.
 * - Messages are for devices that you trust to belong to the group: anyone can change everything. A damaged or hostile
 *   one is refused (`bad_message`) or changes values, and does nothing worse. After an error nothing has changed.
 */

#include "allocator.hpp"
#include "array.hpp"
#include "byte_cursor.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "text_map.hpp"
#include "vector.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <tuple>
#include <utility>

namespace reloco {

/** @brief Up to which of its changes a device is known. */
struct crdt_known {
  std::uint64_t replica{0};
  std::uint64_t count{0}; ///< Never 0 in a version.
};

namespace detail {

/** @brief Adds numbers and bytes to a vector, and takes all of them back after an error. */
class RELOCO_POINTER crdt_writer {
public:
  explicit crdt_writer(vector<std::byte> &out RELOCO_LIFETIMEBOUND) noexcept : out_(out), before_(out.size()) {}
  void number(std::uint64_t v) noexcept {
    array<std::byte, 10> room{};
    byte_writer w(room.as_span());
    std::ignore = w.try_write_uleb128(v); // 10 bytes hold any number
    bytes(w.written());
  }
  void bytes(span<const std::byte> b) noexcept {
    if (ok_) {
      ok_ = out_.try_append(b);
    }
  }
  [[nodiscard]] result<void> finish() noexcept {
    if (!ok_) {
      out_.truncate(before_);
    }
    return ok_;
  }

private:
  vector<std::byte> &out_;
  std::size_t before_;
  result<void> ok_{};
};

/** @brief Reads them; what is wrong is `bad_message`. */
class RELOCO_POINTER crdt_reader {
public:
  explicit crdt_reader(span<const std::byte> data RELOCO_LIFETIMEBOUND) noexcept : in_(data) {}
  [[nodiscard]] std::uint64_t number() noexcept {
    const auto v = in_.try_read_uleb128();
    good_ = good_ && v.has_value();
    return good_ ? *v : 0;
  }
  /** @brief A number that says how many things of at least @p least bytes follow. */
  [[nodiscard]] std::size_t amount(std::size_t least) noexcept {
    const std::uint64_t n = number();
    if (n > in_.remaining() / least) {
      good_ = false;
    }
    return good_ ? static_cast<std::size_t>(n) : 0;
  }
  [[nodiscard]] span<const std::byte> bytes(std::size_t n) noexcept {
    const auto b = in_.try_read_bytes(n);
    good_ = good_ && b.has_value();
    return good_ ? *b : span<const std::byte>();
  }
  /** @brief Whether the next byte is @p what: each kind of message begins with one of its own. */
  void expect(std::uint8_t what) noexcept { good_ = number() == what && good_; }
  void refuse() noexcept { good_ = false; }
  [[nodiscard]] bool good() const noexcept { return good_; }
  [[nodiscard]] bool at_good_end() const noexcept { return good_ && in_.at_end(); }

private:
  byte_reader in_;
  bool good_{true};
};

enum class crdt_kind : std::uint8_t { counter = 0xC1, map = 0xC2, text = 0xC3 };

} // namespace detail

/** @brief Of which changes something knows: for each device, up to which one. */
class RELOCO_OWNER crdt_version {
public:
  explicit crdt_version(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : known_(alloc) {}

  /** @brief In the order of their numbers. */
  [[nodiscard]] span<const crdt_known> entries() const noexcept RELOCO_LIFETIMEBOUND {
    return span<const crdt_known>(known_);
  }
  /** @brief Up to which change of @p replica; 0 if it knows of none. */
  [[nodiscard]] std::uint64_t count(std::uint64_t replica) const noexcept {
    const std::size_t i = place_of(replica);
    return i < known_.size() && known_[i].replica == replica ? known_[i].count : 0;
  }
  /** @brief Whether it knows all that @p other does. */
  [[nodiscard]] bool includes(const crdt_version &other) const noexcept {
    return std::all_of(other.known_.begin(), other.known_.end(),
                       [this](const crdt_known &k) noexcept { return count(k.replica) >= k.count; });
  }
  [[nodiscard]] bool operator==(const crdt_version &o) const noexcept { return includes(o) && o.includes(*this); }
  [[nodiscard]] bool operator!=(const crdt_version &o) const noexcept { return !(*this == o); }

  /** @brief It now knows of the changes of @p replica up to @p count, if it did not. */
  [[nodiscard]] result<void> try_raise(std::uint64_t replica, std::uint64_t count) noexcept {
    const std::size_t i = place_of(replica);
    if (i < known_.size() && known_[i].replica == replica) {
      known_[i].count = std::max(known_[i].count, count);
      return {};
    }
    if (count != 0) {
      RELOCO_RETURN_IF_ERROR(known_.try_insert_at(i, crdt_known{replica, count}));
    }
    return {};
  }
  /** @brief And of all that @p other does. */
  [[nodiscard]] result<void> try_join(const crdt_version &other) noexcept {
    RELOCO_RETURN_IF_ERROR(known_.try_reserve(saturating_sum(known_.size(), other.known_.size())));
    for (const crdt_known &k : other.known_) {
      std::ignore = try_raise(k.replica, k.count); // there is room
    }
    return {};
  }
  /** @brief Only what @p other knows, too: with the versions of all devices it gives what everybody has. */
  void keep_common(const crdt_version &other) noexcept {
    std::size_t kept = 0;
    for (std::size_t i = 0; i < known_.size(); ++i) {
      const crdt_known k{known_[i].replica, std::min(known_[i].count, other.count(known_[i].replica))};
      if (k.count != 0) {
        known_[kept++] = k;
      }
    }
    known_.truncate(kept);
  }
  [[nodiscard]] allocator_ref allocator() const noexcept { return known_.get_allocator(); }
  /** @brief Room for @p more devices, for which `try_raise` then does not fail. */
  [[nodiscard]] result<void> try_reserve(std::size_t more) noexcept {
    return known_.try_reserve(saturating_sum(known_.size(), more));
  }
  [[nodiscard]] result<crdt_version> try_clone(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
    crdt_version v(alloc);
    RELOCO_RETURN_IF_ERROR(v.known_.try_append(entries()));
    return v;
  }

  /** @brief Appends it to @p out, to be sent. */
  [[nodiscard]] result<void> try_encode(vector<std::byte> &out) const noexcept {
    detail::crdt_writer w(out);
    write(w);
    return w.finish();
  }
  [[nodiscard]] static result<crdt_version> try_decode(span<const std::byte> data,
                                                       allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    detail::crdt_reader in(data);
    crdt_version v(alloc);
    RELOCO_RETURN_IF_ERROR(v.read(in));
    if (!in.at_good_end()) {
      return reloco::unexpected(error::bad_message);
    }
    return v;
  }

  // For the types that have one in their messages.
  void write(detail::crdt_writer &w) const noexcept {
    w.number(known_.size());
    std::uint64_t last = 0;
    for (const crdt_known &k : known_) {
      w.number(k.replica - last);
      w.number(k.count);
      last = k.replica;
    }
  }
  /** @brief Replaces it. An error is one of the memory; @p in says whether it was good. */
  [[nodiscard]] result<void> read(detail::crdt_reader &in) noexcept {
    known_.clear();
    const std::size_t n = in.amount(2);
    RELOCO_RETURN_IF_ERROR(known_.try_reserve(n));
    std::uint64_t last = 0;
    for (std::size_t i = 0; i < n; ++i) {
      const std::uint64_t step = in.number();
      const crdt_known k{last + step, in.number()};
      if (k.count == 0 || (i != 0 && k.replica <= last)) { // also if the sum has wrapped
        in.refuse();
        break;
      }
      std::ignore = known_.try_push_back(k);
      last = k.replica;
    }
    return {};
  }

private:
  [[nodiscard]] std::size_t place_of(std::uint64_t replica) const noexcept {
    const auto at = std::lower_bound(known_.begin(), known_.end(), replica,
                                     [](const crdt_known &k, std::uint64_t r) noexcept { return k.replica < r; });
    return static_cast<std::size_t>(at - known_.begin());
  }

  vector<crdt_known> known_;
};

/** @brief A number that each device adds to. It wraps at 64 bits. */
class RELOCO_OWNER crdt_counter {
public:
  crdt_counter(std::uint64_t replica, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : up_(alloc), down_(alloc), replica_(replica) {}

  /** @brief The sum of what was added on all devices, as far as it is known here. */
  [[nodiscard]] std::int64_t value() const noexcept {
    return static_cast<std::int64_t>(sum_of(up_) - sum_of(down_)); // both wrap
  }
  /** @brief `integer_overflow` once this device alone has added 2^64. */
  [[nodiscard]] result<void> try_add(std::int64_t n) noexcept {
    const bool less = n < 0;
    const std::uint64_t size = less ? std::uint64_t{0} - static_cast<std::uint64_t>(n) : static_cast<std::uint64_t>(n);
    crdt_version &side = less ? down_ : up_;
    const auto all = checked_add(side.count(replica_), size);
    if (!all) {
      return reloco::unexpected(error::integer_overflow);
    }
    return side.try_raise(replica_, *all);
  }
  /** @brief Appends all of it to @p out: a few bytes for each device. */
  [[nodiscard]] result<void> try_encode(vector<std::byte> &out) const noexcept {
    detail::crdt_writer w(out);
    w.number(static_cast<std::uint8_t>(detail::crdt_kind::counter));
    up_.write(w);
    down_.write(w);
    return w.finish();
  }
  /** @brief Takes what another one knows, and says whether something was new. Older messages do no harm. */
  [[nodiscard]] result<bool> try_merge(span<const std::byte> message) noexcept {
    detail::crdt_reader in(message);
    const allocator_ref alloc = up_.allocator();
    crdt_version up(alloc);
    crdt_version down(alloc);
    in.expect(static_cast<std::uint8_t>(detail::crdt_kind::counter));
    RELOCO_RETURN_IF_ERROR(up.read(in));
    RELOCO_RETURN_IF_ERROR(down.read(in));
    if (!in.at_good_end()) {
      return reloco::unexpected(error::bad_message);
    }
    if (up_.includes(up) && down_.includes(down)) {
      return false;
    }
    RELOCO_RETURN_IF_ERROR(up.try_join(up_));
    RELOCO_RETURN_IF_ERROR(down.try_join(down_));
    up_ = std::move(up);
    down_ = std::move(down);
    return true;
  }

private:
  [[nodiscard]] static std::uint64_t sum_of(const crdt_version &v) noexcept {
    std::uint64_t sum = 0;
    for (const crdt_known &k : v.entries()) {
      sum += k.count;
    }
    return sum;
  }

  crdt_version up_; // what each device has added, as its count
  crdt_version down_;
  std::uint64_t replica_;
};

/** @brief Bytes for text keys, of which the last change counts. See the file comment. */
class RELOCO_OWNER crdt_map {
public:
  crdt_map(std::uint64_t replica, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : items_(alloc), version_(alloc), replica_(replica) {}

  /** @brief How many keys there are. */
  [[nodiscard]] std::size_t size() const noexcept { return items_.size() - removed_; }
  /** @brief How many removed ones it still has a note of. */
  [[nodiscard]] std::size_t removed() const noexcept { return removed_; }
  /** @brief What it knows, for `try_encode_since` of another device. */
  [[nodiscard]] const crdt_version &version() const noexcept RELOCO_LIFETIMEBOUND { return version_; }

  [[nodiscard]] optional<span<const std::byte>> find(string_view key) const noexcept RELOCO_LIFETIMEBOUND {
    const auto i = items_.find(key);
    return i && !i->is_gone ? optional<span<const std::byte>>(i->value) : nullopt;
  }
  /** @brief Calls `visit(string_view key, span<const std::byte> value)` for all, in the order of the keys. */
  template <typename Visit> void for_each(Visit &&visit) const noexcept {
    for (const auto e : items_) {
      if (!e.value.is_gone) {
        visit(e.key, span<const std::byte>(e.value.value));
      }
    }
  }

  [[nodiscard]] result<void> try_set(string_view key, span<const std::byte> value) noexcept {
    return change(key, value, false);
  }
  /** @brief Whether it was there. It needs memory for its note. */
  [[nodiscard]] result<bool> try_erase(string_view key) noexcept {
    if (!find(key)) {
      return false;
    }
    RELOCO_RETURN_IF_ERROR(change(key, {}, true));
    return true;
  }

  /** @brief Appends a message to @p out with what @p known does not have: a version of another device, or an empty one.
   * The message is good for everybody who knows as much. */
  [[nodiscard]] result<void> try_encode_since(const crdt_version &known, vector<std::byte> &out) const noexcept {
    RELOCO_ASSIGN_OR_RETURN(crdt_version since, version_.try_clone(version_.allocator()));
    since.keep_common(known);
    std::size_t n = 0;
    for (const auto e : items_) {
      n += e.value.time > since.count(e.value.replica) ? 1U : 0U;
    }
    detail::crdt_writer w(out);
    w.number(static_cast<std::uint8_t>(detail::crdt_kind::map));
    since.write(w);
    version_.write(w);
    w.number(n);
    for (const auto e : items_) {
      const item &i = e.value;
      if (i.time <= since.count(i.replica)) {
        continue;
      }
      w.number(i.replica);
      w.number(i.time);
      w.number(e.key.size());
      w.bytes(span<const char>(e.key).as_bytes());
      w.number(i.is_gone ? 1 : 0);
      w.number(i.value.size()); // nothing for a removed one
      w.bytes(span<const std::byte>(i.value));
    }
    return w.finish();
  }

  /** @brief Takes what a message has, and says whether something was new. `invalid_state`: it begins later than what is
   * known here, so another one is missing; ask again with `version()`. */
  [[nodiscard]] result<bool> try_merge(span<const std::byte> message) noexcept {
    const allocator_ref alloc = version_.allocator();
    crdt_version since(alloc);
    crdt_version until(alloc);
    detail::crdt_reader in(message);
    in.expect(static_cast<std::uint8_t>(detail::crdt_kind::map));
    RELOCO_RETURN_IF_ERROR(since.read(in));
    RELOCO_RETURN_IF_ERROR(until.read(in));
    const std::size_t n = in.amount(5);
    // First all is looked at, and what is new is made ready; then nothing can fail.
    text_map<item> news(alloc);
    for (std::size_t k = 0; k < n && in.good(); ++k) {
      RELOCO_RETURN_IF_ERROR(read_item(in, until, news));
    }
    if (!in.at_good_end()) {
      return reloco::unexpected(error::bad_message);
    }
    if (!version_.includes(since)) {
      return reloco::unexpected(error::invalid_state);
    }
    if (version_.includes(until)) {
      return false;
    }
    RELOCO_RETURN_IF_ERROR(until.try_join(version_));
    std::uint64_t clock = clock_;
    for (const crdt_known &e : until.entries()) {
      clock = std::max(clock, e.count);
    }
    RELOCO_RETURN_IF_ERROR(until.try_raise(replica_, clock));
    RELOCO_RETURN_IF_ERROR(take(news));
    version_ = std::move(until);
    clock_ = clock;
    return !news.empty();
  }

  /**
   * @brief Drops the notes of removed keys that no message can bring back; how many.
   * @param everybody What all devices know: `keep_common` of all their versions. They must be recent: each `try_merge`
   * and each change of a device moves its own count in its version on.
   * @param members The numbers of all devices. One that is left out, and knows less, can bring removed keys back.
   */
  std::size_t forget_removed(const crdt_version &everybody, span<const std::uint64_t> members) noexcept {
    std::uint64_t time = members.empty() ? 0 : ~std::uint64_t{0};
    for (const std::uint64_t m : members) {
      time = std::min(time, everybody.count(m));
    }
    const std::size_t n =
        items_.erase_if([time](string_view, const item &i) noexcept { return i.is_gone && i.time <= time; });
    removed_ -= n;
    return n;
  }

private:
  struct RELOCO_OWNER item {
    explicit item(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : value(alloc) {}
    vector<std::byte> value;
    std::uint64_t time{0}; // the number of the change for its device, and more than of all that it knew of
    std::uint64_t replica{0};
    bool is_gone{false};

    [[nodiscard]] bool is_after(const item &o) const noexcept {
      return time != o.time ? time > o.time : replica > o.replica;
    }
  };

  [[nodiscard]] result<void> change(string_view key, span<const std::byte> value, bool gone) noexcept {
    if (clock_ == ~std::uint64_t{0}) {
      return reloco::unexpected(error::integer_overflow);
    }
    item i(version_.allocator());
    RELOCO_RETURN_IF_ERROR(i.value.try_append(value));
    i.time = clock_ + 1U;
    i.replica = replica_;
    i.is_gone = gone;
    const auto before = items_.find(key);
    const bool was_gone = before && before->is_gone;
    RELOCO_RETURN_IF_ERROR(version_.try_reserve(1));
    RELOCO_RETURN_IF_ERROR(items_.try_assign(key, std::move(i)));
    ++clock_;
    std::ignore = version_.try_raise(replica_, clock_);
    removed_ += gone ? 1U : 0U;
    removed_ -= was_gone ? 1U : 0U;
    return {};
  }
  /** @brief Reads one, and keeps it in @p news if it is. */
  [[nodiscard]] result<void> read_item(detail::crdt_reader &in, const crdt_version &until,
                                       text_map<item> &news) const noexcept {
    item i(version_.allocator());
    i.replica = in.number();
    i.time = in.number();
    const std::size_t key_size = in.amount(1);
    const string_view key = string_view::from_bytes(in.bytes(key_size));
    const std::uint64_t gone = in.number();
    const std::size_t size = in.amount(1);
    const auto value = in.bytes(size);
    i.is_gone = gone == 1;
    if (gone > 1 || (i.is_gone && size != 0) || i.time == 0 || i.time > until.count(i.replica)) {
      in.refuse();
    }
    // Known, and perhaps forgotten; or older than what there is.
    if (!in.good() || i.time <= version_.count(i.replica)) {
      return {};
    }
    const auto mine = items_.find(key);
    const auto other = news.find(key);
    if ((mine && !i.is_after(*mine)) || (other && !i.is_after(*other))) {
      return {};
    }
    RELOCO_RETURN_IF_ERROR(i.value.try_append(value));
    return news.try_assign(key, std::move(i));
  }
  /** @brief Makes places for all of @p news, and only then fills them. */
  [[nodiscard]] result<void> take(text_map<item> &news) noexcept {
    result<void> good{};
    for (const auto e : news) {
      if (!items_.contains(e.key)) {
        good = items_.try_insert(e.key, item(version_.allocator())); // with time 0
      }
      if (!good) {
        break;
      }
    }
    if (!good) {
      items_.erase_if([](string_view, const item &i) noexcept { return i.time == 0; });
      return good;
    }
    news.for_each_mut([this](string_view key, item &i) noexcept {
      if (const auto at = items_.find_mut(key)) {
        removed_ -= at->is_gone ? 1U : 0U;
        removed_ += i.is_gone ? 1U : 0U;
        std::swap(*at, i);
      }
    });
    return {};
  }

  text_map<item> items_;
  crdt_version version_; // with clock_ for this device, as its next change has a higher number
  std::uint64_t replica_;
  std::uint64_t clock_{0};
  std::size_t removed_{0};
};

} // namespace reloco
