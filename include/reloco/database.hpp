// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file database.hpp
 * @brief A small database with transactions, on a file or a block device: keys and values in order, in a B-tree with a
 * write-ahead log.
 *
 * @code
 * reloco::vector<std::byte> memory = ...;       // reloco::database_shape().memory_size(64) bytes: for 64 pages
 * auto db = reloco::database<my_disk>::open(my_disk(...), memory);   // not_found: nothing there, so create() one
 *
 * auto change = db->begin();
 * if (!change->put(key, value) || !change->remove(other)) return;    // gone with `change`
 * auto done = std::move(*change).commit();      // all of it, also after a loss of power; or nothing
 *
 * auto size = db->get(key, buffer);             // result<std::size_t>; not_found
 *
 * reloco::array<std::byte, 64> room;            // for the longest key
 * reloco::database_cursor at(room.as_span());   // from the first key on; or at.seek(key)
 * for (;;) {
 *   auto entry = db->next(at, buffer);          // result<optional<database_entry>>
 *   if (!entry || !entry->has_value()) break;
 * }
 * @endcode
 *
 * For a file there is `database_file` in `database_file.hpp`. Another device looks like this:
 *
 * @code
 * struct my_disk {
 *   std::uint64_t capacity() const noexcept;    // the bytes it has
 *   // Whole pages at a multiple of the page size; when opening, also the first 512 bytes. What was never written may
 *   // read as anything.
 *   reloco::result<void> read(std::uint64_t at, reloco::span<std::byte> out) noexcept;
 *   reloco::result<void> write(std::uint64_t at, reloco::span<const std::byte> data) noexcept;
 *   reloco::result<void> sync() noexcept;       // when it returns, what was written survives a loss of power
 * };
 * @endcode
 *
 * - Keys are bytes, in the order of their values, shorter ones first. A key has up to a quarter of a page, less 17
 * bytes; a value has any size. Long values are in pages of their own.
 * - A transaction is written to the log. When that is full, its pages are copied to their places, in `commit` or `put`,
 *   which then takes longer; `checkpoint` does it when there is time. A transaction that changes more pages than the
 *   log has fails with `capacity_exceeded`.
 * - The first transaction after `open` does that too.
 * - If `commit` fails while it waits for the device, nobody knows what is on it. Then everything fails with
 *   `state_not_recoverable`, until the database is opened again: that finds all of the transaction or nothing.
 * - Every page has a CRC. If one is damaged, what needs it fails with `bad_message`.
 * - Pages that become free are used again, but the file does not get smaller.
 * - Nothing is encrypted, and whoever can write to the device can change what is in the database.
 *
 * The database allocates nothing: the caller gives it the memory for pages (more is faster), the list of what is in the
 * log, and the device. One transaction at a time, and nothing else meanwhile. For several threads, put it into a
 * `guarded_mutex`. Only one database may use the device at a time; for a file see `file_lock`.
 */

#include "array.hpp"
#include "crc.hpp"
#include "detail/compat.hpp"
#include "detail/database_page.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco {

/** @brief What is chosen when a database is created. */
struct database_shape {
  std::uint32_t page_size{
      4096};                    ///< A power of two from 512 to 32768, and not less than what the device writes at once.
  std::uint32_t log_pages{256}; ///< 8 at least. The most that a transaction can change, and how much is written twice.

  [[nodiscard]] constexpr bool is_valid() const noexcept {
    return page_size >= 512 && page_size <= 32768 && (page_size & (page_size - 1U)) == 0 && log_pages >= 8 &&
           log_pages <= 0x1000000;
  }
  /** @brief The memory for a database that keeps @p pages pages in it, 4 at least. */
  [[nodiscard]] constexpr std::size_t memory_size(std::size_t pages) const noexcept {
    return path_size + (pages + 1) * page_size + pages * per_page +
           std::size_t{log_pages} * detail::db_page_index::bytes_each;
  }

  static constexpr std::size_t path_size = 256;
  static constexpr std::size_t per_page = 12 + detail::db_page_index::bytes_each;
};

/** @brief When `commit` returns. */
enum class database_commit : std::uint8_t {
  durable, ///< When a loss of power cannot undo it.
  quick,   ///< Without waiting for the device: the last transactions may be gone after a loss of power, but only whole.
           ///< The next durable one is for them too, even if it changes nothing.
};

/** @brief A key, and as much of its value as there was room for. */
struct RELOCO_POINTER database_entry {
  span<const std::byte> key{};
  std::size_t size{0}; ///< Of the whole value.
  span<const std::byte> value{};
};

/** @brief Where `next` goes on: after a key, whatever happens to it. The key is in the caller's memory. */
class RELOCO_POINTER database_cursor {
public:
  /** @brief At the first key. */
  explicit database_cursor(span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept : room_(room) {}

  /** @brief `next` then gives @p key, or the first one after it; `capacity_exceeded` if there is no room for it. */
  [[nodiscard]] result<void> seek(span<const std::byte> key) noexcept { return set(key, false); }

  [[nodiscard]] span<const std::byte> key() const noexcept { return room_.first(size_); }

private:
  template <typename> friend class database;

  [[nodiscard]] result<void> set(span<const std::byte> key, bool after) noexcept {
    if (key.size() > room_.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    room_.first(key.size()).copy_from(key);
    size_ = key.size();
    after_ = after;
    return {};
  }

  span<std::byte> room_;
  std::size_t size_{0};
  bool after_{false}; // the key was given already
};

/** @brief Keys and values on a device; see the file comment. */
template <typename Device> class RELOCO_POINTER database {
  using page = detail::db_page;
  using kind = detail::db_page_kind;

  /** @brief A database that is not in use yet. */
  struct making {
    Device device;
  };

public:
  /** @brief For `create` and `open`, which alone can name what it takes. */
  explicit database(making &&m) noexcept : device_(std::move(m.device)) {}
  /**
   * @brief Changes that are made together. They are undone if it is destroyed before `commit`.
   *
   * After an error of `put` or `remove`, other than one about its arguments, `commit` fails too.
   */
  class RELOCO_POINTER [[nodiscard]] transaction {
  public:
    transaction(transaction &&other) noexcept : db_(other.db_), open_(std::exchange(other.open_, false)) {}
    transaction(const transaction &) = delete;
    transaction &operator=(const transaction &) = delete;
    transaction &operator=(transaction &&) = delete;
    ~transaction() {
      if (open_) {
        db_.roll_back();
      }
    }

    /** @brief Adds a value, or changes it. `message_too_large` if the key is longer than `max_key`, `no_space` if the
     * device is full, `capacity_exceeded` if the log is too small for the transaction. */
    [[nodiscard]] result<void> put(span<const std::byte> key, span<const std::byte> value) noexcept {
      if (key.size() > db_.max_key() || value.size() >= 0xFFFFFFFFU) {
        return reloco::unexpected(error::message_too_large);
      }
      auto done = db_.put(key, value);
      return db_.noting(done);
    }
    /** @brief Whether it was there. */
    [[nodiscard]] result<bool> remove(span<const std::byte> key) noexcept {
      auto done = db_.take(key, true);
      return db_.noting(done);
    }

    /** @brief As those of the database, with the changes so far. */
    [[nodiscard]] result<std::size_t> get(span<const std::byte> key, span<std::byte> out) noexcept {
      return db_.get(key, out);
    }
    [[nodiscard]] result<optional<database_entry>> next(database_cursor &at RELOCO_LIFETIMEBOUND,
                                                        span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept {
      return db_.next(at, out);
    }

    [[nodiscard]] result<void> commit(database_commit when = database_commit::durable) && noexcept {
      open_ = false;
      return db_.commit(when);
    }

  private:
    friend class database;
    explicit transaction(database &db RELOCO_LIFETIMEBOUND) noexcept : db_(db) {}

    database &db_;
    bool open_{true};
  };

  /** @brief Makes an empty database. What was on the device is gone. `invalid_argument` if @p shape is not possible,
   * `capacity_exceeded` if there is too little @p memory, `no_space` if the device is too small. */
  [[nodiscard]] static result<database> create(Device device, const database_shape &shape,
                                               span<std::byte> memory RELOCO_LIFETIMEBOUND) noexcept {
    result<database> out(making{std::move(device)}); // made where the caller wants it, as it is not small
    auto done = out->use(shape, memory);
    if (done) {
      done = out->make_empty();
    }
    if (!done) {
      out = reloco::unexpected(done.error());
    }
    return out;
  }
  /** @brief Finds the last whole transaction. Reads only. `not_found` if there is no database, `capacity_exceeded` if
   * there is too little @p memory, `bad_message` if it is damaged. */
  [[nodiscard]] static result<database> open(Device device, span<std::byte> memory RELOCO_LIFETIMEBOUND) noexcept {
    result<database> out(making{std::move(device)}); // made where the caller wants it, as it is not small
    auto done = out->use_found(memory);
    if (done) {
      done = out->recover();
    }
    if (!done) {
      out = reloco::unexpected(done.error());
    }
    return out;
  }

  /** @brief Begins to change things. `state_not_recoverable` if a `commit` failed so that it has to be opened again. */
  [[nodiscard]] result<transaction> begin() noexcept RELOCO_LIFETIMEBOUND {
    if (broken_) {
      return reloco::unexpected(error::state_not_recoverable);
    }
    before_ = now_;
    failed_ = false;
    changed_ = false;
    return transaction(*this);
  }

  /** @brief Copies a value; its size. If @p out is too small, it has the beginning. `not_found` if there is none. */
  [[nodiscard]] result<std::size_t> get(span<const std::byte> key, span<std::byte> out) noexcept {
    const auto leaf = descend(key);
    if (!leaf) {
      return reloco::unexpected(leaf.error());
    }
    const page p(cache_.page(*leaf));
    const std::size_t i = p.search(key);
    if (i == p.count() || !p.key(i).equals(key)) {
      return reloco::unexpected(error::not_found);
    }
    return copy_value(*leaf, i, out);
  }

  /** @brief The next key and its value, copied into the cursor's memory and @p out; nothing after the last one.
   * `capacity_exceeded` if the cursor has no room for the key. */
  [[nodiscard]] result<optional<database_entry>> next(database_cursor &at RELOCO_LIFETIMEBOUND,
                                                      span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept {
    auto found = descend(at.key());
    if (!found) {
      return reloco::unexpected(found.error());
    }
    std::size_t leaf = *found;
    std::size_t i = 0;
    {
      const page p(cache_.page(leaf));
      i = p.search(at.key());
      if (at.after_ && i < p.count() && p.key(i).equals(at.key())) {
        ++i;
      }
    }
    while (i == page(cache_.page(leaf)).count()) {
      const auto more = next_leaf();
      if (!more) {
        return reloco::unexpected(more.error());
      }
      if (!more->has_value()) {
        return optional<database_entry>();
      }
      leaf = **more;
      i = 0;
    }
    if (auto r = at.set(page(cache_.page(leaf)).key(i), true); !r) {
      return reloco::unexpected(r.error());
    }
    const auto size = copy_value(leaf, i, out);
    if (!size) {
      return reloco::unexpected(size.error());
    }
    database_entry entry;
    entry.key = at.key();
    entry.size = *size;
    entry.value = out.first(std::min(out.size(), *size));
    return optional<database_entry>(entry);
  }

  /** @brief Copies the pages in the log to their places, so that the next transactions need not do it. */
  [[nodiscard]] result<void> checkpoint() noexcept {
    if (broken_) {
      return reloco::unexpected(error::state_not_recoverable);
    }
    return empty_log();
  }

  /** @brief How many keys there are. */
  [[nodiscard]] std::uint64_t size() const noexcept { return now_.entries; }
  /** @brief How many transactions there were. */
  [[nodiscard]] std::uint64_t transactions() const noexcept { return now_.transactions; }
  /** @brief The pages that it has on the device besides the log, and how many of them are free. */
  [[nodiscard]] std::uint32_t pages() const noexcept { return now_.pages; }
  [[nodiscard]] std::uint32_t free_pages() const noexcept { return now_.free_count; }
  /** @brief The pages in the log. */
  [[nodiscard]] std::uint32_t log_used() const noexcept { return log_used_; }
  [[nodiscard]] database_shape shape() const noexcept { return shape_; }
  /** @brief The longest key. */
  [[nodiscard]] std::size_t max_key() const noexcept { return page::max_key(shape_.page_size); }

  /** @brief Ends it and gives the device back. */
  [[nodiscard]] Device into_device() && noexcept { return std::move(device_); }

private:
  // The device has pages: the shape; two for the generation of the log, written in turn; the log; and then the numbered
  // pages, of which 0 has the state.
  //
  // A transaction appends the pages that it changed to the log, and page 0 last, which makes it valid. Each has the CRC
  // of the one before it, the first one the generation, so pages that are left from before are not taken for new ones.
  // When the log is empty again, the generation is another one.
  static constexpr std::uint32_t log_at = 3;
  static constexpr std::uint32_t meta_page = 0;
  static constexpr std::size_t max_depth = database_shape::path_size / 8;
  static constexpr std::uint64_t shape_magic = 0x31306264636C72;
  static constexpr std::uint32_t log_magic = 0x676F6C72;

  struct state {
    std::uint32_t root{1};
    std::uint32_t pages{2};
    std::uint32_t free_head{0}; // 0: none
    std::uint32_t free_count{0};
    std::uint64_t entries{0};
    std::uint64_t transactions{0};
  };
  struct step {
    std::uint32_t page{0};
    std::uint32_t child{0}; // which one was taken
  };

  /** @brief Pages in memory. The four that were used last stay. */
  class RELOCO_POINTER page_cache {
  public:
    page_cache() noexcept = default;
    page_cache(span<std::byte> pages RELOCO_LIFETIMEBOUND, span<std::byte> notes RELOCO_LIFETIMEBOUND,
               span<std::byte> index RELOCO_LIFETIMEBOUND, std::size_t page_size) noexcept
        : pages_(pages), notes_(notes), index_(index), page_size_(page_size) {
      notes_.fill(std::byte{0});
    }

    [[nodiscard]] std::size_t size() const noexcept { return index_.size(); }
    [[nodiscard]] span<std::byte> page(std::size_t i) const noexcept { return pages_.nth_chunk(i, page_size_); }
    [[nodiscard]] std::uint32_t number(std::size_t i) const noexcept {
      return index_.page_at(static_cast<std::uint32_t>(i));
    }
    [[nodiscard]] optional<std::size_t> find(std::uint32_t number) noexcept {
      const std::uint32_t i = index_.find(number);
      if (i == detail::db_page_index::none) {
        return optional<std::size_t>();
      }
      detail::db_store_u64(notes_.subspan(note_size * i), ++clock_);
      return optional<std::size_t>(std::size_t{i});
    }
    /** @brief The one that was not used for the longest time. */
    [[nodiscard]] std::size_t oldest() const noexcept {
      std::size_t best = 0;
      std::uint64_t used = ~std::uint64_t{0};
      for (std::size_t i = 0; i < size() && used != 0; ++i) {
        const std::uint64_t t = detail::db_load_u64(notes_.subspan(note_size * i));
        if (t < used) {
          used = t;
          best = i;
        }
      }
      return best;
    }
    void take(std::size_t i, std::uint32_t number) noexcept {
      index_.add(static_cast<std::uint32_t>(i), number);
      detail::db_store_u64(notes_.skip_chunks(i, note_size), ++clock_);
    }
    void drop(std::size_t i) noexcept {
      if (number(i) != detail::db_page_index::none) {
        index_.remove(static_cast<std::uint32_t>(i));
      }
      notes_.nth_chunk(i, note_size).fill(std::byte{0});
    }
    void clear() noexcept {
      index_.clear();
      notes_.fill(std::byte{0});
    }
    [[nodiscard]] bool is_changed(std::size_t i) const noexcept { return notes_[note_size * i + 8] != std::byte{0}; }
    void set_changed(std::size_t i, bool changed) noexcept {
      notes_[note_size * i + 8] = static_cast<std::byte>(changed ? 1 : 0);
    }

  private:
    static constexpr std::size_t note_size = 12; // when it was used (8 bytes); whether it was changed

    span<std::byte> pages_{};
    span<std::byte> notes_{};
    detail::db_page_index index_{};
    std::size_t page_size_{0};
    std::uint64_t clock_{0};
  };


  // ---- the device ----

  [[nodiscard]] std::uint64_t offset(std::uint64_t device_page) const noexcept {
    return device_page * shape_.page_size;
  }
  [[nodiscard]] std::uint64_t home(std::uint32_t number) const noexcept {
    return offset(std::uint64_t{log_at} + shape_.log_pages + number);
  }

  /** @brief Divides the memory. */
  [[nodiscard]] RELOCO_NOINLINE result<void> use(const database_shape &shape,
                                                 span<std::byte> memory RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    if (!shape.is_valid()) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (memory.size() < shape.memory_size(4)) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    shape_ = shape;
    const std::size_t log_bytes = std::size_t{shape.log_pages} * detail::db_page_index::bytes_each;
    const std::size_t pages =
        std::min<std::size_t>((memory.size() - database_shape::path_size - log_bytes - shape.page_size) /
                                  (shape.page_size + database_shape::per_page),
                              0x1000000);
    path_ = memory.split_off_first(database_shape::path_size);
    scratch_ = memory.split_off_first(shape.page_size);
    log_index_ = detail::db_page_index(memory.split_off_first(log_bytes));
    const span<std::byte> frames = memory.split_off_first(pages * shape.page_size);
    const span<std::byte> notes = memory.split_off_first(pages * 12);
    cache_ = page_cache(frames, notes, memory.first(pages * detail::db_page_index::bytes_each), shape.page_size);
    return {};
  }

  [[nodiscard]] RELOCO_NOINLINE result<void>
  use_found(span<std::byte> memory RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    const auto shape = read_shape(memory);
    if (!shape) {
      return reloco::unexpected(shape.error());
    }
    return use(*shape, memory);
  }
  [[nodiscard]] RELOCO_NOINLINE result<database_shape> read_shape(span<std::byte> memory) noexcept {
    if (memory.size() < 512) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if (device_.capacity() < 512) {
      return reloco::unexpected(error::not_found);
    }
    const span<std::byte> bytes = memory.first(512);
    if (auto r = device_.read(0, bytes); !r) {
      return reloco::unexpected(r.error());
    }
    if (detail::db_load_u64(bytes) != shape_magic) {
      return reloco::unexpected(error::not_found);
    }
    database_shape shape;
    shape.page_size = detail::db_load_u32(bytes.subspan(8));
    shape.log_pages = detail::db_load_u32(bytes.subspan(12));
    if (detail::db_load_u32(bytes.subspan(16)) != crc32c::compute(span<const std::byte>(bytes.first(16))) ||
        !shape.is_valid()) {
      return reloco::unexpected(error::bad_message);
    }
    return shape;
  }

  [[nodiscard]] RELOCO_NOINLINE result<void> make_empty() noexcept {
    if (home(now_.pages) > device_.capacity()) {
      return reloco::unexpected(error::no_space);
    }
    scratch_.fill(std::byte{0});
    for (std::uint32_t i = 0; i < saturating_sum(log_at, shape_.log_pages);
         ++i) { // also what was in the log of another one
      if (auto r = device_.write(offset(i), scratch_); !r) {
        return r;
      }
      if (i == 0) {
        if (auto r = device_.sync(); !r) { // from here on there is none
          return r;
        }
      }
    }
    if (auto r = begin_generation(1); !r) {
      return r;
    }
    write_state();
    (void)page(scratch_).seal(meta_page, 0, 0);
    if (auto r = device_.write(home(meta_page), scratch_); !r) {
      return r;
    }
    page(scratch_).clear(kind::leaf, 0);
    (void)page(scratch_).seal(now_.root, 0, 0);
    if (auto r = device_.write(home(now_.root), scratch_); !r) {
      return r;
    }
    if (auto r = device_.sync(); !r) {
      return r;
    }
    scratch_.fill(std::byte{0});
    detail::db_store_u64(scratch_, shape_magic);
    detail::db_store_u32(scratch_.subspan(8), shape_.page_size);
    detail::db_store_u32(scratch_.subspan(12), shape_.log_pages);
    detail::db_store_u32(scratch_.subspan(16), crc32c::compute(span<const std::byte>(scratch_.first(16))));
    if (auto r = device_.write(0, scratch_); !r) {
      return r;
    }
    return device_.sync();
  }

  /** @brief Notes that the log is empty, and waits for it. */
  [[nodiscard]] result<void> begin_generation(std::uint32_t generation) noexcept {
    scratch_.fill(std::byte{0});
    detail::db_store_u32(scratch_, log_magic);
    detail::db_store_u32(scratch_.subspan(4), generation);
    detail::db_store_u32(scratch_.subspan(8), crc32c::compute(span<const std::byte>(scratch_.first(8))));
    if (auto r = device_.write(offset(1U + generation % 2U), scratch_); !r) {
      return r;
    }
    if (auto r = device_.sync(); !r) {
      return r;
    }
    generation_ = generation;
    log_index_.clear();
    log_used_ = 0;
    committed_ = 0;
    last_sum_ = generation;
    committed_sum_ = generation;
    leftovers_ = false;
    waiting_ = false;
    return {};
  }

  [[nodiscard]] RELOCO_NOINLINE result<void> recover() noexcept {
    for (std::uint32_t i = 1; i <= 2; ++i) {
      if (auto r = device_.read(offset(i), scratch_); !r) {
        return r;
      }
      if (detail::db_load_u32(scratch_) == log_magic &&
          detail::db_load_u32(scratch_.subspan(8)) == crc32c::compute(span<const std::byte>(scratch_.first(8)))) {
        generation_ = std::max(generation_, detail::db_load_u32(scratch_.subspan(4)));
      }
    }
    if (generation_ == 0) {
      return reloco::unexpected(error::bad_message);
    }
    last_sum_ = generation_;
    committed_sum_ = generation_;
    bool found = false;
    for (std::uint32_t i = 0; i < shape_.log_pages; ++i) {
      if (auto r = device_.read(offset(std::uint64_t{log_at} + i), scratch_); !r) {
        return r;
      }
      const page p(scratch_);
      if (p.generation() != generation_ || p.previous() != last_sum_ || !p.is_sealed() || !p.is_sound() ||
          p.number() == detail::db_page_index::none) {
        break;
      }
      log_index_.add(i, p.number());
      last_sum_ = p.sum();
      ++log_used_;
      if (p.number() == meta_page) {
        if (!read_state()) {
          return reloco::unexpected(error::bad_message);
        }
        found = true;
        committed_ = log_used_;
        committed_sum_ = last_sum_;
      }
    }
    unwind_log();
    leftovers_ = true;
    if (!found) {
      if (auto r = device_.read(home(meta_page), scratch_); !r) {
        return r;
      }
      if (!page(scratch_).is_sealed() || page(scratch_).number() != meta_page || !read_state()) {
        return reloco::unexpected(error::bad_message);
      }
    }
    return {};
  }

  void write_state() noexcept {
    page(scratch_).clear(kind::meta, 0);
    const span<std::byte> to = page(scratch_).content();
    detail::db_store_u32(to, now_.root);
    detail::db_store_u32(to.subspan(4), now_.pages);
    detail::db_store_u32(to.subspan(8), now_.free_head);
    detail::db_store_u32(to.subspan(12), now_.free_count);
    detail::db_store_u64(to.subspan(16), now_.entries);
    detail::db_store_u64(to.subspan(24), now_.transactions);
  }
  [[nodiscard]] bool read_state() noexcept {
    const span<const std::byte> from = page(scratch_).content();
    now_.root = detail::db_load_u32(from);
    now_.pages = detail::db_load_u32(from.subspan(4));
    now_.free_head = detail::db_load_u32(from.subspan(8));
    now_.free_count = detail::db_load_u32(from.subspan(12));
    now_.entries = detail::db_load_u64(from.subspan(16));
    now_.transactions = detail::db_load_u64(from.subspan(24));
    return page(scratch_).is(kind::meta) && now_.pages >= 2 && home(now_.pages) <= device_.capacity();
  }

  // ---- the log ----

  void unwind_log() noexcept {
    while (log_used_ > committed_) {
      --log_used_;
      log_index_.remove(log_used_);
    }
    last_sum_ = committed_sum_;
  }

  /** @brief Appends the page in the cache at @p i, or the scratch page if @p i is behind the last. */
  [[nodiscard]] result<void> append_to_log(std::size_t i, std::uint32_t number) noexcept {
    if (log_used_ == shape_.log_pages) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const span<std::byte> bytes = i < cache_.size() ? cache_.page(i) : scratch_;
    const std::uint32_t sum = page(bytes).seal(number, generation_, last_sum_);
    if (auto r = device_.write(offset(std::uint64_t{log_at} + log_used_), bytes); !r) {
      return r;
    }
    log_index_.add(log_used_, number);
    last_sum_ = sum;
    ++log_used_;
    return {};
  }

  /** @brief Makes sure that the log has room for @p wanted pages, if it can. Uses the scratch page. */
  [[nodiscard]] result<void> make_room(std::size_t wanted) noexcept {
    if (log_used_ != committed_ || (!leftovers_ && (shape_.log_pages - log_used_ >= wanted || committed_ == 0))) {
      return {};
    }
    return empty_log();
  }

  /** @brief Copies the newest of each page in the log to its place. A loss of power is no problem: the log is there
   * until all of them are. */
  [[nodiscard]] RELOCO_NOINLINE result<void> empty_log() noexcept {
    if (committed_ == 0 && !leftovers_) {
      return {};
    }
    if (generation_ == 0xFFFFFFFFU) {
      return reloco::unexpected(error::no_space); // no device can be written this often
    }
    if (auto r = device_.sync(); !r) { // what `quick` left
      return r;
    }
    for (std::uint32_t i = 0; i < committed_; ++i) {
      const std::uint32_t number = log_index_.page_at(i);
      if (log_index_.find(number) != i) {
        continue;
      }
      if (auto r = device_.read(offset(std::uint64_t{log_at} + i), scratch_); !r) {
        return r;
      }
      if (!page(scratch_).is_sealed() || page(scratch_).number() != number) {
        return reloco::unexpected(error::bad_message);
      }
      if (auto r = device_.write(home(number), scratch_); !r) {
        return r;
      }
    }
    if (auto r = device_.sync(); !r) {
      return r;
    }
    auto r = begin_generation(generation_ + 1U);
    broken_ = !r; // which generation is it?
    return r;
  }

  // ---- pages ----

  /** @brief A place in the cache for a page that is not there. */
  [[nodiscard]] RELOCO_NOINLINE result<std::size_t> make_place(std::uint32_t number) noexcept {
    const std::size_t i = cache_.oldest();
    if (cache_.is_changed(i)) {
      // The transaction is larger than the memory. As long as nothing of it is in the log, that can be made empty.
      if (auto r = make_room(shape_.log_pages / 2U); !r) {
        return reloco::unexpected(r.error());
      }
      if (auto r = append_to_log(i, cache_.number(i)); !r) {
        return reloco::unexpected(r.error());
      }
    }
    cache_.drop(i);
    cache_.take(i, number);
    return i;
  }

  /** @brief Where the page is in the cache. */
  [[nodiscard]] RELOCO_NOINLINE result<std::size_t> load(std::uint32_t number) noexcept {
    if (broken_) {
      return reloco::unexpected(error::state_not_recoverable);
    }
    if (number == meta_page || number >= now_.pages) {
      return reloco::unexpected(error::bad_message);
    }
    if (const auto i = cache_.find(number); i.has_value()) {
      return *i;
    }
    const auto i = make_place(number);
    if (!i) {
      return i;
    }
    const std::uint32_t in_log = log_index_.find(number);
    const std::uint64_t at =
        in_log != detail::db_page_index::none ? offset(std::uint64_t{log_at} + in_log) : home(number);
    if (auto r = device_.read(at, cache_.page(*i)); !r) {
      cache_.drop(*i);
      return reloco::unexpected(r.error());
    }
    const page p(cache_.page(*i));
    if (p.number() != number || !p.is_sealed() || !p.is_sound()) {
      cache_.drop(*i);
      return reloco::unexpected(error::bad_message);
    }
    return i;
  }
  /** @brief The same for a page that is written from the beginning. */
  [[nodiscard]] result<std::size_t> load_new(std::uint32_t number, kind k, std::uint32_t link) noexcept {
    const auto there = cache_.find(number);
    const result<std::size_t> i = there.has_value() ? result<std::size_t>(*there) : make_place(number);
    if (!i) {
      return i;
    }
    page(cache_.page(*i)).clear(k, link);
    cache_.set_changed(*i, true);
    return i;
  }

  /** @brief A page that nothing uses. */
  [[nodiscard]] RELOCO_NOINLINE result<std::uint32_t> allocate(kind k, std::uint32_t link) noexcept {
    std::uint32_t number = now_.free_head;
    if (number != 0) {
      const auto i = load(number);
      if (!i) {
        return reloco::unexpected(i.error());
      }
      const page p(cache_.page(*i));
      if (!p.is(kind::free) || now_.free_count == 0) {
        return reloco::unexpected(error::bad_message);
      }
      now_.free_head = p.link();
      --now_.free_count;
    } else {
      number = now_.pages;
      if (number >= detail::db_page_index::none - 1U || home(number + 1U) > device_.capacity()) {
        return reloco::unexpected(error::no_space);
      }
      ++now_.pages;
    }
    if (const auto i = load_new(number, k, link); !i) {
      return reloco::unexpected(i.error());
    }
    return number;
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> release(std::uint32_t number) noexcept {
    if (const auto i = load_new(number, kind::free, now_.free_head); !i) {
      return reloco::unexpected(i.error());
    }
    now_.free_head = number;
    ++now_.free_count;
    return {};
  }

  // ---- the tree ----

  void add_step(std::uint32_t number, std::size_t child) noexcept {
    detail::db_store_u32(path_.subspan(8 * depth_), number);
    detail::db_store_u32(path_.subspan(8 * depth_ + 4), static_cast<std::uint32_t>(child));
    ++depth_;
  }
  [[nodiscard]] step step_at(std::size_t depth) const noexcept {
    const span<const std::byte> at = path_.nth_chunk(depth, 8);
    return {detail::db_load_u32(at), detail::db_load_u32(at.subspan(4))};
  }

  /** @brief The leaf where @p key is or would be; path_ says how to get there. */
  [[nodiscard]] result<std::size_t> descend(span<const std::byte> key) noexcept {
    depth_ = 0;
    std::uint32_t number = now_.root;
    for (;;) {
      const auto i = load(number);
      if (!i) {
        return i;
      }
      const page p(cache_.page(*i));
      if (depth_ == max_depth || (!p.is(kind::leaf) && !p.is(kind::branch))) {
        return reloco::unexpected(error::bad_message);
      }
      const bool leaf = p.is(kind::leaf);
      const std::size_t child = leaf ? 0 : p.child_for(key);
      add_step(number, child);
      if (leaf) {
        return i;
      }
      number = p.child(child);
    }
  }
  /** @brief The leaf after that of path_. */
  [[nodiscard]] result<optional<std::size_t>> next_leaf() noexcept {
    --depth_;
    for (; depth_ != 0; --depth_) { // up, to where there is another child
      const step up = step_at(depth_ - 1);
      const auto i = load(up.page);
      if (!i) {
        return reloco::unexpected(i.error());
      }
      if (up.child < page(cache_.page(*i)).count()) {
        detail::db_store_u32(path_.subspan(8 * depth_ - 4), up.child + 1U);
        break;
      }
    }
    if (depth_ == 0) {
      return optional<std::size_t>();
    }
    for (;;) { // and down
      const step up = step_at(depth_ - 1);
      const auto parent = load(up.page);
      if (!parent) {
        return reloco::unexpected(parent.error());
      }
      const std::uint32_t number = page(cache_.page(*parent)).child(up.child);
      const auto i = load(number);
      if (!i) {
        return reloco::unexpected(i.error());
      }
      const page p(cache_.page(*i));
      if (depth_ == max_depth || (!p.is(kind::leaf) && !p.is(kind::branch))) {
        return reloco::unexpected(error::bad_message);
      }
      add_step(number, 0);
      if (p.is(kind::leaf)) {
        return optional<std::size_t>(*i);
      }
    }
  }

  /** @brief Copies the value of cell @p i in the leaf that is in the cache at @p leaf; its size. */
  [[nodiscard]] result<std::size_t> copy_value(std::size_t leaf, std::size_t i, span<std::byte> out) noexcept {
    const page p(cache_.page(leaf));
    const std::size_t size = p.value(i);
    const span<const std::byte> tail = p.tail(i);
    out = out.first(std::min(out.size(), size));
    if (!is_long(p.key(i).size(), size)) {
      out.copy_from(tail.first(out.size()));
      return size;
    }
    std::uint32_t number = detail::db_load_u32(tail);
    while (!out.empty()) {
      const auto at = load(number);
      if (!at) {
        return at;
      }
      const page part(cache_.page(*at));
      if (!part.is(kind::overflow)) {
        return reloco::unexpected(error::bad_message);
      }
      const std::size_t n = std::min(out.size(), part.content().size());
      out.first(n).copy_from(part.content().first(n));
      out = out.subspan(n);
      number = part.link();
    }
    return size;
  }

  [[nodiscard]] bool is_long(std::size_t key, std::size_t value) const noexcept {
    return value > page::max_cell(shape_.page_size) - page::cell_head - key;
  }

  /** @brief Writes a long value, from its end; the first page. */
  [[nodiscard]] result<std::uint32_t> write_long(span<const std::byte> value) noexcept {
    const std::size_t part = page::max_part(shape_.page_size);
    std::uint32_t number = 0;
    while (!value.empty()) {
      const std::size_t n = (value.size() - 1) % part + 1;
      const auto made = allocate(kind::overflow, number);
      if (!made) {
        return made;
      }
      number = *made;
      const auto i = load(number);
      if (!i) {
        return reloco::unexpected(i.error());
      }
      page(cache_.page(*i)).content().first(n).copy_from(value.last(n));
      cache_.set_changed(*i, true);
      value = value.first(value.size() - n);
    }
    return number;
  }
  [[nodiscard]] result<void> release_long(std::uint32_t number, std::size_t size) noexcept {
    const std::size_t part = page::max_part(shape_.page_size);
    for (std::size_t left = (size + part - 1) / part; left != 0; --left) {
      const auto i = load(number);
      if (!i) {
        return reloco::unexpected(i.error());
      }
      const page p(cache_.page(*i));
      if (!p.is(kind::overflow)) {
        return reloco::unexpected(error::bad_message);
      }
      const std::uint32_t after = p.link();
      if (auto r = release(number); !r) {
        return r;
      }
      number = after;
    }
    return {};
  }

  [[nodiscard]] result<void> put(span<const std::byte> key, span<const std::byte> value) noexcept {
    const auto had = take(key, false);
    if (!had) {
      return reloco::unexpected(had.error());
    }
    changed_ = true;
    array<std::byte, 4> first{};
    span<const std::byte> tail = value;
    if (is_long(key.size(), value.size())) {
      const auto number = write_long(value);
      if (!number) {
        return reloco::unexpected(number.error());
      }
      detail::db_store_u32(first.as_span(), *number);
      tail = first.as_span();
    }
    const auto leaf = descend_with_room(key, page::cell_head + key.size() + tail.size());
    if (!leaf) {
      return reloco::unexpected(leaf.error());
    }
    page p(cache_.page(*leaf));
    p.insert(p.search(key), key, static_cast<std::uint32_t>(value.size()), tail);
    cache_.set_changed(*leaf, true);
    ++now_.entries;
    return {};
  }

  [[nodiscard]] bool has_room(std::size_t i, std::size_t cell) const noexcept {
    const page p(cache_.page(i));
    return p.room() >= saturating_sum(p.is(kind::branch) ? page::max_cell(shape_.page_size) : cell, 2U);
  }
  /** @brief The leaf for @p key, with room for @p cell bytes. Full pages on the way are divided first, so there is
   * always room for the key that this puts into the page above. */
  [[nodiscard]] result<std::size_t> descend_with_room(span<const std::byte> key, std::size_t cell) noexcept {
    const auto root = load(now_.root);
    if (!root) {
      return root;
    }
    if (!has_room(*root, cell)) {
      const auto made = allocate(kind::branch, now_.root);
      if (!made) {
        return reloco::unexpected(made.error());
      }
      now_.root = *made;
    }
    std::uint32_t number = now_.root;
    for (std::size_t steps = 0; steps < 2 * max_depth; ++steps) { // at most one division for each page on the way
      const auto at = load(number);
      if (!at) {
        return at;
      }
      const page p(cache_.page(*at));
      if (p.is(kind::leaf)) {
        return at;
      }
      if (!p.is(kind::branch)) {
        break;
      }
      const std::size_t i = p.child_for(key);
      const std::uint32_t child = p.child(i);
      const auto below = load(child);
      if (!below) {
        return below;
      }
      if (has_room(*below, cell)) {
        number = child;
      } else if (auto r = divide(number, i, child); !r) {
        return reloco::unexpected(r.error());
      }
    }
    return reloco::unexpected(error::bad_message);
  }

  /** @brief Moves the second half of the page @p left, child @p i of @p parent, to a new one. */
  [[nodiscard]] RELOCO_NOINLINE result<void> divide(std::uint32_t parent, std::size_t i, std::uint32_t left) noexcept {
    const auto right = allocate(kind::leaf, 0);
    if (!right) {
      return reloco::unexpected(right.error());
    }
    return halve(parent, i, left, *right);
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> halve(std::uint32_t parent, std::size_t i, std::uint32_t left,
                                                   std::uint32_t right) noexcept {
    const auto up = load(parent);
    const auto from = load(left);
    const auto to = load(right);
    if (!up || !from || !to) {
      return reloco::unexpected(!up ? up.error() : !from ? from.error() : to.error());
    }
    scratch_.copy_from(cache_.page(*from));
    const page whole(scratch_);
    if (whole.count() < 3) {
      return reloco::unexpected(error::bad_message); // it would not be full
    }
    std::size_t middle = 0;
    for (std::size_t bytes = 0; bytes < whole.used() / 2 && middle < whole.count() - 2; ++middle) {
      bytes += whole.cell(middle).size() + 2;
    }
    share(whole, middle, *from, *to);
    page p(cache_.page(*up));
    p.insert(i, whole.key(middle), left, {});
    p.set_child(i + 1, right);
    cache_.set_changed(*from, true);
    cache_.set_changed(*to, true);
    cache_.set_changed(*up, true);
    return {};
  }

  /** @brief The page at @p from in the cache gets the first half of @p whole, the one at @p to the second. */
  RELOCO_NOINLINE void share(const page &whole, std::size_t middle, std::size_t from, std::size_t to) noexcept {
    const bool leaf = whole.is(kind::leaf);
    page l(cache_.page(from));
    l.clear(leaf ? kind::leaf : kind::branch, leaf ? 0 : whole.value(middle));
    l.append(whole, 0, middle);
    page r(cache_.page(to));
    r.clear(leaf ? kind::leaf : kind::branch, whole.link());
    r.append(whole, leaf ? middle : middle + 1, whole.count()); // the key in the middle of a branch goes up
  }

  /** @brief Removes a key; whether it was there. With @p join, pages that have little left are joined. */
  [[nodiscard]] result<bool> take(span<const std::byte> key, bool join) noexcept {
    const auto leaf = descend(key);
    if (!leaf) {
      return reloco::unexpected(leaf.error());
    }
    page p(cache_.page(*leaf));
    const std::size_t i = p.search(key);
    if (i == p.count() || !p.key(i).equals(key)) {
      return false;
    }
    const std::size_t size = p.value(i);
    const std::uint32_t first = is_long(key.size(), size) ? detail::db_load_u32(p.tail(i)) : 0;
    p.erase(i);
    cache_.set_changed(*leaf, true);
    changed_ = true;
    --now_.entries;
    if (first != 0) {
      if (auto r = release_long(first, size); !r) {
        return reloco::unexpected(r.error());
      }
    }
    if (join) {
      if (auto r = join_path(); !r) {
        return reloco::unexpected(r.error());
      }
    }
    return true;
  }

  [[nodiscard]] result<void> join_path() noexcept {
    for (std::size_t d = depth_ - 1; d != 0; --d) {
      const auto i = load(step_at(d).page);
      if (!i) {
        return reloco::unexpected(i.error());
      }
      if (page(cache_.page(*i)).used() >= shape_.page_size / 4U) {
        break;
      }
      const step up = step_at(d - 1);
      const auto joined = join(up.page, up.child);
      if (!joined) {
        return reloco::unexpected(joined.error());
      }
      if (!*joined) {
        break;
      }
    }
    for (;;) { // a root with one child is not needed
      const std::uint32_t old = now_.root;
      const auto i = load(old);
      if (!i) {
        return reloco::unexpected(i.error());
      }
      const page p(cache_.page(*i));
      if (!p.is(kind::branch) || p.count() != 0) {
        return {};
      }
      now_.root = p.link();
      if (auto r = release(old); !r) {
        return r;
      }
    }
  }

  /** @brief Joins child @p i of @p parent and one beside it, if they fit into one page. */
  [[nodiscard]] RELOCO_NOINLINE result<bool> join(std::uint32_t parent, std::size_t i) noexcept {
    const auto up = load(parent);
    if (!up) {
      return reloco::unexpected(up.error());
    }
    page p(cache_.page(*up));
    if (p.count() == 0) {
      return false;
    }
    i -= i == p.count() ? 1U : 0U;
    const std::uint32_t right = p.child(i + 1);
    const auto to = load(p.child(i));
    const auto from = load(right);
    if (!to || !from) {
      return reloco::unexpected(!to ? to.error() : from.error());
    }
    const auto done = merge(p, i, *to, *from);
    if (!done || !*done) {
      return done;
    }
    cache_.set_changed(*to, true);
    cache_.set_changed(*up, true);
    if (auto freed = release(right); !freed) {
      return reloco::unexpected(freed.error());
    }
    return true;
  }
  /** @brief Joins the pages at @p to and @p from in the cache, children @p i and i + 1 of @p p; whether they fit. */
  [[nodiscard]] RELOCO_NOINLINE result<bool> merge(page &p, std::size_t i, std::size_t to, std::size_t from) noexcept {
    const std::uint32_t left = p.child(i);
    page l(cache_.page(to));
    const page r(cache_.page(from));
    const bool leaf = l.is(kind::leaf);
    if (left == p.child(i + 1) || r.is(kind::leaf) != leaf || (!leaf && !(l.is(kind::branch) && r.is(kind::branch)))) {
      return reloco::unexpected(error::bad_message);
    }
    if (l.room() < saturating_sum(r.used(), leaf ? 0 : 2 + page::cell_head + p.key(i).size())) {
      return false;
    }
    if (!leaf) { // the key between them comes down
      l.insert(l.count(), p.key(i), l.link(), {});
      l.set_link(r.link());
    }
    l.append(r, 0, r.count());
    p.erase(i);
    p.set_child(i, left);
    return true;
  }

  // ---- transactions ----

  template <typename R> [[nodiscard]] R noting(const R &r) noexcept {
    failed_ = failed_ || !r;
    return r;
  }

  void roll_back() noexcept {
    if (changed_ || failed_) {
      unwind_log();
      cache_.clear();
      now_ = before_;
    }
  }

  [[nodiscard]] RELOCO_NOINLINE result<void> commit(database_commit when) noexcept {
    if (failed_) {
      roll_back();
      return reloco::unexpected(broken_ ? error::state_not_recoverable : error::invalid_state);
    }
    if (changed_) {
      if (auto r = write_changes(); !r) {
        roll_back();
        return r;
      }
      ++now_.transactions;
      write_state();
      if (auto r = append_to_log(cache_.size(), meta_page); !r) {
        broken_ = true;
        return r;
      }
      waiting_ = true;
    }
    if (waiting_ && when == database_commit::durable) { // also for those before it
      if (auto r = device_.sync(); !r) {
        broken_ = true;
        return r;
      }
      waiting_ = false;
    }
    committed_ = log_used_;
    committed_sum_ = last_sum_;
    return {};
  }
  [[nodiscard]] result<void> write_changes() noexcept {
    std::size_t wanted = 1;
    for (std::size_t i = 0; i < cache_.size(); ++i) {
      wanted += cache_.is_changed(i) ? 1U : 0U;
    }
    if (auto r = make_room(wanted); !r) {
      return r;
    }
    if (shape_.log_pages - log_used_ < wanted) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    for (std::size_t i = 0; i < cache_.size(); ++i) {
      if (cache_.is_changed(i)) {
        if (auto r = append_to_log(i, cache_.number(i)); !r) {
          return r;
        }
        cache_.set_changed(i, false);
      }
    }
    return {};
  }

  Device device_;
  database_shape shape_{};
  span<std::byte> scratch_{}; // one page; nothing is kept in it while pages are loaded
  page_cache cache_{};
  detail::db_page_index log_index_{};
  state now_{};
  state before_{}; // when the transaction began
  std::uint32_t generation_{0};
  std::uint32_t log_used_{0};
  std::uint32_t committed_{0}; // how much of the log belongs to whole transactions
  std::uint32_t last_sum_{0};
  std::uint32_t committed_sum_{0};
  bool leftovers_{false}; // Behind it may be parts of a transaction from before it was opened. If a new one began with
                          // the same page as that, it would complete it, so the log gets another generation first.
  bool changed_{false};   // by this transaction
  bool failed_{false};
  bool waiting_{false}; // something was committed that the device may not have yet
  bool broken_{false};  // nobody knows what is on the device
  std::size_t depth_{0};
  span<std::byte> path_{}; // of descend(): max_depth steps
};

} // namespace reloco
