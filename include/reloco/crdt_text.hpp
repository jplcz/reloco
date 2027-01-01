// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file crdt_text.hpp
 * @brief `crdt_text`: a text that several people edit at once, each on a device of their own and also without a
 * connection. Once all have heard of all changes, in whatever order, they have the same text.
 *
 * @code
 * reloco::crdt_text text(my_number, alloc);                     // each device has a number that no other one has
 * (void)text.try_insert(0, "Hello");
 * (void)text.try_erase(0, 1);
 *
 * // To another device, which has sent its text.try_version(alloc), or `{}` for all:
 * (void)text.try_encode_since(their_version, message);
 * // and there, where `changed` tells the window what to do:
 * auto r = text.try_merge(message, [&](const reloco::crdt_text_change &c) noexcept {
 *   (void)shown.try_replace(c.at, c.at + c.erased, c.inserted);   // such as a text_buffer
 * });
 *
 * auto cursor = text.anchor(at);                                // stays at its letter, whatever others do
 * text.position(cursor);
 * @endcode
 *
 * - **Order.** What one types in one go stays together, also if others type at the same place: one comes after the
 *   other. That is the order of Fugue (Weidner and Kleppmann, "The Art of the Fugue").
 * - **Numbers of devices.** If two use the same one, they will differ for ever. A device that lost changes that it had
 *   sent already, such as by going back to an old copy, needs a new number: draw it from 64 random bits.
 * - **To keep it** write all of it (`try_encode_since` with an empty version), and merge that into an empty text.
 * - Positions are bytes, and each byte is a letter of its own here. Keep to the borders of characters (`utf8.hpp`);
 *   then the text stays UTF-8, as long as all others do so, too.
 * - Nothing is forgotten: erased text stays, for those who have not heard of it, and a piece in each text takes some
 * 130 bytes more. To change or find something takes a few steps, however long the text is.
 * - Messages are for devices that you trust to belong to the group: anyone can change everything, and make it slow. A
 *   damaged or hostile one is refused (`bad_message`) or changes the text, and does nothing worse. After an error
 *   nothing has changed.
 */

#include "allocator.hpp"
#include "crdt.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "typed_index.hpp"
#include "vector.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <tuple>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief Of which changes of a text something knows. Both are needed, as each has its own numbers. */
struct RELOCO_OWNER crdt_text_version {
  explicit crdt_text_version(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : inserted(alloc), erased(alloc) {}
  crdt_version inserted;
  crdt_version erased;
};

/** @brief What another device has changed: the bytes that went away at a position, or came there. */
struct RELOCO_POINTER crdt_text_change {
  std::size_t at{0};
  std::size_t erased{0};
  string_view inserted{};
};

/** @brief A place between two letters, which stays after the letter that was before it. It is the same on all devices.
 */
struct crdt_text_anchor {
  std::uint64_t replica{0};
  std::uint64_t letter{0};
  bool is_begin{true}; ///< There was none before it.
};

/** @brief See the file comment. Move-only. */
class RELOCO_OWNER crdt_text {
public:
  crdt_text(std::uint64_t replica, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : letters_(alloc), runs_(alloc), log_(alloc), devices_(alloc), order_(alloc), replica_(replica) {}

  [[nodiscard]] std::size_t size() const noexcept { return size_of(root_); }
  [[nodiscard]] bool empty() const noexcept { return size() == 0; }
  /** @brief The text from @p at on, as far as it is in one piece; empty at the end. */
  [[nodiscard]] string_view part_at(std::size_t at) const noexcept RELOCO_LIFETIMEBOUND {
    const place p = find(at);
    return p.run.is_none() ? string_view() : text_of(p.run).substr(p.offset);
  }
  /** @brief Calls `visit(string_view)` for the pieces of the text from @p begin to before @p end, or its end. */
  template <typename Visit> void for_each_part(std::size_t begin, std::size_t end, Visit &&visit) const noexcept {
    place p = find(begin);
    for (std::size_t left = end > begin ? end - begin : 0; left != 0 && !p.run.is_none();) {
      if (!runs_[p.run].is_erased) {
        const string_view part = text_of(p.run).substr(p.offset, left);
        left -= part.size();
        visit(part);
      }
      p = place{after(p.run), 0};
    }
  }

  // ---- changing it here ----

  /** @brief Puts @p text, which is not a part of this one, in at @p at; `out_of_range` behind the end. */
  [[nodiscard]] result<void> try_insert(std::size_t at, string_view text) noexcept { return try_replace(at, at, text); }
  /** @brief Takes the bytes from @p begin to before @p end away. */
  [[nodiscard]] result<void> try_erase(std::size_t begin, std::size_t end) noexcept {
    return try_replace(begin, end, string_view());
  }
  /** @brief Puts @p text in the place of the bytes from @p begin to before @p end. */
  [[nodiscard]] result<void> try_replace(std::size_t begin, std::size_t end, string_view text) noexcept {
    if (begin > end || end > size()) {
      return reloco::unexpected(error::out_of_range);
    }
    std::size_t pieces = 0;
    for_each_part(begin, end, [&pieces](string_view) noexcept { ++pieces; });
    RELOCO_RETURN_IF_ERROR(reserve(4, saturating_sum(pieces, std::size_t{1}), text.size(), 1));
    const device_id me = device_of(replica_);
    if (!text.empty()) { // first, so that it comes before what is erased, where its writer was
      const change c = insertion_at(begin, me, text.size());
      insert(c);
      note(c);
      std::ignore = letters_.try_append(span<const char>(text));
      devices_[me].inserted += text.size();
    }
    erase_here(me, saturating_add(begin, text.size()), end - begin);
    return {};
  }

  // ---- places ----

  /** @brief The place @p at, or the end if it is behind that. */
  [[nodiscard]] crdt_text_anchor anchor(std::size_t at) const noexcept {
    at = std::min(at, size());
    if (at == 0) {
      return {};
    }
    const place p = find(at - 1U);
    const run &r = runs_[p.run];
    return {devices_[r.device].number, r.first + p.offset, false};
  }
  /** @brief Where it is now. If its letter was erased, where that was. `not_found`: that letter is not known here. */
  [[nodiscard]] result<std::size_t> position(const crdt_text_anchor &a) const noexcept {
    if (a.is_begin) {
      return std::size_t{0};
    }
    const device_id d = find_device(a.replica);
    if (d.is_none() || a.letter >= devices_[d].inserted) {
      return reloco::unexpected(error::not_found);
    }
    const place p = find_letter(d, a.letter);
    return position_of(p.run) + (runs_[p.run].is_erased ? 0 : p.offset + 1U);
  }

  // ---- other devices ----

  /** @brief What is known here, for `try_encode_since` of another device. */
  [[nodiscard]] result<crdt_text_version> try_version(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
    crdt_text_version v(alloc);
    RELOCO_RETURN_IF_ERROR(v.inserted.try_reserve(devices_.size()));
    RELOCO_RETURN_IF_ERROR(v.erased.try_reserve(devices_.size()));
    for (const device &d : devices_) {
      std::ignore = v.inserted.try_raise(d.number, d.inserted);
      std::ignore = v.erased.try_raise(d.number, d.erased);
    }
    return v;
  }

  /** @brief Appends a message to @p out with what @p known does not have: a version of another device, or an empty one.
   * The message is good for everybody who knows as much. */
  [[nodiscard]] result<void> try_encode_since(const crdt_text_version &known, vector<std::byte> &out) const noexcept {
    std::size_t n = 0;
    for (const change &c : log_) {
      n += known_part(known, c) < c.count ? 1U : 0U;
    }
    detail::crdt_writer w(out);
    w.number(static_cast<std::uint8_t>(detail::crdt_kind::text));
    w.number(devices_.size());
    for (const device &d : devices_) {
      w.number(d.number);
      w.number(std::min(known.inserted.count(d.number), d.inserted));
      w.number(std::min(known.erased.count(d.number), d.erased));
    }
    w.number(n);
    for (const change &c : log_) {
      if (const std::uint64_t skip = known_part(known, c); skip < c.count) {
        write(w, without(c, skip));
      }
    }
    return w.finish();
  }

  /** @brief Takes what a message has, and says whether something was new. `invalid_state`: it begins later than what is
   * known here, so another one is missing; ask again with `try_version`. */
  [[nodiscard]] result<bool> try_merge(span<const std::byte> message) noexcept {
    return try_merge(message, [](const crdt_text_change &) noexcept {});
  }
  /** @brief The same, and calls `changed(const crdt_text_change &)` for each change of the text, one after the other:
   * each position is right once those before it were made. It must not use this text. */
  template <typename F> [[nodiscard]] result<bool> try_merge(span<const std::byte> message, F &&changed) noexcept {
    static_assert(std::is_nothrow_invocable_v<F &, const crdt_text_change &>, "crdt_text: changed must be noexcept");
    // First all is looked at and counted, and there is room for it; then nothing can fail.
    vector<sender> senders(letters_.get_allocator());
    detail::crdt_reader first(message);
    RELOCO_RETURN_IF_ERROR(read_senders(first, senders));
    const amounts needed = look_at(first, senders);
    if (!first.at_good_end() || !has_each_once(senders)) {
      return reloco::unexpected(error::bad_message);
    }
    detail::crdt_reader second(message); // again from the start, with what the senders had then
    senders.clear();
    RELOCO_RETURN_IF_ERROR(read_senders(second, senders));
    for (const sender &s : senders) {
      const device_id d = find_device(s.number);
      if (s.inserted > (d.is_none() ? 0 : devices_[d].inserted) || s.erased > (d.is_none() ? 0 : devices_[d].erased)) {
        return reloco::unexpected(error::invalid_state);
      }
    }
    RELOCO_RETURN_IF_ERROR(
        reserve(saturating_add(needed.changes, needed.changes), needed.changes, needed.letters, senders.size()));
    for (sender &s : senders) {
      s.device = device_of(s.number);
    }
    bool is_new = false;
    for (std::uint64_t n = second.number(); n != 0; --n) {
      const incoming i = read(second, senders);
      change c = i.what;
      c.device = senders[i.from].device;
      c.target_device = i.target ? senders[*i.target].device : device_id();
      device &from = devices_[c.device];
      const std::uint64_t had = c.kind == change_kind::erase ? from.erased : from.inserted;
      const std::uint64_t skip = had - c.first; // as each sender goes on where it was, and that is known here
      if (skip >= c.count) {
        continue;
      }
      is_new = true;
      c = without(c, skip);
      c.letters = letters_.size();
      (c.kind == change_kind::erase ? from.erased : from.inserted) += c.count;
      note(c);
      if (c.kind == change_kind::erase) {
        erase_letters(c, changed);
      } else {
        const string_view text = i.text.substr(static_cast<std::size_t>(skip));
        std::ignore = letters_.try_append(span<const char>(text));
        const std::size_t at = insert(c);
        changed(crdt_text_change{at, 0, text});
      }
    }
    return is_new;
  }

private:
  using run_id = typed_index<struct crdt_run_tag>;
  using device_id = typed_index<struct crdt_device_tag>;

  /**
   * @brief Letters that one device typed one after the other, or a part of them.
   *
   * Each letter is a child of another one, before or after it; the text is that tree from the left to the right. In a
   * run each letter is the child after the one before it. All other children hang at the first letter (those before it)
   * or the last (those after it), as a run is parted where one comes between. Those of one letter on one side are in
   * the order of their devices' numbers and their own, so the tree, and with it the text, follows from the letters
   * alone.
   *
   * The runs are also in two search trees (treaps): by their place in the text, with the sizes, and by device and
   * number.
   */
  struct run {
    std::uint64_t first{0};  // the number of its first letter for its device
    std::size_t letters{0};  // where they are
    std::size_t size{0};     // how many
    std::size_t all_size{0}; // those that are not erased, with all below it in the first tree
    device_id device{};      //
    run_id before{};         // the first of its children before it
    run_id behind{};         // and after it
    run_id next{};           // the next child of the same letter on the same side
    run_id left{};
    run_id right{};
    run_id up{};
    run_id lower{}; // in the second tree
    run_id higher{};
    std::uint32_t priority{0};
    bool is_erased{false};
  };
  enum class change_kind : std::uint8_t { first = 0, after = 1, before = 2, erase = 3 }; // in messages
  /** @brief A change as it was made, in an order in which each comes after those that it needs. */
  struct change {
    std::uint64_t first{0}; // of its letters; erased ones are counted for themselves
    std::uint64_t count{0};
    std::uint64_t target{0}; // the letter that it is before or after, or the first that is erased
    std::size_t letters{0};
    device_id device{};
    device_id target_device{};
    change_kind kind{change_kind::first};
  };
  struct device {
    std::uint64_t number{0};
    std::uint64_t inserted{0}; // so many letters are known
    std::uint64_t erased{0};
  };
  struct place {
    run_id run{};
    std::size_t offset{0};
  };
  /** @brief A device in a message, and how much of it was known before the next change. */
  struct sender {
    std::uint64_t number{0};
    std::uint64_t inserted{0};
    std::uint64_t erased{0};
    device_id device{};
  };
  struct amounts {
    std::size_t changes{0};
    std::size_t letters{0};
  };
  struct RELOCO_POINTER incoming {
    change what{};       // without the devices
    std::size_t from{0}; // places among the senders
    optional<std::size_t> target{};
    string_view text{};
  };

  [[nodiscard]] std::size_t size_of(run_id n) const noexcept { return n.is_none() ? 0 : runs_[n].all_size; }
  [[nodiscard]] std::size_t own_size(run_id n) const noexcept { return runs_[n].is_erased ? 0 : runs_[n].size; }
  [[nodiscard]] string_view text_of(run_id n) const noexcept RELOCO_LIFETIMEBOUND {
    return string_view(span<const char>(letters_)).substr(runs_[n].letters, runs_[n].size);
  }

  // ---- memory ----

  /** @brief Room for @p more, and for as much again as there is, so that it is not moved for each change. */
  template <typename V> [[nodiscard]] static result<void> make_room(V &v, std::size_t more) noexcept {
    if (more <= v.capacity() - v.size()) {
      return {};
    }
    return v.try_reserve(std::max(saturating_sum(v.size(), more), saturating_sum(v.size(), v.size())));
  }
  [[nodiscard]] result<void> reserve(std::size_t runs, std::size_t changes, std::size_t letters,
                                     std::size_t devices) noexcept {
    if (runs > run_id::max - runs_.size() || devices > device_id::max - devices_.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    RELOCO_RETURN_IF_ERROR(make_room(runs_, runs));
    RELOCO_RETURN_IF_ERROR(make_room(log_, changes));
    RELOCO_RETURN_IF_ERROR(make_room(letters_, letters));
    RELOCO_RETURN_IF_ERROR(make_room(order_, devices));
    return make_room(devices_, devices);
  }
  [[nodiscard]] std::size_t place_of(std::uint64_t number) const noexcept {
    const auto at = std::lower_bound(order_.begin(), order_.end(), number,
                                     [this](device_id d, std::uint64_t n) noexcept { return devices_[d].number < n; });
    return static_cast<std::size_t>(at - order_.begin());
  }
  [[nodiscard]] device_id find_device(std::uint64_t number) const noexcept {
    const std::size_t i = place_of(number);
    return i < order_.size() && devices_[order_[i]].number == number ? order_[i] : device_id();
  }
  /** @brief The same; if it is new, there is room for it. */
  [[nodiscard]] device_id device_of(std::uint64_t number) noexcept {
    const device_id known = find_device(number);
    if (!known.is_none()) {
      return known;
    }
    const device_id d = devices_.next_id();
    const std::size_t at = place_of(number);
    std::ignore = order_.try_insert_at(at, d);
    std::ignore = devices_.try_push_back(device{number, 0, 0});
    return d;
  }
  /** @brief A new run, for which there is room, in neither tree yet. */
  [[nodiscard]] run_id make(device_id of, std::uint64_t first, std::size_t letters, std::size_t size) noexcept {
    random_ ^= random_ << 13U;
    random_ ^= random_ >> 17U;
    random_ ^= random_ << 5U;
    run r;
    r.device = of;
    r.first = first;
    r.letters = letters;
    r.size = size;
    r.priority = random_;
    const run_id n = runs_.next_id();
    std::ignore = runs_.try_push_back(r);
    return n;
  }

  // ---- the tree by places ----

  void renew(run_id n) noexcept {
    const std::size_t size = size_of(runs_[n].left) + size_of(runs_[n].right) + own_size(n);
    runs_[n].all_size = size;
  }
  void renew_from(run_id n) noexcept {
    for (; !n.is_none(); n = runs_[n].up) {
      renew(n);
    }
  }
  /** @brief Turns @p n and the one above it, so that it is above. */
  void rise(run_id n) noexcept {
    const run_id up = runs_[n].up;
    const run_id top = runs_[up].up;
    const bool was_left = runs_[up].left == n;
    const run_id between = was_left ? runs_[n].right : runs_[n].left;
    (was_left ? runs_[up].left : runs_[up].right) = between;
    if (!between.is_none()) {
      runs_[between].up = up;
    }
    (was_left ? runs_[n].right : runs_[n].left) = up;
    runs_[up].up = n;
    runs_[n].up = top;
    if (top.is_none()) {
      root_ = n;
    } else {
      (runs_[top].left == up ? runs_[top].left : runs_[top].right) = n;
    }
    renew(up);
    renew(n);
  }
  /** @brief Puts @p n directly before or after @p at; it is the only one if there is none. */
  void hang(run_id n, run_id at, bool behind) noexcept {
    if (at.is_none()) {
      root_ = n;
      renew(n);
      return;
    }
    run_id below = behind ? runs_[at].right : runs_[at].left;
    bool right = behind;
    while (!below.is_none()) {
      at = below;
      right = !behind;
      below = behind ? runs_[at].left : runs_[at].right;
    }
    (right ? runs_[at].right : runs_[at].left) = n;
    runs_[n].up = at;
    renew_from(n);
    while (!runs_[n].up.is_none() && runs_[runs_[n].up].priority < runs_[n].priority) {
      rise(n);
    }
  }
  /** @brief The one after it in the text, erased or not. */
  [[nodiscard]] run_id after(run_id n) const noexcept {
    if (run_id at = runs_[n].right; !at.is_none()) {
      while (!runs_[at].left.is_none()) {
        at = runs_[at].left;
      }
      return at;
    }
    run_id up = runs_[n].up;
    while (!up.is_none() && runs_[up].right == n) {
      n = up;
      up = runs_[n].up;
    }
    return up;
  }
  /** @brief Where the letter @p at of the text is. */
  [[nodiscard]] place find(std::size_t at) const noexcept {
    run_id n = root_;
    while (!n.is_none()) {
      const std::size_t left = size_of(runs_[n].left);
      if (at < left) {
        n = runs_[n].left;
        continue;
      }
      at -= left;
      if (at < own_size(n)) {
        return {n, at};
      }
      at -= own_size(n);
      n = runs_[n].right;
    }
    return {};
  }
  /** @brief How many letters are before it. */
  [[nodiscard]] std::size_t position_of(run_id n) const noexcept {
    std::size_t before = size_of(runs_[n].left);
    for (run_id up = runs_[n].up; !up.is_none(); up = runs_[n].up) {
      if (runs_[up].right == n) {
        before += size_of(runs_[up].left) + own_size(up);
      }
      n = up;
    }
    return before;
  }

  // ---- the tree by numbers ----

  [[nodiscard]] bool is_lower(run_id a, run_id b) const noexcept {
    return runs_[a].device != runs_[b].device ? runs_[a].device < runs_[b].device : runs_[a].first < runs_[b].first;
  }
  void set_link(run_id n, bool higher, run_id to) noexcept {
    if (n.is_none()) {
      numbers_ = to;
    } else {
      (higher ? runs_[n].higher : runs_[n].lower) = to;
    }
  }
  void index(run_id n) noexcept {
    run_id at = numbers_;
    run_id up{};
    bool higher = false;
    while (!at.is_none() && runs_[at].priority >= runs_[n].priority) {
      up = at;
      higher = is_lower(at, n);
      at = higher ? runs_[at].higher : runs_[at].lower;
    }
    set_link(up, higher, n);
    // What was there is parted: the lower ones go to one side of it, and the higher ones to the other.
    run_id low = n;
    run_id high = n;
    while (!at.is_none()) {
      if (is_lower(at, n)) {
        set_link(low, low != n, at);
        low = at;
        at = runs_[at].higher;
      } else {
        set_link(high, high == n, at);
        high = at;
        at = runs_[at].lower;
      }
    }
    set_link(low, low != n, run_id());
    set_link(high, high == n, run_id());
  }
  /** @brief Where a letter that is known is. */
  [[nodiscard]] place find_letter(device_id of, std::uint64_t letter) const noexcept {
    run_id best{};
    for (run_id n = numbers_; !n.is_none();) {
      const run &r = runs_[n];
      if (r.device < of || (r.device == of && r.first <= letter)) {
        best = n;
        n = r.higher;
      } else {
        n = r.lower;
      }
    }
    return {best, static_cast<std::size_t>(letter - runs_[best].first)};
  }

  // ---- the tree of letters ----

  /** @brief Parts a run, so that a new one begins with its letter @p at; gives that. */
  [[nodiscard]] run_id part(run_id n, std::size_t at) noexcept {
    const run whole = runs_[n];
    const run_id tail = make(whole.device, whole.first + at, whole.letters + at, whole.size - at);
    runs_[tail].is_erased = whole.is_erased;
    runs_[tail].behind = whole.behind;
    runs_[n].behind = tail;
    runs_[n].size = at;
    renew_from(n);
    hang(tail, n, true);
    index(tail);
    return tail;
  }
  [[nodiscard]] bool is_child_before(run_id a, run_id b) const noexcept {
    const run &x = runs_[a];
    const run &y = runs_[b];
    return x.device != y.device ? devices_[x.device].number < devices_[y.device].number : x.first < y.first;
  }
  /** @brief Makes @p n a child of @p parent, or of the beginning if that is none. */
  void adopt(run_id n, run_id parent, bool behind) noexcept {
    run_id last{};
    run_id next = parent.is_none() ? top_ : behind ? runs_[parent].behind : runs_[parent].before;
    while (!next.is_none() && is_child_before(next, n)) {
      last = next;
      next = runs_[next].next;
    }
    runs_[n].next = next;
    if (!last.is_none()) {
      runs_[last].next = n;
    } else if (parent.is_none()) {
      top_ = n;
    } else {
      (behind ? runs_[parent].behind : runs_[parent].before) = n;
    }
    if (!next.is_none()) { // before all that hangs at the next one
      while (!runs_[next].before.is_none()) {
        next = runs_[next].before;
      }
      hang(n, next, false);
    } else if (!behind) {
      hang(n, parent, false);
    } else if (last.is_none()) {
      hang(n, parent, true);
    } else { // after all that hangs at the last one
      for (run_id at = runs_[last].behind; !at.is_none();
           at = runs_[at].next.is_none() ? runs_[at].behind : runs_[at].next) {
        last = at;
      }
      hang(n, last, true);
    }
    index(n);
  }
  /** @brief Puts new letters to their place, for which there is room; gives where that is in the text. */
  std::size_t insert(const change &c) noexcept {
    const auto size = static_cast<std::size_t>(c.count);
    run_id parent{};
    if (c.kind != change_kind::first) {
      const place p = find_letter(c.target_device, c.target);
      parent = p.run;
      if (c.kind == change_kind::before) {
        parent = p.offset == 0 ? p.run : part(p.run, p.offset);
      } else if (const run &r = runs_[p.run]; p.offset + 1U != r.size) {
        std::ignore = part(p.run, p.offset + 1U);
      } else if (r.device == c.device && r.first + r.size == c.first && r.letters + r.size == c.letters &&
                 r.behind.is_none() && !r.is_erased) { // it goes on typing
        const std::size_t at = position_of(p.run) + r.size;
        runs_[p.run].size += size;
        renew_from(p.run);
        return at;
      }
    }
    const run_id n = make(c.device, c.first, c.letters, size);
    adopt(n, parent, c.kind != change_kind::before);
    return position_of(n);
  }
  /**
   * @brief How letters come to @p at: as a child after the letter to the left of it if that has none there, and else as
   * one before the letter to the right of it, erased or not, which then has none. That keeps together what is typed.
   */
  [[nodiscard]] change insertion_at(std::size_t at, device_id me, std::size_t size) const noexcept {
    change c;
    c.device = me;
    c.first = devices_[me].inserted;
    c.count = size;
    c.letters = letters_.size();
    place p;
    if (at == 0) {
      if (top_.is_none()) {
        return c;
      }
      p.run = root_;
      while (!runs_[p.run].left.is_none()) {
        p.run = runs_[p.run].left;
      }
    } else {
      p = find(at - 1U);
      if (p.offset + 1U != runs_[p.run].size) {
        ++p.offset;
      } else if (!runs_[p.run].behind.is_none()) {
        p = place{after(p.run), 0};
      } else {
        c.kind = change_kind::after;
      }
    }
    if (c.kind != change_kind::after) {
      c.kind = change_kind::before;
    }
    c.target_device = runs_[p.run].device;
    c.target = runs_[p.run].first + p.offset;
    return c;
  }

  // ---- erasing ----

  void mark_erased(run_id n) noexcept {
    runs_[n].is_erased = true;
    renew_from(n);
  }
  void erase_here(device_id me, std::size_t at, std::size_t count) noexcept {
    while (count != 0) {
      const place p = find(at);
      const run_id n = p.offset == 0 ? p.run : part(p.run, p.offset);
      if (runs_[n].size > count) {
        std::ignore = part(n, count);
      }
      change c;
      c.kind = change_kind::erase;
      c.device = me;
      c.first = devices_[me].erased;
      c.count = runs_[n].size;
      c.target_device = runs_[n].device;
      c.target = runs_[n].first;
      devices_[me].erased += c.count;
      note(c);
      mark_erased(n);
      count -= runs_[n].size;
    }
  }
  template <typename F> void erase_letters(const change &c, F &changed) noexcept {
    std::uint64_t letter = c.target;
    for (std::uint64_t left = c.count; left != 0;) {
      const place p = find_letter(c.target_device, letter);
      run_id n = p.run;
      std::size_t size = runs_[n].size - p.offset;
      if (!runs_[n].is_erased) { // else another one was faster
        n = p.offset == 0 ? n : part(n, p.offset);
        if (size > left) {
          size = static_cast<std::size_t>(left);
          std::ignore = part(n, size);
        }
        mark_erased(n);
        changed(crdt_text_change{position_of(n), size, {}});
      }
      const std::uint64_t done = std::min<std::uint64_t>(size, left);
      letter += done;
      left -= done;
    }
  }

  // ---- the log, and messages ----

  /** @brief Writes a change down, as a part of the last one if it only goes on with that. */
  void note(const change &c) noexcept {
    if (!log_.empty()) {
      change &last = log_.back();
      const bool erases = c.kind == change_kind::erase;
      const bool goes_on =
          last.device == c.device && last.first + last.count == c.first &&
          (erases ? last.kind == change_kind::erase && last.target_device == c.target_device &&
                        last.target + last.count == c.target
                  : last.kind != change_kind::erase && c.kind == change_kind::after && c.target_device == c.device &&
                        c.target + 1U == c.first && last.letters + last.count == c.letters);
      if (goes_on) {
        last.count += c.count;
        return;
      }
    }
    std::ignore = log_.try_push_back(c);
  }
  /** @brief What is left of it without the first @p skip letters. */
  [[nodiscard]] static change without(change c, std::uint64_t skip) noexcept {
    if (skip == 0) {
      return c;
    }
    c.first += skip;
    c.count -= skip;
    if (c.kind == change_kind::erase) {
      c.target += skip;
    } else {
      c.letters += static_cast<std::size_t>(skip);
      c.kind = change_kind::after;
      c.target_device = c.device;
      c.target = c.first - 1U;
    }
    return c;
  }
  /** @brief How many of its letters @p known has. */
  [[nodiscard]] std::uint64_t known_part(const crdt_text_version &known, const change &c) const noexcept {
    const std::uint64_t number = devices_[c.device].number;
    const std::uint64_t n = (c.kind == change_kind::erase ? known.erased : known.inserted).count(number);
    return n <= c.first ? 0 : std::min(n - c.first, c.count);
  }
  void write(detail::crdt_writer &w, const change &c) const noexcept {
    w.number(std::uint64_t{c.device.value()} << 2U | static_cast<std::uint8_t>(c.kind));
    w.number(c.count);
    if (c.kind != change_kind::first) {
      w.number(c.target_device.value());
      w.number(c.target);
    }
    if (c.kind != change_kind::erase) {
      w.bytes(span<const char>(letters_).subspan(c.letters, static_cast<std::size_t>(c.count)).as_bytes());
    }
  }
  [[nodiscard]] static result<void> read_senders(detail::crdt_reader &in, vector<sender> &out) noexcept {
    in.expect(static_cast<std::uint8_t>(detail::crdt_kind::text));
    const std::size_t n = in.amount(3);
    RELOCO_RETURN_IF_ERROR(out.try_reserve(n));
    for (std::size_t i = 0; i < n; ++i) {
      sender s;
      s.number = in.number();
      s.inserted = in.number();
      s.erased = in.number();
      if (!in.good()) {
        break;
      }
      std::ignore = out.try_push_back(s);
    }
    return {};
  }
  /** @brief Whether no number is there twice. It puts them in order. */
  [[nodiscard]] static bool has_each_once(vector<sender> &senders) noexcept {
    std::sort(senders.begin(), senders.end(),
              [](const sender &a, const sender &b) noexcept { return a.number < b.number; });
    return std::adjacent_find(senders.begin(), senders.end(), [](const sender &a, const sender &b) noexcept {
             return a.number == b.number;
           }) == senders.end();
  }
  /** @brief Reads a change that comes after those that @p senders have by now, and only refers to what they have. */
  [[nodiscard]] static incoming read(detail::crdt_reader &in, vector<sender> &senders) noexcept {
    incoming i;
    change &c = i.what;
    const std::uint64_t code = in.number();
    c.kind = static_cast<change_kind>(code & 3U);
    c.count = in.number();
    if (code >> 2U >= senders.size() || c.count == 0) {
      in.refuse();
      return i;
    }
    i.from = static_cast<std::size_t>(code >> 2U);
    const bool erases = c.kind == change_kind::erase;
    if (c.kind != change_kind::first) {
      const std::uint64_t d = in.number();
      c.target = in.number();
      const std::uint64_t there = d < senders.size() ? senders[static_cast<std::size_t>(d)].inserted : 0;
      if (c.target >= there || (erases && c.count > there - c.target)) {
        in.refuse();
        return i;
      }
      i.target = static_cast<std::size_t>(d);
    }
    if (!erases) {
      i.text = string_view::from_bytes(
          in.bytes(static_cast<std::size_t>(std::min<std::uint64_t>(c.count, ~std::size_t{0}))));
    }
    sender &from = senders[i.from];
    std::uint64_t &count = erases ? from.erased : from.inserted;
    if (c.count > ~std::uint64_t{0} - count) {
      in.refuse();
      return i;
    }
    c.first = count;
    count += c.count;
    return i;
  }
  /** @brief Reads all changes, and counts them by what @p senders then have. */
  [[nodiscard]] static amounts look_at(detail::crdt_reader &in, vector<sender> &senders) noexcept {
    amounts all;
    all.changes = in.amount(3);
    for (std::size_t n = all.changes; n != 0 && in.good(); --n) {
      const incoming i = read(in, senders);
      all.letters += i.text.size(); // all are in the message
    }
    return all;
  }

  vector<char> letters_; // all that there ever were, as they came
  index_vector<run_id, run> runs_;
  vector<change> log_;
  index_vector<device_id, device> devices_; // as they came; their places never change
  vector<device_id> order_;                 // the same by their numbers
  std::uint64_t replica_;
  run_id root_{};    // of the tree by places
  run_id numbers_{}; // and of that by numbers
  run_id top_{};     // the first child of the beginning
  std::uint32_t random_{0x9E3779B9U};
};

} // namespace reloco
