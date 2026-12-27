// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// shared_ptr/weak_ptr and rc/weak_rc against a reference-count model.
//
// Input: [family] then operations of three bytes: [opcode] [slot] [slot]; opcode bit 7 makes the operation's
// allocation fail. Six strong slots and four weak slots hold pointers to objects that count themselves; every copy or
// move of an object gets a fresh id, so the model can tell a moved or cloned object from the original.
// Operations: create (separate control block, combined block, adopted with a deleter for shared_ptr), copy, move,
// swap, reset, downgrade into a weak slot, copy/reset a weak slot, lock a weak slot into a strong one; for rc also
// get_mut (only when unique), make_mut (clone-on-write: copies if shared, moves out from under weak observers) and
// try_unwrap (only for the last owner). Checked after every operation: each pointer reaches the object the model says
// with the model's strong and weak counts; weak pointers are expired exactly when the object is dead; exactly the
// objects the model holds alive are alive; at the end nothing is alive and nothing is allocated.

#include "fuzz_alloc.hpp"

#include <reloco/rc.hpp>
#include <reloco/shared_ptr.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <utility>

namespace {

using reloco::error;
using reloco_fuzz::alloc_state;
using reloco_fuzz::input;

reloco::allocator<reloco_fuzz::failing_allocator_tag> heap;

/** @brief An object with an identity: copies and moves are new objects with new ids. */
struct obj {
  static inline std::uint32_t next_id = 0;
  static inline long live = 0;
  std::uint32_t id;

  obj() noexcept : id(++next_id) { ++live; }
  obj(const obj &) noexcept : id(++next_id) { ++live; }
  obj(obj &&) noexcept : id(++next_id) { ++live; }
  obj &operator=(const obj &) = delete;
  obj &operator=(obj &&) = delete;
  ~obj() { --live; }
};

struct counts {
  std::size_t strong = 0;
  std::size_t weak = 0;
};

struct model {
  std::array<std::uint32_t, 6> strong{};   ///< The object id in each strong slot; 0 when empty.
  std::array<std::uint32_t, 4> weak{};     ///< The object id each weak slot observes; 0 when empty.
  std::map<std::uint32_t, counts> objects; ///< Objects with an owner or an observer.

  void add_strong(std::uint32_t id) {
    if (id != 0) {
      ++objects[id].strong;
    }
  }
  void drop_strong(std::uint32_t id) {
    if (id != 0) {
      counts &c = objects.at(id);
      --c.strong;
      forget_if_unused(id);
    }
  }
  void add_weak(std::uint32_t id) {
    if (id != 0) {
      ++objects[id].weak;
    }
  }
  void drop_weak(std::uint32_t id) {
    if (id != 0) {
      --objects.at(id).weak;
      forget_if_unused(id);
    }
  }
  void forget_if_unused(std::uint32_t id) {
    const counts &c = objects.at(id);
    if (c.strong == 0 && c.weak == 0) {
      objects.erase(id);
    }
  }
  [[nodiscard]] bool alive(std::uint32_t id) const {
    const auto it = objects.find(id);
    return it != objects.end() && it->second.strong != 0;
  }
  [[nodiscard]] long alive_count() const {
    long n = 0;
    for (const auto &entry : objects) {
      n += entry.second.strong != 0 ? 1 : 0;
    }
    return n;
  }
};

struct shared_family {
  using strong_type = reloco::shared_ptr<obj>;
  using weak_type = reloco::weak_ptr<obj>;
  static constexpr bool is_rc = false;

  static reloco::result<strong_type> make(std::uint8_t kind) {
    switch (kind % 3U) {
    case 0:
      return reloco::try_allocate_shared<obj>(heap.ref());
    case 1:
      return reloco::try_allocate_combined_shared<obj>(heap.ref());
    default: {
      // Adopted: the deleter destroys it; on failure ownership stays here.
      obj *raw = new obj();
      reloco::error e{};
      {
        auto r = reloco::try_adopt_shared(heap.ref(), raw, [](obj *p) noexcept { delete p; });
        if (r) {
          return r;
        }
        e = r.error();
      }
      delete raw;
      return reloco::unexpected(e);
    }
    }
  }
};

struct rc_family {
  using strong_type = reloco::rc<obj>;
  using weak_type = reloco::weak_rc<obj>;
  static constexpr bool is_rc = true;

  static reloco::result<strong_type> make(std::uint8_t kind) {
    if (kind % 2U == 0) {
      return reloco::try_allocate_rc<obj>(heap.ref());
    }
    return reloco::try_allocate_combined_rc<obj>(heap.ref());
  }
};

template <typename F> std::uint32_t id_of(const typename F::strong_type &p) {
  auto g = p.try_get();
  return g ? g->id : 0;
}

template <typename F>
void check(const std::array<typename F::strong_type, 6> &s, const std::array<typename F::weak_type, 4> &w,
           const model &m) {
  for (std::size_t i = 0; i < s.size(); ++i) {
    const std::uint32_t id = m.strong[i];
    RELOCO_FUZZ_CHECK(id_of<F>(s[i]) == id);
    if (id == 0) {
      RELOCO_FUZZ_CHECK(s[i].use_count() == 0 && s[i].weak_count() == 0);
    } else {
      const counts &c = m.objects.at(id);
      RELOCO_FUZZ_CHECK(s[i].use_count() == c.strong && s[i].weak_count() == c.weak);
      RELOCO_FUZZ_CHECK(s[i].is_unique() == (c.strong == 1 && c.weak == 0));
    }
  }
  for (std::size_t i = 0; i < w.size(); ++i) {
    RELOCO_FUZZ_CHECK(w[i].expired() == !m.alive(m.weak[i]));
  }
  RELOCO_FUZZ_CHECK(obj::live == m.alive_count());
}

template <typename F> void run(input &in) {
  using strong_type = typename F::strong_type;
  using weak_type = typename F::weak_type;
  std::array<strong_type, 6> s{};
  std::array<weak_type, 4> w{};
  model m;

  while (in.size() >= 3) {
    const std::uint8_t op = in.take_byte();
    const std::uint8_t x = in.take_byte();
    const std::uint8_t y = in.take_byte();
    const std::size_t a = x % s.size();
    const std::size_t b = y % s.size();
    const std::size_t wa = x % w.size();
    const std::size_t wb = y % w.size();
    alloc_state.fail_next = (op & 0x80U) != 0;
    switch (op % 14U) {
    case 0:
    case 1: {
      auto r = F::make(y);
      if (r) {
        const std::uint32_t id = id_of<F>(*r);
        RELOCO_FUZZ_CHECK(id != 0 && r->use_count() == 1);
        m.drop_strong(m.strong[a]);
        s[a] = std::move(*r);
        m.strong[a] = id;
        m.add_strong(id);
      } else {
        RELOCO_FUZZ_CHECK(r.error() == error::allocation_failed);
      }
      break;
    }
    case 2: // copy
      m.add_strong(m.strong[a]);
      m.drop_strong(m.strong[b]);
      s[b] = s[a];
      m.strong[b] = m.strong[a];
      break;
    case 3: // move
      if (a != b) {
        m.drop_strong(m.strong[b]);
        s[b] = std::move(s[a]);
        m.strong[b] = std::exchange(m.strong[a], 0);
      }
      break;
    case 4:
      s[a].swap(s[b]);
      std::swap(m.strong[a], m.strong[b]);
      break;
    case 5:
      s[a].reset();
      m.drop_strong(std::exchange(m.strong[a], 0));
      break;
    case 6: // downgrade
      m.add_weak(m.strong[a]);
      m.drop_weak(m.weak[wb]);
      w[wb] = s[a];
      m.weak[wb] = m.strong[a];
      break;
    case 7: // weak copy
      m.add_weak(m.weak[wa]);
      m.drop_weak(m.weak[wb]);
      w[wb] = w[wa];
      m.weak[wb] = m.weak[wa];
      break;
    case 8:
      w[wa] = weak_type();
      m.drop_weak(std::exchange(m.weak[wa], 0));
      break;
    case 9: { // lock
      auto r = w[wa].lock();
      const std::uint32_t id = m.weak[wa];
      RELOCO_FUZZ_CHECK(r.has_value() == m.alive(id));
      if (r) {
        RELOCO_FUZZ_CHECK(id_of<F>(*r) == id);
        m.add_strong(id);
        m.drop_strong(m.strong[b]);
        s[b] = std::move(*r);
        m.strong[b] = id;
      } else {
        RELOCO_FUZZ_CHECK(r.error() == (id == 0 ? error::empty_pointer : error::pointer_expired));
      }
      break;
    }
    case 10:
      if constexpr (F::is_rc) {
        auto r = s[a].try_get_mut();
        const std::uint32_t id = m.strong[a];
        const bool unique = id != 0 && m.objects.at(id).strong == 1 && m.objects.at(id).weak == 0;
        RELOCO_FUZZ_CHECK(r.has_value() == unique);
        if (r) {
          RELOCO_FUZZ_CHECK(r->id == id);
        } else {
          RELOCO_FUZZ_CHECK(r.error() == (id == 0 ? error::empty_pointer : error::invalid_state));
        }
      }
      break;
    case 11:
      if constexpr (F::is_rc) {
        const std::uint32_t id = m.strong[a];
        const std::uint32_t before = obj::next_id;
        auto r = s[a].try_make_mut();
        if (id == 0) {
          RELOCO_FUZZ_CHECK(!r && r.error() == error::empty_pointer);
          break;
        }
        const counts c = m.objects.at(id);
        if (!r) {
          // Only a copy or a move needs memory; this rc is unchanged.
          RELOCO_FUZZ_CHECK(r.error() == error::allocation_failed && !(c.strong == 1 && c.weak == 0));
          RELOCO_FUZZ_CHECK(id_of<F>(s[a]) == id);
          break;
        }
        if (c.strong == 1 && c.weak == 0) {
          RELOCO_FUZZ_CHECK(r->id == id && obj::next_id == before); // unique: the object itself
        } else {
          // Shared: a copy; only weak observers: moved out, so they expire. Either way a new object.
          const std::uint32_t fresh = r->id;
          RELOCO_FUZZ_CHECK(fresh > before && id_of<F>(s[a]) == fresh);
          if (c.strong == 1) {
            // The original dies; its observers stay attached to the dead object.
            m.objects.at(id).strong = 0;
            m.forget_if_unused(id);
          } else {
            m.drop_strong(id);
          }
          m.strong[a] = fresh;
          m.add_strong(fresh);
        }
      }
      break;
    case 12:
      if constexpr (F::is_rc) {
        const std::uint32_t id = m.strong[a];
        auto r = s[a].try_unwrap();
        if (id == 0) {
          RELOCO_FUZZ_CHECK(!r && r.error() == error::empty_pointer);
        } else if (m.objects.at(id).strong == 1) {
          RELOCO_FUZZ_CHECK(r.has_value() && id_of<F>(s[a]) == 0); // moved out; this rc is empty
          m.objects.at(id).strong = 0;
          m.forget_if_unused(id);
          m.strong[a] = 0;
        } else {
          RELOCO_FUZZ_CHECK(!r && r.error() == error::invalid_state && id_of<F>(s[a]) == id);
        }
        // r (a moved-out object) is destroyed here, so it is not alive in check() below.
      }
      break;
    default:
      if constexpr (!F::is_rc) {
        auto r = w[wa].upgrade(); // shared_ptr's name for lock
        RELOCO_FUZZ_CHECK(r.has_value() == m.alive(m.weak[wa]));
      }
      break;
    }
    alloc_state.fail_next = false;
    check<F>(s, w, m);
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  alloc_state = {};
  obj::live = 0;
  if (in.take_byte() % 2U == 0) {
    run<shared_family>(in);
  } else {
    run<rc_family>(in);
  }
  RELOCO_FUZZ_CHECK(obj::live == 0);
  RELOCO_FUZZ_CHECK(alloc_state.outstanding == 0);
  return 0;
}
