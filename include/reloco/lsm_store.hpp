// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file lsm_store.hpp
 * @brief Keys and values in flash memory or in a file, made for many writes: a log-structured merge tree. New values go
 * to a log and to memory, and from there to sorted tables, which are merged later.
 *
 * @code
 * auto store = reloco::lsm_store<my_flash>::open(my_flash(...), reloco::lsm_settings{}, alloc);   // only reads
 * (void)store->put(key, value);
 * (void)store->remove(key);
 * auto value = store->find(key);                       // result<optional<span<const std::byte>>>, until the next call
 *
 * reloco::lsm_batch batch(alloc);                      // all of it, also after a loss of power; or nothing
 * (void)batch.put(a, x);
 * (void)batch.remove(b);
 * (void)store->write(batch);
 *
 * auto at = store->scan(from);                         // from there on, in order
 * for (;;) {
 *   auto entry = at->next();                           // result<optional<lsm_entry>>
 *   if (!entry || !entry->has_value()) break;
 * }
 * @endcode
 *
 * The memory is a driver as `flash_store.hpp` has it, with sectors that are erased before they are written again. It
 * may have `result<void> sync()`, too, after which all that was written survives a loss of power. For a file there is
 * `lsm_file` in `lsm_file.hpp`.
 *
 * - **Writing** is to the log, one piece after the other. When the memory is full it becomes a table, and then tables
 *   may have to be merged, so that one takes long: `maintain` does some of it when there is time.
 * - **Finding** something reads one block for each table that may have it, mostly only one; filters in memory say
 * which.
 * - **Sectors** are written in turn, so they wear alike, but for those with values that never change: these stay where
 *   they are. Each has one table or a part of a log.
 * - **Space:** some sectors stay free for merging (`reserve()`). `no_space` comes once it would need those even after
 *   all was merged; removing something still works then. Merging gets much work when the memory is nearly full, so
 *   leave a fifth of it.
 * - **Loss of power:** a `write` is there, or nothing of it. If `sync` is off, the last ones may be gone.
 * - If writing to the memory fails, nobody knows what is there. Then all fails with `state_not_recoverable` until the
 *   store is opened again, which finds each batch whole or not at all.
 * - Everything has a checksum. What is damaged fails with `bad_message`.
 *
 * It takes memory for twice `memory`, for a block and a key, and for what it keeps about each table: the filter with 10
 * bits for each key, and some bytes for each block. Keys have `max_key()` bytes at most, and with the value they have
 * to fit into a sector. Nothing is encrypted. For several threads put it into a `guarded_mutex`. For few writes, or if
 * reading has to be as fast as it can be, see `database.hpp`; for some settings, `flash_store.hpp`.
 */

#include "allocator.hpp"
#include "array.hpp"
#include "detail/lsm_format.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "vector.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <tuple>
#include <utility>

namespace reloco {

/** @brief How a store works. It may be another way each time that it is opened. */
struct lsm_settings {
  std::size_t memory{65536};    ///< So many bytes of changes are in memory before they become a table.
  std::size_t block_size{4096}; ///< What is read at once; 512 is good for small memories.
  std::uint32_t runs{4};        ///< So many times the memory is written before that is merged. More: fewer writes.
  std::uint32_t growth{8};      ///< How many times larger each level is than the one before.
  bool sync{true};              ///< Whether each write waits until it survives a loss of power.
};

/** @brief A key with its value. */
struct RELOCO_POINTER lsm_entry {
  span<const std::byte> key{};
  span<const std::byte> value{};
};

/** @brief Changes that are made together, in their order. Move-only. */
class RELOCO_OWNER lsm_batch {
public:
  explicit lsm_batch(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : bytes_(alloc) {}

  [[nodiscard]] result<void> put(span<const std::byte> key, span<const std::byte> value) noexcept {
    return add({key, value, false});
  }
  [[nodiscard]] result<void> remove(span<const std::byte> key) noexcept { return add({key, {}, true}); }
  [[nodiscard]] std::size_t size() const noexcept { return count_; }
  [[nodiscard]] bool empty() const noexcept { return count_ == 0; }
  void clear() noexcept {
    bytes_.clear();
    count_ = puts_ = longest_key_ = largest_ = 0;
  }

private:
  template <typename Flash> friend class lsm_store;

  [[nodiscard]] result<void> add(const detail::lsm_record &r) noexcept {
    if (r.key.size() > 0xFFFF || r.value.size() > detail::lsm_records::most / 2U ||
        bytes_.size() > detail::lsm_records::most) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const std::size_t size = detail::lsm_records::size(r);
    RELOCO_RETURN_IF_ERROR(detail::lsm_make_room(bytes_, size));
    detail::lsm_records::add(bytes_, r);
    ++count_;
    puts_ += r.is_removed ? 0U : 1U;
    longest_key_ = std::max(longest_key_, r.key.size());
    largest_ = std::max(largest_, 3U * r.key.size() + r.value.size());
    return {};
  }

  vector<std::byte> bytes_;
  std::size_t count_{0};
  std::size_t puts_{0};
  std::size_t longest_key_{0};
  std::size_t largest_{0}; // with its key twice more, as a table has it
};

template <typename Flash> class lsm_store;

/** @brief Goes through a store in the order of the keys. The store cannot be used meanwhile. */
template <typename Flash> class RELOCO_OWNER lsm_scan {
public:
  /** @brief The next one, which is good until the next call; none at the end. */
  [[nodiscard]] result<optional<lsm_entry>> next() noexcept RELOCO_LIFETIMEBOUND {
    for (;;) {
      const auto old = tables_.next(device_);
      if (!old) {
        return reloco::unexpected(old.error());
      }
      int order = 1;
      if (at_ < memory_.size()) {
        order = *old ? detail::lsm_compare(memory_.at(at_).key, (*old)->key) : -1;
      }
      if (order <= 0) { // what is in memory is newer
        if (order < 0) {
          tables_.keep();
        }
        const detail::lsm_record mine = memory_.at(at_);
        ++at_;
        if (!mine.is_removed) {
          return optional<lsm_entry>(lsm_entry{mine.key, mine.value});
        }
      } else if (!*old) {
        return optional<lsm_entry>();
      } else if (!(*old)->is_removed) {
        return optional<lsm_entry>(lsm_entry{(*old)->key, (*old)->value});
      }
    }
  }

private:
  friend class lsm_store<Flash>;
  lsm_scan(detail::lsm_device<Flash> &device RELOCO_LIFETIMEBOUND,
           const detail::lsm_memory &memory RELOCO_LIFETIMEBOUND, detail::lsm_merge tables, std::size_t at) noexcept
      : device_(device), memory_(memory), tables_(std::move(tables)), at_(at) {}

  detail::lsm_device<Flash> &device_;
  const detail::lsm_memory &memory_;
  detail::lsm_merge tables_;
  std::size_t at_;
};

/** @brief See the file comment. Move-only. */
template <typename Flash> class RELOCO_OWNER lsm_store {
  using record = detail::lsm_record;
  using table = detail::lsm_table;
  using device = detail::lsm_device<Flash>;

public:
  static constexpr std::size_t levels = 7;

  /** @brief Opens what is there, or an empty store if nothing is. `invalid_argument`: this memory cannot be used, or
   * the store was made with another geometry. */
  [[nodiscard]] static result<lsm_store> open(Flash flash, const lsm_settings &settings,
                                              allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    lsm_store s(std::move(flash), settings, alloc);
    RELOCO_RETURN_IF_ERROR(s.load());
    return s;
  }

  // ---- reading ----

  /** @brief The value of @p key, if it has one. */
  [[nodiscard]] result<optional<span<const std::byte>>> find(span<const std::byte> key) noexcept RELOCO_LIFETIMEBOUND {
    using value = optional<span<const std::byte>>;
    RELOCO_RETURN_IF_ERROR(usable());
    if (const auto r = memory_.find(key)) {
      return r->is_removed ? value() : value(r->value);
    }
    const std::uint64_t hash = xxh64(key);
    for (const vector<table> &level : levels_) {
      for (span<const table> rest(level); !rest.empty();) {
        const span<const table> run = first_run(rest);
        rest = rest.subspan(run.size());
        const std::size_t i = first_to(run, key);
        if (i == run.size() || detail::lsm_compare(run[i].first(), key) > 0 || !run[i].may_have(hash)) {
          continue;
        }
        RELOCO_RETURN_IF_ERROR(block_.load(device_, run[i], run[i].block_for(key)));
        RELOCO_ASSIGN_OR_RETURN(const optional<record> r, detail::lsm_find_in(block_.bytes(), key));
        if (r) {
          return r->is_removed ? value() : value(r->value);
        }
      }
    }
    return value();
  }
  /** @brief Copies as much of the value as @p out has room for, and gives its size; `not_found`. */
  [[nodiscard]] result<std::size_t> get(span<const std::byte> key, span<std::byte> out) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const optional<span<const std::byte>> v, find(key));
    if (!v) {
      return reloco::unexpected(error::not_found);
    }
    const std::size_t n = std::min(v->size(), out.size());
    out.first(n).copy_from(v->first(n));
    return v->size();
  }
  /** @brief All entries whose key is not before @p from. */
  [[nodiscard]] result<lsm_scan<Flash>> scan(span<const std::byte> from = {}) noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_RETURN_IF_ERROR(usable());
    detail::lsm_merge all(alloc_);
    for (const vector<table> &level : levels_) {
      for (span<const table> rest(level); !rest.empty();) {
        const span<const table> run = first_run(rest);
        rest = rest.subspan(run.size());
        RELOCO_RETURN_IF_ERROR(all.try_add(run));
      }
    }
    RELOCO_RETURN_IF_ERROR(all.seek(device_, from));
    return lsm_scan<Flash>(device_, memory_, std::move(all), memory_.place_of(from));
  }

  // ---- changing ----

  [[nodiscard]] result<void> put(span<const std::byte> key, span<const std::byte> value) noexcept {
    one_.clear();
    RELOCO_RETURN_IF_ERROR(one_.put(key, value));
    return write_one();
  }
  /** @brief Removes @p key, if it is there. */
  [[nodiscard]] result<void> remove(span<const std::byte> key) noexcept {
    one_.clear();
    RELOCO_RETURN_IF_ERROR(one_.remove(key));
    return write_one();
  }
  /** @brief Makes all changes of @p batch or none. `capacity_exceeded`: one is too large for a sector, or all are for
   * the memory. */
  [[nodiscard]] result<void> write(const lsm_batch &batch) noexcept { return write_all(batch); }
  /** @brief All that was written until now survives a loss of power; only needed if `settings.sync` is off. */
  [[nodiscard]] result<void> sync() noexcept {
    RELOCO_RETURN_IF_ERROR(usable());
    return device_.sync();
  }

  /** @brief Writes what is in memory to a table. It survives a loss of power then, also if `settings.sync` is off. */
  [[nodiscard]] result<void> flush() noexcept {
    RELOCO_RETURN_IF_ERROR(usable());
    return memory_.size() == 0 ? result<void>() : write_memory();
  }
  /** @brief Merges some tables, if that is due; whether it did. A write has to wait less if this is called until there
   * is nothing to do. */
  [[nodiscard]] result<bool> maintain() noexcept {
    RELOCO_RETURN_IF_ERROR(usable());
    const auto level = full_level();
    if (!level) {
      return false;
    }
    RELOCO_RETURN_IF_ERROR(merge_down(*level));
    return true;
  }
  /** @brief Merges everything, so that removed and replaced values take no more space. */
  [[nodiscard]] result<void> compact() noexcept {
    RELOCO_RETURN_IF_ERROR(flush());
    while (const auto level = upper_level()) {
      RELOCO_RETURN_IF_ERROR(merge_down(*level));
    }
    return {};
  }

  // ---- about it ----

  [[nodiscard]] std::size_t tables(std::size_t level) const noexcept { return levels_[level].size(); }
  [[nodiscard]] std::size_t free_sectors() const noexcept { return device_.free(); }
  /** @brief So many sectors stay free for merging. */
  [[nodiscard]] std::size_t reserve() const noexcept { return tables_of_memory() + settings_.growth + 6U; }
  [[nodiscard]] std::size_t max_key() const noexcept {
    return std::min<std::size_t>(1024, device_.shape().sector_size / 16U);
  }
  /** @brief The longest value for a key of @p key bytes. */
  [[nodiscard]] std::size_t max_value(std::size_t key) const noexcept {
    return device_.shape().sector_size - detail::lsm_builder::size_alone(key, 0, device_.body());
  }
  [[nodiscard]] Flash into_flash() && noexcept { return std::move(device_).into_flash(); }

private:
  lsm_store(Flash flash, const lsm_settings &settings, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : device_(std::move(flash), alloc), memory_(alloc), log_(detail::lsm_kind::log, alloc),
        list_(detail::lsm_kind::list, alloc),
        levels_{vector<table>(alloc), vector<table>(alloc), vector<table>(alloc), vector<table>(alloc),
                vector<table>(alloc), vector<table>(alloc), vector<table>(alloc)},
        old_logs_(alloc), old_list_(alloc), one_(alloc), edit_(alloc), block_(alloc), alloc_(alloc),
        settings_(settings) {}

  [[nodiscard]] result<void> usable() const noexcept {
    return device_.is_broken() ? result<void>(reloco::unexpected(error::state_not_recoverable)) : result<void>();
  }

  // ---- where tables are ----

  /** @brief In the first level those that were written together; they come from the newest to the oldest. */
  [[nodiscard]] static span<const table> first_run(span<const table> tables RELOCO_LIFETIMEBOUND) noexcept {
    std::size_t n = 1;
    while (n < tables.size() && tables[n].where().run == tables[0].where().run) {
      ++n;
    }
    return tables.first(n);
  }
  /** @brief The first of @p run that does not end before @p key. */
  [[nodiscard]] static std::size_t first_to(span<const table> run, span<const std::byte> key) noexcept {
    const auto at = std::lower_bound(run.begin(), run.end(), key, [](const table &t, span<const std::byte> k) noexcept {
      return detail::lsm_compare(t.last(), k) < 0;
    });
    return static_cast<std::size_t>(at - run.begin());
  }
  struct part {
    std::size_t begin{0};
    std::size_t end{0};
    [[nodiscard]] std::size_t size() const noexcept { return end - begin; }
  };
  /** @brief Those of a level, but not the first one, that have keys from @p first to @p last. */
  [[nodiscard]] part overlap(std::size_t level, span<const std::byte> first,
                             span<const std::byte> last) const noexcept {
    const span<const table> all(levels_[level]);
    part p;
    p.begin = first_to(all, first);
    p.end = p.begin;
    while (p.end < all.size() && detail::lsm_compare(all[p.end].first(), last) <= 0) {
      ++p.end;
    }
    return p;
  }
  /** @brief Whether a level from @p level on may have @p key. */
  [[nodiscard]] bool is_below(std::size_t level, span<const std::byte> key) const noexcept {
    for (; level < levels; ++level) {
      if (overlap(level, key, key).size() != 0) {
        return true;
      }
    }
    return false;
  }
  [[nodiscard]] std::size_t runs() const noexcept {
    std::size_t n = 0;
    for (span<const table> rest(levels_[0]); !rest.empty(); ++n) {
      rest = rest.subspan(first_run(rest).size());
    }
    return n;
  }

  // ---- space ----

  /** @brief How many tables the memory becomes, mostly. */
  [[nodiscard]] std::size_t tables_of_memory() const noexcept {
    return settings_.memory / device_.shape().sector_size + 2U;
  }
  /** @brief A level that has more than it should. */
  [[nodiscard]] optional<std::size_t> full_level() const noexcept {
    if (runs() > settings_.runs) {
      return std::size_t{0};
    }
    std::size_t most = saturating_product(tables_of_memory(), std::size_t{settings_.runs});
    for (std::size_t i = 1; i + 1U < levels; ++i) {
      if (levels_[i].size() > most) {
        return i;
      }
      most = saturating_product(most, std::size_t{settings_.growth});
    }
    return nullopt;
  }
  /** @brief The first level with tables, if there are older ones to merge them with. */
  [[nodiscard]] optional<std::size_t> upper_level() const noexcept {
    for (std::size_t i = 0; i + 1U < levels; ++i) {
      if (levels_[i].empty()) {
        continue;
      }
      if (i == 0) {
        return i;
      }
      for (std::size_t k = i + 1U; k < levels; ++k) {
        if (!levels_[k].empty()) {
          return i;
        }
      }
      break;
    }
    return nullopt;
  }

  // ---- writing ----

  [[nodiscard]] result<void> write_one() noexcept {
    lsm_batch b(alloc_);
    std::swap(b, one_);
    const auto r = write_all(b);
    std::swap(b, one_); // to use its memory again
    return r;
  }
  /** @brief How many sectors have to be free to write @p all, if @p spare are to be left. */
  [[nodiscard]] std::size_t space_for(detail::lsm_bytes all, std::size_t spare) const noexcept {
    const std::size_t n = log_.needs(device_.shape().sector_size, device_.body(), all);
    return n == 0 ? 0 : saturating_add(n, spare);
  }
  [[nodiscard]] result<void> write_all(const lsm_batch &batch) noexcept {
    RELOCO_RETURN_IF_ERROR(usable());
    const detail::lsm_bytes all(batch.bytes_);
    const std::size_t sector_size = device_.shape().sector_size;
    if (batch.empty()) {
      return {};
    }
    if (batch.longest_key_ > max_key() || all.size() > settings_.memory ||
        batch.largest_ > sector_size - detail::lsm_builder::size_alone(0, 0, device_.body())) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if (all.size() > settings_.memory - std::min(memory_.used(), settings_.memory) || has_old_logs_) {
      RELOCO_RETURN_IF_ERROR(make_memory_free());
    }
    // Removing may use some sectors more, so that there is a way out.
    const std::size_t spare = reserve() + (batch.puts_ == 0 ? 0 : tables_of_memory() + 2U);
    if (space_for(all, spare) > device_.free()) {
      RELOCO_RETURN_IF_ERROR(reclaim(saturating_add(spare, all.size() / (sector_size / 2U) + 2U)));
      if (space_for(all, spare) > device_.free()) {
        return reloco::unexpected(error::no_space);
      }
    }
    RELOCO_RETURN_IF_ERROR(begin_list());
    RELOCO_RETURN_IF_ERROR(memory_.try_reserve(all.size(), batch.count_));
    RELOCO_RETURN_IF_ERROR(log_.append(device_, all, settings_.sync));
    for (std::size_t at = 0; at < all.size();) {
      const record r = detail::lsm_records::at(all, at);
      at += detail::lsm_records::size(r);
      memory_.add(r);
    }
    return {};
  }
  [[nodiscard]] result<void> make_memory_free() noexcept {
    while (const auto level = full_level()) {
      const auto r = merge_down(*level);
      if (!r && r.error() == error::no_space) {
        break; // there may be room for the memory all the same
      }
      RELOCO_RETURN_IF_ERROR(r);
    }
    return write_memory();
  }
  /** @brief Merges until so many sectors are free, or nothing is left to merge. */
  [[nodiscard]] result<void> reclaim(std::size_t wanted) noexcept {
    if (memory_.size() != 0) {
      RELOCO_RETURN_IF_ERROR(write_memory());
    }
    while (device_.free() < wanted) {
      const auto level = upper_level();
      if (!level) {
        break;
      }
      RELOCO_RETURN_IF_ERROR(merge_down(*level));
    }
    return {};
  }

  /** @brief Makes tables of what is in memory. */
  [[nodiscard]] RELOCO_NOINLINE result<void> write_memory() noexcept {
    detail::lsm_builder to(block_size(), run_ + 1U, alloc_);
    const auto r = fill_from_memory(to);
    if (!r) {
      to.abandon(device_);
      return r;
    }
    // If nothing of it is in the two first levels, it can go to the second one: what comes in order is not merged.
    const record first = memory_.at(0);
    const record last = memory_.at(memory_.size() - 1U);
    std::size_t level = 1;
    for (const table &t : to.tables()) {
      level = t.removed() == 0 ? level : 0;
    }
    for (const table &t : levels_[0]) {
      const bool is_apart =
          detail::lsm_compare(t.last(), first.key) < 0 || detail::lsm_compare(t.first(), last.key) > 0;
      level = is_apart ? level : 0;
    }
    level = overlap(1, first.key, last.key).size() == 0 ? level : 0;
    if (auto done = replace(0, {}, {}, level, to, true); !done) {
      to.abandon(device_);
      return done;
    }
    ++run_;
    for (const std::uint32_t s : log_.sectors()) {
      device_.give_back(s);
    }
    for (const std::uint32_t s : old_logs_) {
      device_.give_back(s);
    }
    old_logs_.clear();
    has_old_logs_ = false;
    log_.close();
    memory_.clear();
    return {};
  }
  [[nodiscard]] result<void> fill_from_memory(detail::lsm_builder &to) noexcept {
    for (std::size_t i = 0; i < memory_.size(); ++i) {
      RELOCO_RETURN_IF_ERROR(to.add(device_, memory_.at(i)));
    }
    RELOCO_RETURN_IF_ERROR(to.finish(device_));
    return device_.sync();
  }
  [[nodiscard]] std::size_t block_size() const noexcept {
    return std::min(std::max<std::size_t>(settings_.block_size, 64), device_.shape().sector_size / 4U);
  }

  // ---- merging ----

  /** @brief Merges tables of @p level with those that they overlap in the next one. */
  [[nodiscard]] RELOCO_NOINLINE result<void> merge_down(std::size_t level) noexcept {
    const span<const table> from(levels_[level]);
    part mine;
    if (level == 0) {
      // All of it. If there is no room for that, one table of the oldest ones, as no other one is between that and the
      // next level.
      mine.end = from.size();
      if (!has_room_for(mine, overlap_of(0, mine))) {
        for (span<const table> rest = from; !rest.empty(); rest = rest.subspan(first_run(rest).size())) {
          mine.begin = from.size() - rest.size();
        }
        mine.end = mine.begin + 1U;
      }
    } else {
      // Each in turn, from where it went on the last time.
      mine.begin = turn_[level] < from.size() ? turn_[level] : 0;
      mine.end = mine.begin + 1U;
      turn_[level] = mine.begin; // as this one goes away
    }
    const part theirs = overlap_of(level, mine);
    if (theirs.size() == 0 && mine.size() == 1 && from[mine.begin].removed() == 0) {
      return move_down(level, mine.begin, theirs.begin);
    }
    if (!has_room_for(mine, theirs)) {
      return reloco::unexpected(error::no_space);
    }
    detail::lsm_builder to(block_size(), 0, alloc_);
    auto r = merge(level, mine, theirs, to);
    if (r) {
      r = replace(level, mine, theirs, level + 1U, to, false);
    }
    if (!r) {
      to.abandon(device_);
    }
    return r;
  }
  /** @brief What is merged takes no more sectors than before, or one; and there is the list. */
  [[nodiscard]] bool has_room_for(const part &mine, const part &theirs) const noexcept {
    return saturating_sum(mine.size(), theirs.size(), std::size_t{4}) <= device_.free();
  }
  [[nodiscard]] part overlap_of(std::size_t level, const part &mine) const noexcept {
    const span<const table> from = span<const table>(levels_[level]).subspan(mine.begin, mine.size());
    std::size_t first = 0;
    std::size_t last = 0;
    for (std::size_t i = 1; i < from.size(); ++i) {
      first = detail::lsm_compare(from[i].first(), from[first].first()) < 0 ? i : first;
      last = detail::lsm_compare(from[i].last(), from[last].last()) > 0 ? i : last;
    }
    return overlap(level + 1U, from[first].first(), from[last].last());
  }
  [[nodiscard]] result<void> merge(std::size_t level, const part &mine, const part &theirs,
                                   detail::lsm_builder &to) noexcept {
    detail::lsm_merge all(alloc_);
    for (span<const table> rest = span<const table>(levels_[level]).subspan(mine.begin, mine.size()); !rest.empty();) {
      const span<const table> run = first_run(rest);
      rest = rest.subspan(run.size());
      RELOCO_RETURN_IF_ERROR(all.try_add(run));
    }
    RELOCO_RETURN_IF_ERROR(all.try_add(span<const table>(levels_[level + 1U]).subspan(theirs.begin, theirs.size())));
    for (;;) {
      const auto r = all.next(device_);
      if (!r) {
        return reloco::unexpected(r.error());
      }
      if (!r->has_value()) {
        break;
      }
      const record &it = **r;
      // A note that something was removed is needed as long as an older value is below.
      if (!it.is_removed || is_below(level + 2U, it.key)) {
        RELOCO_RETURN_IF_ERROR(to.add(device_, it));
      }
    }
    RELOCO_RETURN_IF_ERROR(to.finish(device_));
    return device_.sync();
  }

  // ---- the list of tables ----

  enum class note : std::uint8_t { shape = 1, table = 2, gone = 3, logs = 4 };

  /** @brief Adds a note to the edit: its kind and numbers. */
  template <std::size_t N>
  [[nodiscard]] static result<void> add_note(vector<std::byte> &edit, note kind,
                                             const array<std::uint64_t, N> &numbers) noexcept {
    array<std::byte, 1 + N * 8> room{};
    room[0] = static_cast<std::byte>(kind);
    for (std::size_t i = 0; i < N; ++i) {
      detail::lsm_store32(room.as_span().subspan(1U + i * 8U, 4), static_cast<std::uint32_t>(numbers[i] & 0xFFFFFFFFU));
      detail::lsm_store32(room.as_span().subspan(5U + i * 8U, 4), static_cast<std::uint32_t>(numbers[i] >> 32U));
    }
    const record r{room.as_span(), {}, false};
    RELOCO_RETURN_IF_ERROR(detail::lsm_make_room(edit, detail::lsm_records::size(r)));
    detail::lsm_records::add(edit, r);
    return {};
  }
  [[nodiscard]] static result<void> note_table(vector<std::byte> &edit, std::size_t level, const table &t) noexcept {
    const detail::lsm_location &w = t.where();
    return add_note(
        edit, note::table,
        array<std::uint64_t, 6>{level, level == 0 ? w.run : 0, w.sector, w.stamp, w.about_at, w.about_size});
  }
  [[nodiscard]] result<void> note_all() noexcept {
    const flash_geometry &s = device_.shape();
    RELOCO_RETURN_IF_ERROR(add_note(edit_, note::shape, array<std::uint64_t, 2>{s.sector_size, s.sector_count}));
    RELOCO_RETURN_IF_ERROR(add_note(edit_, note::logs, array<std::uint64_t, 1>{first_log_}));
    for (std::size_t i = 0; i < levels; ++i) {
      for (const table &t : levels_[i]) {
        RELOCO_RETURN_IF_ERROR(note_table(edit_, i, t));
      }
    }
    return {};
  }
  /** @brief Begins an edit, to which notes are added: with all that there is, if the list is to begin again. */
  [[nodiscard]] result<void> begin_edit() noexcept {
    edit_.clear();
    begins_again_ = !list_.is_open() ||
                    list_.written() > saturating_add(list_start_ * 3U, std::uint64_t{device_.shape().sector_size / 2U});
    return begins_again_ ? note_all() : result<void>();
  }
  /** @brief Writes it. After that it counts. */
  [[nodiscard]] result<void> finish_edit() noexcept {
    if (!begins_again_) {
      return list_.append(device_, detail::lsm_bytes(edit_), true);
    }
    detail::lsm_log next(detail::lsm_kind::list, alloc_);
    RELOCO_RETURN_IF_ERROR(next.append(device_, detail::lsm_bytes(edit_), true));
    for (const std::uint32_t s : list_.sectors()) {
      device_.give_back(s);
    }
    for (const std::uint32_t s : old_list_) {
      device_.give_back(s);
    }
    old_list_.clear();
    std::swap(list_, next);
    list_start_ = list_.written();
    return {};
  }
  /** @brief Before anything else is written there is a list, which says what the memory is. */
  [[nodiscard]] result<void> begin_list() noexcept {
    if (list_.is_open()) {
      return {};
    }
    RELOCO_RETURN_IF_ERROR(begin_edit());
    return finish_edit();
  }

  /** @brief Puts new tables into @p level, and takes @p mine away from @p from and @p theirs from the level after it.
   */
  [[nodiscard]] RELOCO_NOINLINE result<void> replace(std::size_t from, const part &mine, const part &theirs,
                                                     std::size_t level, detail::lsm_builder &to,
                                                     bool logs_end) noexcept {
    vector<table> &news = to.tables();
    RELOCO_RETURN_IF_ERROR(levels_[level].try_reserve(saturating_sum(levels_[level].size(), news.size())));
    const std::uint64_t next_log = device_.stamp() + 1U;
    RELOCO_RETURN_IF_ERROR(begin_edit());
    for (std::size_t i = mine.begin; i < mine.end; ++i) {
      RELOCO_RETURN_IF_ERROR(note_gone(edit_, levels_[from][i]));
    }
    for (std::size_t i = theirs.begin; i < theirs.end; ++i) {
      RELOCO_RETURN_IF_ERROR(note_gone(edit_, levels_[from + 1U][i]));
    }
    for (const table &t : news) {
      RELOCO_RETURN_IF_ERROR(note_table(edit_, level, t));
    }
    if (logs_end) {
      RELOCO_RETURN_IF_ERROR(add_note(edit_, note::logs, array<std::uint64_t, 1>{next_log}));
    }
    RELOCO_RETURN_IF_ERROR(finish_edit());
    first_log_ = logs_end ? next_log : first_log_;
    drop(from, mine);
    drop(from + 1U, theirs);
    std::size_t at = 0; // the newest are the first ones in the first level, and there is an order in others
    if (level != 0 && !news.empty()) {
      at = first_to(span<const table>(levels_[level]), news[0].first());
    }
    for (std::size_t i = 0; i < news.size(); ++i) {
      if (level != 0) {
        news[i].leave_run();
      }
      put_in(levels_[level], at + i, news[i]);
    }
    news.clear();
    return {};
  }
  [[nodiscard]] static result<void> note_gone(vector<std::byte> &edit, const table &t) noexcept {
    return add_note(edit, note::gone, array<std::uint64_t, 1>{t.where().sector});
  }
  void drop(std::size_t level, const part &p) noexcept {
    for (std::size_t i = p.begin; i < p.end; ++i) {
      device_.give_back(levels_[level][i].where().sector);
    }
    if (p.size() != 0) {
      std::ignore = levels_[level].try_erase_range(p.begin, p.size());
    }
  }
  /** @brief A table that overlaps nothing goes to the next level as it is. */
  [[nodiscard]] result<void> move_down(std::size_t level, std::size_t i, std::size_t to) noexcept {
    RELOCO_RETURN_IF_ERROR(levels_[level + 1U].try_reserve(saturating_sum(levels_[level + 1U].size(), std::size_t{1})));
    RELOCO_RETURN_IF_ERROR(begin_edit());
    RELOCO_RETURN_IF_ERROR(note_gone(edit_, levels_[level][i]));
    RELOCO_RETURN_IF_ERROR(note_table(edit_, level + 1U, levels_[level][i]));
    RELOCO_RETURN_IF_ERROR(finish_edit());
    table t = no_table(alloc_);
    std::swap(t, levels_[level][i]);
    t.leave_run();
    put_in(levels_[level + 1U], to, t);
    return levels_[level].try_erase_at(i);
  }
  [[nodiscard]] static table no_table(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    return table(detail::lsm_location{}, vector<std::byte>(alloc));
  }
  /** @brief Takes @p t, and leaves nothing of it there. There is room. */
  static void put_in(vector<table> &level, std::size_t at, table &t) noexcept {
    std::ignore = level.try_insert_at(at, no_table(level.get_allocator()));
    std::swap(level[at], t);
  }

  // ---- opening ----

  struct found {
    detail::lsm_header header{};
    std::uint32_t sector{0};
  };
  /** @brief What the list says. */
  struct RELOCO_OWNER listed {
    explicit listed(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : tables(alloc) {}
    struct entry {
      detail::lsm_location where{};
      std::size_t level{0};
    };
    vector<entry> tables;
    std::uint64_t first_log{0};
  };

  [[nodiscard]] RELOCO_NOINLINE result<void> load() noexcept {
    const flash_geometry s = device_.shape();
    const std::size_t unit = s.program_size;
    if (unit == 0 || unit > 32 || (unit & (unit - 1U)) != 0 || s.sector_size < 512 ||
        s.sector_size > detail::lsm_records::most || s.sector_size % unit != 0 || s.sector_count > 0x7FFFFFFF ||
        settings_.memory < 256 || settings_.memory > detail::lsm_records::most || settings_.runs == 0 ||
        settings_.growth < 2 || settings_.growth > 1000 ||
        s.sector_count < saturating_add(reserve(), tables_of_memory() * 2U + 4U)) {
      return reloco::unexpected(error::invalid_argument);
    }
    RELOCO_RETURN_IF_ERROR(device_.prepare());
    vector<found> logs(alloc_);
    found newest;
    bool has_data = false;
    for (std::uint32_t i = 0; i < s.sector_count; ++i) {
      RELOCO_ASSIGN_OR_RETURN(const optional<detail::lsm_header> h, device_.header(i));
      if (!h) {
        continue;
      }
      if (h->stamp > newest.header.stamp) {
        newest = found{*h, i};
      }
      has_data = has_data || h->kind != detail::lsm_kind::list;
      if (h->kind != detail::lsm_kind::table) {
        RELOCO_RETURN_IF_ERROR(logs.try_push_back(found{*h, i}));
      }
    }
    device_.go_on_after(newest.header.stamp, newest.sector);
    std::sort(logs.begin(), logs.end(), [](const found &a, const found &b) noexcept {
      return a.header.generation != b.header.generation ? a.header.generation < b.header.generation
                                                        : a.header.index < b.header.index;
    });
    listed list(alloc_);
    RELOCO_RETURN_IF_ERROR(load_list(span<const found>(logs), has_data, list));
    RELOCO_RETURN_IF_ERROR(load_tables(list));
    return load_logs(span<const found>(logs));
  }
  /** @brief The sectors of the same generation as the one at @p i, as far as none is missing. */
  [[nodiscard]] result<void> sectors_of(span<const found> logs, std::size_t i,
                                        vector<detail::lsm_sector> &out) const noexcept {
    const detail::lsm_header &h = logs[i].header;
    out.clear();
    for (; i < logs.size() && logs[i].header.generation == h.generation && logs[i].header.kind == h.kind &&
           logs[i].header.index == out.size();
         ++i) {
      RELOCO_RETURN_IF_ERROR(out.try_push_back(detail::lsm_sector{logs[i].sector, logs[i].header.stamp}));
    }
    return {};
  }
  /** @brief Reads the newest list that is whole: the one before is as good, as nothing of what it needs goes away until
   * the newer one is there. */
  [[nodiscard]] result<void> load_list(span<const found> logs, bool has_data, listed &out) noexcept {
    vector<detail::lsm_sector> sectors(alloc_);
    for (std::size_t i = logs.size(); i-- != 0;) {
      if (logs[i].header.kind != detail::lsm_kind::list || logs[i].header.index != 0) {
        continue;
      }
      RELOCO_RETURN_IF_ERROR(sectors_of(logs, i, sectors));
      RELOCO_ASSIGN_OR_RETURN(const bool is_whole, read_list(span<const detail::lsm_sector>(sectors), out));
      if (!is_whole) {
        continue;
      }
      for (const detail::lsm_sector &s : sectors) {
        device_.use(s.number);
        RELOCO_RETURN_IF_ERROR(old_list_.try_push_back(s.number));
      }
      return {};
    }
    // Nothing was stored before the first one was whole.
    return !has_data ? result<void>() : result<void>(reloco::unexpected(error::bad_message));
  }
  /** @brief Whether it has a batch. */
  [[nodiscard]] result<bool> read_list(span<const detail::lsm_sector> sectors, listed &out) noexcept {
    listed now(alloc_);
    vector<std::byte> room(alloc_);
    const flash_geometry shape = device_.shape();
    bool is_whole = false;
    bool is_good = true;
    const auto r =
        detail::lsm_log::replay(device_, sectors, room, [&](const record &n, bool is_last) noexcept -> result<void> {
          RELOCO_ASSIGN_OR_RETURN(const bool good, read_note(n.key, shape, now));
          is_good = is_good && good;
          if (is_last) {
            is_whole = true;
            out.first_log = now.first_log;
            out.tables.clear();
            return out.tables.try_append(span<const typename listed::entry>(now.tables));
          }
          return {};
        });
    if (!r) {
      return reloco::unexpected(r.error());
    }
    if (!is_good) {
      return reloco::unexpected(error::bad_message);
    }
    return is_whole;
  }
  [[nodiscard]] static result<bool> read_note(span<const std::byte> n, const flash_geometry &s, listed &out) noexcept {
    array<std::uint64_t, 6> v{};
    if (n.empty() || (n.size() - 1U) % 8U != 0 || n.size() > 1U + 8U * v.size()) {
      return false;
    }
    for (std::size_t i = 0; i < (n.size() - 1U) / 8U; ++i) {
      v[i] = detail::lsm_load32(n, 1U + i * 8U) | std::uint64_t{detail::lsm_load32(n, 5U + i * 8U)} << 32U;
    }
    switch (static_cast<note>(n[0])) {
    case note::shape:
      if (v[0] != s.sector_size || v[1] != s.sector_count) {
        return reloco::unexpected(error::invalid_argument);
      }
      return true;
    case note::logs:
      out.first_log = v[0];
      return true;
    case note::gone: {
      std::size_t at = 0;
      while (at < out.tables.size() && out.tables[at].where.sector != v[0]) {
        ++at;
      }
      if (at == out.tables.size()) {
        return false;
      }
      RELOCO_RETURN_IF_ERROR(out.tables.try_erase_at(at));
      return true;
    }
    case note::table: {
      if (v[0] >= levels || v[1] > ~std::uint32_t{0} || v[2] >= s.sector_count || v[4] > s.sector_size ||
          v[5] > s.sector_size) {
        return false;
      }
      typename listed::entry e;
      e.level = static_cast<std::size_t>(v[0]);
      e.where.run = static_cast<std::uint32_t>(v[1]);
      e.where.sector = static_cast<std::uint32_t>(v[2]);
      e.where.stamp = v[3];
      e.where.about_at = static_cast<std::uint32_t>(v[4]);
      e.where.about_size = static_cast<std::uint32_t>(v[5]);
      RELOCO_RETURN_IF_ERROR(out.tables.try_push_back(e));
      return true;
    }
    }
    return false;
  }
  [[nodiscard]] result<void> load_tables(const listed &list) noexcept {
    first_log_ = list.first_log;
    for (const auto &e : list.tables) {
      if (device_.is_used(e.where.sector)) {
        return reloco::unexpected(error::bad_message);
      }
      device_.use(e.where.sector);
      run_ = std::max(run_, e.where.run);
      RELOCO_ASSIGN_OR_RETURN(table t, detail::lsm_load_table(device_, e.where, alloc_));
      RELOCO_RETURN_IF_ERROR(levels_[e.level].try_push_back(std::move(t)));
    }
    for (std::size_t i = 0; i < levels; ++i) {
      vector<table> &l = levels_[i];
      std::sort(l.begin(), l.end(), [](const table &a, const table &b) noexcept {
        return a.where().run != b.where().run ? a.where().run > b.where().run
                                              : detail::lsm_compare(a.first(), b.first()) < 0;
      });
      for (std::size_t k = 1; k < l.size(); ++k) {
        if (l[k].where().run == l[k - 1U].where().run && detail::lsm_compare(l[k - 1U].last(), l[k].first()) >= 0) {
          return reloco::unexpected(error::bad_message);
        }
      }
    }
    return {};
  }
  /** @brief Takes what the logs have that is in no table yet. */
  [[nodiscard]] result<void> load_logs(span<const found> logs) noexcept {
    vector<detail::lsm_sector> sectors(alloc_);
    vector<std::byte> batch(alloc_);
    vector<std::byte> room(alloc_);
    std::size_t generations = 0;
    for (std::size_t i = 0; i < logs.size(); ++i) {
      const detail::lsm_header &h = logs[i].header;
      if (h.kind != detail::lsm_kind::log || h.generation < first_log_ || h.index != 0) {
        continue;
      }
      ++generations;
      RELOCO_RETURN_IF_ERROR(sectors_of(logs, i, sectors));
      for (const detail::lsm_sector &s : sectors) {
        if (device_.is_used(s.number)) {
          return reloco::unexpected(error::bad_message);
        }
        device_.use(s.number);
        RELOCO_RETURN_IF_ERROR(old_logs_.try_push_back(s.number));
      }
      batch.clear();
      const auto r =
          detail::lsm_log::replay(device_, span<const detail::lsm_sector>(sectors), room,
                                  [&batch, &memory = memory_](const record &n, bool is_last) noexcept -> result<void> {
                                    RELOCO_RETURN_IF_ERROR(detail::lsm_make_room(batch, detail::lsm_records::size(n)));
                                    detail::lsm_records::add(batch, n);
                                    return is_last ? remember(batch, memory) : result<void>();
                                  });
      if (!r) {
        return reloco::unexpected(r.error());
      }
    }
    // Each time that it is opened begins another log. There must not be too many.
    has_old_logs_ = generations > 3 && memory_.size() != 0;
    return {};
  }
  [[nodiscard]] static result<void> remember(vector<std::byte> &batch, detail::lsm_memory &memory) noexcept {
    const detail::lsm_bytes all(batch);
    for (std::size_t at = 0; at < all.size();) {
      const record r = detail::lsm_records::at(all, at);
      at += detail::lsm_records::size(r);
      RELOCO_RETURN_IF_ERROR(memory.try_reserve(detail::lsm_records::size(r), 1));
      memory.add(r);
    }
    batch.clear();
    return {};
  }

  device device_;
  detail::lsm_memory memory_;
  detail::lsm_log log_;  // what is in memory
  detail::lsm_log list_; // which tables there are
  array<vector<table>, levels> levels_;
  vector<std::uint32_t> old_logs_; // of the time before it was opened
  vector<std::uint32_t> old_list_;
  lsm_batch one_;
  vector<std::byte> edit_;
  detail::lsm_block block_;
  allocator_ref alloc_;
  lsm_settings settings_;
  array<std::size_t, levels> turn_{};
  std::uint64_t first_log_{0}; // the first generation that is in no table
  std::uint64_t list_start_{0};
  std::uint32_t run_{0};
  bool has_old_logs_{false};
  bool begins_again_{false}; // the edit
};

} // namespace reloco
