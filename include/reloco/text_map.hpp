// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file text_map.hpp
 * @brief `text_map<T>`: values for text keys, in the order of their bytes, found by what they begin with (a radix tree,
 * or trie). For commands and their completion, paths, topics, routes of URLs, and dictionaries.
 *
 * @code
 * reloco::text_map<handler> commands(alloc);
 * (void)commands.try_insert("show interfaces", a);
 * (void)commands.try_insert("show version", b);
 *
 * for (const auto e : commands.with_prefix("show ")) print(e.key);         // in order
 * commands.completion("sh");                                              // "show ": what all of these begin with
 * if (auto e = commands.longest_prefix(line)) run(e->value, line.substr(e->key.size()));
 * @endcode
 *
 * - To find a key looks at no more than two places for each of its bytes, however many keys there are, and only at
 * those where keys differ; then it compares the key once. There is no hash, so nobody can choose keys that are slow.
 * - Keys may be any bytes, also 0 (`string_view::from_bytes`). One that is the beginning of another comes before it.
 * - Each key is kept as a string of its own, so views of it and references to values are good until that key is
 *   removed or, for short keys and values, until the map changes; the borrow rules go by the latter.
 * - Nothing recurses. If memory runs out, the map is as it was; removing needs none.
 *
 * For prefixes of addresses, counted in bits, see `prefix_table.hpp`; for keys that are numbers `radix_map.hpp`; and if
 * no order and no prefixes are needed, `flat_hash_map.hpp` is faster.
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "construction_helpers.hpp"
#include "default_allocator.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "optional_ref.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"
#include "typed_index.hpp"

#include <cstddef>
#include <cstdint>
#include <tuple>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief A key of a `text_map`, and its value. */
template <typename T> struct RELOCO_POINTER text_map_entry {
  string_view key;
  const T &value;
};

namespace detail {

using text_leaf_id = typed_index<struct text_leaf_tag>;
using text_slot_id = typed_index<struct text_slot_tag>;

/** @brief A key and its value, in a list of all of them in order. Without a value it is free. */
template <typename T> struct text_leaf {
  string key;
  optional<T> value;
  text_leaf_id next{};
  text_leaf_id previous{};
};

/** @brief A place in the tree: a leaf, or where keys differ. What comes below stands in a row, in order. */
struct text_slot {
  std::uint32_t at{0};    ///< Which half of a byte tells them apart: 0 is the high one of the first byte.
  std::uint32_t kinds{0}; ///< A bit for each of the 17 that there are: the end of a key, and 16 values. 0: a leaf.
  std::uint32_t room{0};  ///< For so many there is room below.
  std::uint32_t to{0};    ///< The leaf, or the first place below.

  [[nodiscard]] bool is_leaf() const noexcept { return kinds == 0; }
};

/** @brief Which way @p key goes at a place: 0 if it has ended, else 1 more than the half of the byte. */
[[nodiscard]] inline unsigned text_way(string_view key, std::size_t at) noexcept {
  if (at / 2U >= key.size()) {
    return 0;
  }
  const unsigned byte = static_cast<unsigned char>(key[at / 2U]);
  return 1U + (at % 2U == 0 ? byte >> 4U : byte & 15U);
}
[[nodiscard]] inline std::size_t text_common(string_view a, string_view b) noexcept {
  const std::size_t most = a.size() < b.size() ? a.size() : b.size();
  std::size_t n = 0;
  while (n < most && a[n] == b[n]) {
    ++n;
  }
  return n;
}
/** @brief The first place where the two go different ways; nothing if they are the same. */
[[nodiscard]] inline optional<std::size_t> text_difference(string_view a, string_view b) noexcept {
  const std::size_t n = text_common(a, b);
  if (n == a.size() && n == b.size()) {
    return nullopt;
  }
  return 2 * n + (text_way(a, 2 * n) == text_way(b, 2 * n) ? 1U : 0U);
}

} // namespace detail

/** @brief Entries of a `text_map` that follow one another. */
template <typename T> class RELOCO_POINTER text_map_range {
  using leaf = detail::text_leaf<T>;

public:
  class RELOCO_POINTER iterator {
  public:
    using value_type = text_map_entry<T>;
    using difference_type = std::ptrdiff_t;

    iterator(span<const leaf> leaves RELOCO_LIFETIMEBOUND, detail::text_leaf_id at) noexcept
        : leaves_(leaves), at_(at) {}
    [[nodiscard]] text_map_entry<T> operator*() const noexcept {
      const leaf &l = leaves_[at_.value()];
      return {l.key.view(), *l.value};
    }
    iterator &operator++() noexcept {
      at_ = leaves_[at_.value()].next;
      return *this;
    }
    [[nodiscard]] bool operator==(const iterator &o) const noexcept { return at_ == o.at_; }
    [[nodiscard]] bool operator!=(const iterator &o) const noexcept { return !(*this == o); }

  private:
    span<const leaf> leaves_;
    detail::text_leaf_id at_;
  };

  text_map_range(span<const leaf> leaves RELOCO_LIFETIMEBOUND, detail::text_leaf_id first,
                 detail::text_leaf_id end) noexcept
      : leaves_(leaves), first_(first), end_(end) {}
  [[nodiscard]] iterator begin() const noexcept { return {leaves_, first_}; }
  [[nodiscard]] iterator end() const noexcept { return {leaves_, end_}; }
  [[nodiscard]] bool empty() const noexcept { return first_ == end_; }

private:
  span<const leaf> leaves_;
  detail::text_leaf_id first_;
  detail::text_leaf_id end_;
};

/** @brief An ordered map from text to values; see the file comment. */
template <typename T> class RELOCO_OWNER text_map {
  using leaf = detail::text_leaf<T>;
  using slot = detail::text_slot;
  using leaf_id = detail::text_leaf_id;
  using slot_id = detail::text_slot_id;

public:
  using entry = text_map_entry<T>;
  using range = text_map_range<T>;
  using iterator = typename range::iterator;
  /** @brief The longest key, in bytes. */
  static constexpr std::size_t max_key_size = std::size_t{1} << 30U;

  text_map() noexcept : text_map(default_allocator()) {}
  /** @brief With memory from @p alloc. */
  explicit text_map(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : alloc_(alloc), leaves_(alloc), slots_(alloc) {}
  text_map(text_map &&o) noexcept
      : alloc_(o.alloc_), leaves_(std::move(o.leaves_)), slots_(std::move(o.slots_)),
        state_(std::exchange(o.state_, {})) {}
  text_map &operator=(text_map &&o) noexcept {
    if (this != &o) {
      alloc_ = o.alloc_;
      leaves_ = std::move(o.leaves_);
      slots_ = std::move(o.slots_);
      state_ = std::exchange(o.state_, {});
    }
    return *this;
  }
  text_map(const text_map &) = delete;
  text_map &operator=(const text_map &) = delete;
  ~text_map() = default;

  [[nodiscard]] std::size_t size() const noexcept { return state_.size; }
  [[nodiscard]] bool empty() const noexcept { return state_.size == 0; }
  RELOCO_REINITIALIZES void clear() noexcept {
    leaves_.clear();
    slots_.clear();
    state_ = {};
  }
  /** @brief The same keys and values, with memory from the same allocator. */
  [[nodiscard]] result<text_map> try_clone() const noexcept {
    text_map copy(alloc_);
    for (const entry e : *this) {
      auto value = construction_helpers::try_clone(alloc_, e.value);
      if (!value) {
        return reloco::unexpected(value.error());
      }
      RELOCO_RETURN_IF_ERROR(copy.try_insert(e.key, std::move(*value)));
    }
    return copy;
  }

  // ---- finding ----

  [[nodiscard]] optional<const T &> find(string_view key) const noexcept RELOCO_LIFETIMEBOUND {
    const leaf_id i = leaf_of(key);
    if (i.is_none()) {
      return nullopt;
    }
    return *leaves_[i].value;
  }
  [[nodiscard]] optional<T &> find_mut(string_view key) noexcept RELOCO_LIFETIMEBOUND {
    const leaf_id i = leaf_of(key);
    if (i.is_none()) {
      return nullopt;
    }
    return *leaves_[i].value;
  }
  [[nodiscard]] bool contains(string_view key) const noexcept { return !leaf_of(key).is_none(); }

  /** @brief The longest key that @p text begins with. */
  [[nodiscard]] optional<entry> longest_prefix(string_view text) const noexcept RELOCO_LIFETIMEBOUND {
    leaf_id best{};
    walk_prefixes(text, [&best](leaf_id i) noexcept { best = i; });
    if (best.is_none()) {
      return nullopt;
    }
    return entry_of(best);
  }
  /** @brief Calls @p f with the entry of every key that @p text begins with, the shortest first. */
  template <typename F> void for_each_prefix(string_view text, F f) const noexcept {
    static_assert(std::is_nothrow_invocable_v<F &, const entry &>, "text_map: f must be noexcept");
    walk_prefixes(text, [this, &f](leaf_id i) noexcept { f(entry_of(i)); });
  }

  // ---- in order ----

  [[nodiscard]] iterator begin() const noexcept RELOCO_LIFETIMEBOUND { return all().begin(); }
  [[nodiscard]] iterator end() const noexcept RELOCO_LIFETIMEBOUND { return all().end(); }
  [[nodiscard]] optional<entry> first() const noexcept RELOCO_LIFETIMEBOUND { return entry_if(state_.first); }
  [[nodiscard]] optional<entry> last() const noexcept RELOCO_LIFETIMEBOUND { return entry_if(state_.last); }
  /** @brief All keys that begin with @p prefix. */
  [[nodiscard]] range with_prefix(string_view prefix) const noexcept RELOCO_LIFETIMEBOUND {
    const ends e = ends_of(prefix);
    return {leaves_.as_span(), e.first, e.last.is_none() ? leaf_id{} : leaves_[e.last].next};
  }
  /** @brief All keys that are not less than @p key. */
  [[nodiscard]] range from(string_view key) const noexcept RELOCO_LIFETIMEBOUND {
    return {leaves_.as_span(), seek(key).next, leaf_id{}};
  }
  /** @brief All keys that are not less than @p key, and less than @p end. */
  [[nodiscard]] range between(string_view key, string_view end) const noexcept RELOCO_LIFETIMEBOUND {
    if (!(key < end)) {
      return {leaves_.as_span(), leaf_id{}, leaf_id{}};
    }
    return {leaves_.as_span(), seek(key).next, seek(end).next};
  }
  /** @brief What all keys begin with that begin with @p prefix: as far as a program can complete it. Nothing if there
   * is no such key. */
  [[nodiscard]] optional<string_view> completion(string_view prefix) const noexcept RELOCO_LIFETIMEBOUND {
    const ends e = ends_of(prefix);
    if (e.first.is_none()) {
      return nullopt;
    }
    const string_view key = leaves_[e.first].key.view();
    return key.substr(0, detail::text_common(key, leaves_[e.last].key.view()));
  }
  /** @brief Calls @p f with each key and its value, which it may change. */
  template <typename F> void for_each_mut(F f) noexcept {
    static_assert(std::is_nothrow_invocable_v<F &, string_view, T &>, "text_map: f must be noexcept");
    for (leaf_id i = state_.first; !i.is_none(); i = leaves_[i].next) {
      leaf &l = leaves_[i];
      f(l.key.view(), *l.value);
    }
  }

  // ---- changing ----

  /** @brief Adds a key. `already_exists` if it is there, `invalid_argument` if it is longer than `max_key_size`,
   * `allocation_failed`, or `capacity_exceeded` after some 4 billion. */
  [[nodiscard]] result<void> try_insert(string_view key, T value) noexcept {
    const place p = seek(key);
    if (p.exact) {
      return reloco::unexpected(error::already_exists);
    }
    return add(key, std::move(value), p);
  }
  /** @brief The same, but replaces the value if the key is there. */
  [[nodiscard]] result<void> try_assign(string_view key, T value) noexcept {
    const place p = seek(key);
    if (p.exact) {
      leaves_[p.next].value.emplace(std::move(value));
      return {};
    }
    return add(key, std::move(value), p);
  }
  /** @brief Removes a key; whether it was there. */
  bool erase(string_view key) noexcept { return take(key).has_value(); }
  /** @brief Removes a key and gives its value. */
  [[nodiscard]] optional<T> take(string_view key) noexcept {
    const leaf_id i = leaf_of(key);
    return i.is_none() ? optional<T>() : remove(i);
  }
  /** @brief Removes all for which @p f says so, given the key and the value; how many there were. */
  template <typename F> std::size_t erase_if(F f) noexcept {
    static_assert(std::is_nothrow_invocable_r_v<bool, F &, string_view, const T &>, "text_map: f must be noexcept");
    std::size_t n = 0;
    for (leaf_id i = state_.first; !i.is_none();) {
      const leaf_id next = leaves_[i].next;
      if (f(leaves_[i].key.view(), std::as_const(*leaves_[i].value))) {
        std::ignore = remove(i);
        ++n;
      }
      i = next;
    }
    return n;
  }
  /** @brief Removes all keys that begin with @p prefix; how many there were. */
  std::size_t erase_prefix(string_view prefix) noexcept {
    if (prefix.empty()) {
      const std::size_t all = size();
      clear();
      return all;
    }
    std::size_t n = 0;
    for (ends e = ends_of(prefix); !e.first.is_none(); e = ends_of(prefix)) {
      (void)remove(e.first);
      ++n;
    }
    return n;
  }

private:
  static constexpr slot_id root{0};

  /** @brief Where a key is, or where it would be. */
  struct place {
    bool exact{false};
    leaf_id next{};         // the key, or the one after it
    std::size_t differs{0}; // where it parts from those that are most like it
  };
  struct ends {
    leaf_id first{};
    leaf_id last{};
  };
  struct state {
    std::size_t size{0};
    leaf_id first{};
    leaf_id last{};
    leaf_id free_leaf{};
    array<slot_id, 4> free_rows{}; // of 2, 4, 8 and 17
  };

  [[nodiscard]] range all() const noexcept RELOCO_LIFETIMEBOUND { return {leaves_.as_span(), state_.first, leaf_id{}}; }
  [[nodiscard]] entry entry_of(leaf_id i) const noexcept RELOCO_LIFETIMEBOUND {
    const leaf &l = leaves_[i];
    return {l.key.view(), *l.value};
  }
  [[nodiscard]] optional<entry> entry_if(leaf_id i) const noexcept RELOCO_LIFETIMEBOUND {
    if (i.is_none()) {
      return nullopt;
    }
    return entry_of(i);
  }

  // ---- the tree ----

  /** @brief The place below @p s that comes after @p n others. */
  [[nodiscard]] static slot_id nth(const slot &s, std::size_t n) noexcept {
    return slot_id(static_cast<std::uint32_t>(s.to + n));
  }
  /** @brief How many ways of @p s come before @p way. */
  [[nodiscard]] static unsigned rank(const slot &s, unsigned way) noexcept {
    return count_ones(s.kinds & ((std::uint32_t{1} << way) - 1U));
  }
  [[nodiscard]] static optional<slot_id> below_of(const slot &s, unsigned way) noexcept {
    if ((s.kinds >> way & 1U) == 0) {
      return nullopt;
    }
    return nth(s, rank(s, way));
  }
  [[nodiscard]] leaf_id first_below(slot_id s) const noexcept {
    while (!slots_[s].is_leaf()) {
      s = nth(slots_[s], 0);
    }
    return leaf_id(slots_[s].to);
  }
  [[nodiscard]] leaf_id last_below(slot_id s) const noexcept {
    while (!slots_[s].is_leaf()) {
      s = nth(slots_[s], count_ones(slots_[s].kinds) - 1U);
    }
    return leaf_id(slots_[s].to);
  }
  /** @brief One of the keys that have most in common with @p key; there must be keys. */
  [[nodiscard]] leaf_id similar(string_view key) const noexcept {
    slot_id s = root;
    while (!slots_[s].is_leaf()) {
      const slot &b = slots_[s];
      s = below_of(b, detail::text_way(key, b.at)).value_or(nth(b, 0));
    }
    return leaf_id(slots_[s].to);
  }
  /** @brief The place below which are all keys that go the same ways as @p key before @p at. There must be some. */
  [[nodiscard]] slot_id top_of(string_view key, std::size_t at) const noexcept {
    slot_id s = root;
    while (!slots_[s].is_leaf() && slots_[s].at < at) {
      const slot &b = slots_[s];
      s = below_of(b, detail::text_way(key, b.at)).value_or(nth(b, 0));
    }
    return s;
  }
  [[nodiscard]] leaf_id leaf_of(string_view key) const noexcept {
    if (empty()) {
      return leaf_id{};
    }
    slot_id s = root;
    while (!slots_[s].is_leaf()) {
      const optional<slot_id> below = below_of(slots_[s], detail::text_way(key, slots_[s].at));
      if (!below) {
        return leaf_id{};
      }
      s = *below;
    }
    const leaf_id i(slots_[s].to);
    return leaves_[i].key.view() == key ? i : leaf_id{};
  }
  [[nodiscard]] ends ends_of(string_view prefix) const noexcept {
    if (empty() || !leaves_[similar(prefix)].key.view().starts_with(prefix)) {
      return {};
    }
    const slot_id top = top_of(prefix, 2 * prefix.size());
    return {first_below(top), last_below(top)};
  }
  [[nodiscard]] place seek(string_view key) const noexcept {
    if (empty()) {
      return {};
    }
    const leaf_id like = similar(key);
    const optional<std::size_t> differs = detail::text_difference(leaves_[like].key.view(), key);
    if (!differs) {
      return {true, like, 0};
    }
    const slot_id top = top_of(key, *differs);
    const unsigned way = detail::text_way(key, *differs);
    const slot &s = slots_[top];
    if (!s.is_leaf() && s.at == *differs) { // one more way
      if (const unsigned before = rank(s, way); before < count_ones(s.kinds)) {
        return {false, first_below(nth(s, before)), *differs};
      }
    } else if (way < detail::text_way(leaves_[like].key.view(), *differs)) {
      return {false, first_below(top), *differs};
    }
    return {false, leaves_[last_below(top)].next, *differs};
  }
  /** @brief Calls @p f with the keys that @p text begins with. */
  template <typename F> void walk_prefixes(string_view text, F f) const noexcept {
    if (empty()) {
      return;
    }
    // What is on the way is only known to fit after a whole key was compared.
    const std::size_t common = detail::text_common(leaves_[similar(text)].key.view(), text);
    slot_id s = root;
    while (!slots_[s].is_leaf() && (std::size_t{slots_[s].at} + 1U) / 2U <= common) {
      const slot &b = slots_[s];
      if (const optional<slot_id> ended = below_of(b, 0)) {
        f(leaf_id(slots_[*ended].to));
      }
      const unsigned way = detail::text_way(text, b.at);
      const optional<slot_id> below = below_of(b, way);
      if (way == 0 || !below) {
        return;
      }
      s = *below;
    }
    if (const leaf_id i(slots_[s].to); slots_[s].is_leaf() && leaves_[i].key.size() <= common) {
      f(i);
    }
  }

  // ---- changing it ----

  /** @brief Which list of free rows has those for @p count, and how many fit into one. */
  struct row_kind {
    std::size_t list;
    std::uint32_t room;
  };
  [[nodiscard]] static row_kind row_for(std::size_t count) noexcept {
    return count <= 2 ? row_kind{0, 2} : count <= 4 ? row_kind{1, 4} : count <= 8 ? row_kind{2, 8} : row_kind{3, 17};
  }
  /** @brief A row with room for @p count. */
  [[nodiscard]] result<slot_id> take_row(std::size_t count) noexcept {
    const row_kind kind = row_for(count);
    slot_id &free = state_.free_rows[kind.list];
    if (!free.is_none()) {
      const slot_id row = free;
      free = slot_id(slots_[row].to);
      return row;
    }
    const slot_id row = slots_.next_id();
    const std::size_t before = slots_.size();
    for (std::uint32_t i = 0; i < kind.room; ++i) {
      if (auto r = slots_.try_push_back(slot{}); !r) {
        slots_.truncate(before);
        return r;
      }
    }
    return row;
  }
  void free_row(slot_id row, std::size_t room) noexcept {
    slot_id &free = state_.free_rows[row_for(room).list];
    slots_[row] = slot{0, 0, 0, free.raw()};
    free = row;
  }

  [[nodiscard]] RELOCO_NOINLINE result<void> add(string_view key, T &&value, const place &p) noexcept {
    if (key.size() > max_key_size) {
      return reloco::unexpected(error::invalid_argument);
    }
    auto copy = string::try_allocate(alloc_, key);
    if (!copy) {
      return reloco::unexpected(copy.error());
    }
    // All memory first.
    if (slots_.empty()) {
      if (auto r = slots_.try_push_back(slot{}); !r) {
        return reloco::unexpected(r.error());
      }
    }
    if (state_.free_leaf.is_none()) {
      auto fresh = leaves_.try_push_back(leaf{string(alloc_), nullopt, {}, {}});
      if (!fresh) {
        return reloco::unexpected(fresh.error());
      }
      state_.free_leaf = *fresh;
    }
    const leaf_id i = state_.free_leaf;
    if (empty()) {
      slots_[root] = slot{0, 0, 0, i.value()};
    } else {
      RELOCO_RETURN_IF_ERROR(add_way(key, i, p.differs));
    }
    leaf &l = leaves_[i];
    state_.free_leaf = l.next;
    l.key = std::move(*copy);
    l.value.emplace(std::move(value));
    link(i, p.next);
    ++state_.size;
    return {};
  }
  /** @brief Puts @p i into the list, before @p next or at the end. */
  void link(leaf_id i, leaf_id next) noexcept {
    const leaf_id previous = next.is_none() ? state_.last : leaves_[next].previous;
    leaves_[i].next = next;
    leaves_[i].previous = previous;
    (previous.is_none() ? state_.first : leaves_[previous].next) = i;
    (next.is_none() ? state_.last : leaves_[next].previous) = i;
  }
  /** @brief Makes a way to the leaf @p i for @p key, which parts from all others at @p at. */
  [[nodiscard]] result<void> add_way(string_view key, leaf_id i, std::size_t at) noexcept {
    const slot_id top = top_of(key, at);
    const unsigned way = detail::text_way(key, at);
    const slot fresh{0, 0, 0, i.value()};
    const slot now = slots_[top];
    if (now.is_leaf() || now.at != at) { // two ways: what was here, and the new one
      const unsigned other = detail::text_way(leaves_[first_below(top)].key.view(), at);
      const auto row = take_row(2);
      if (!row) {
        return reloco::unexpected(row.error());
      }
      const slot fork{static_cast<std::uint32_t>(at), std::uint32_t{1} << way | std::uint32_t{1} << other, 2,
                      row->value()};
      slots_[nth(fork, way < other ? 0 : 1)] = fresh;
      slots_[nth(fork, way < other ? 1 : 0)] = now;
      slots_[top] = fork;
      return {};
    }
    const std::size_t count = count_ones(now.kinds);
    const std::size_t before = rank(now, way);
    slot more = now;
    more.kinds |= std::uint32_t{1} << way;
    if (count == now.room) {
      const auto row = take_row(count + 1U);
      if (!row) {
        return reloco::unexpected(row.error());
      }
      more.to = row->value();
      more.room = row_for(count + 1U).room;
      for (std::size_t n = 0; n < before; ++n) {
        slots_[nth(more, n)] = slot(slots_[nth(now, n)]);
      }
    }
    for (std::size_t n = count; n > before; --n) {
      slots_[nth(more, n)] = slot(slots_[nth(now, n - 1U)]);
    }
    slots_[nth(more, before)] = fresh;
    slots_[top] = more;
    if (count == now.room) {
      free_row(slot_id(now.to), now.room);
    }
    return {};
  }
  [[nodiscard]] optional<T> remove(leaf_id i) noexcept {
    // The way to it, by its own key.
    slot_id above{};
    unsigned last_way = 0;
    for (slot_id s = root; !slots_[s].is_leaf();) {
      const slot &b = slots_[s];
      above = s;
      last_way = detail::text_way(leaves_[i].key.view(), b.at);
      s = nth(b, rank(b, last_way));
    }
    if (!above.is_none()) {
      remove_way(above, last_way);
    }
    leaf &l = leaves_[i];
    const leaf_id next = l.next;
    const leaf_id previous = l.previous;
    optional<T> value = l.value.take();
    l.key = string(alloc_);
    l.next = state_.free_leaf;
    l.previous = leaf_id{};
    state_.free_leaf = i;
    (previous.is_none() ? state_.first : leaves_[previous].next) = next;
    (next.is_none() ? state_.last : leaves_[next].previous) = previous;
    --state_.size;
    return value;
  }
  /** @brief Closes a way of @p s. If only one is left, that comes in its place. */
  void remove_way(slot_id s, unsigned way) noexcept {
    const slot now = slots_[s];
    const std::size_t count = count_ones(now.kinds);
    const std::size_t gone = rank(now, way);
    if (count == 2) {
      slots_[s] = slot(slots_[nth(now, 1U - gone)]);
      free_row(slot_id(now.to), now.room);
      return;
    }
    for (std::size_t n = gone; n + 1U < count; ++n) {
      slots_[nth(now, n)] = slot(slots_[nth(now, n + 1U)]);
    }
    slots_[s].kinds &= ~(std::uint32_t{1} << way);
  }

  allocator_ref alloc_;
  index_vector<leaf_id, leaf> leaves_;
  index_vector<slot_id, slot> slots_;
  state state_{};
};

} // namespace reloco
