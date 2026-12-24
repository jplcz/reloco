// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule A2: a constructor or member function that stores a borrow carried by a parameter into the object makes the
// object borrow the argument: the argument must outlive the object, or the next store that replaces the borrow.
// A parameter that is only read, or copied into memory the object owns, is not stored.
//
// Rust:      struct Cursor<'a> { at: &'a str }; fn watch(&mut self, s: &'a str).
// Prevents:  the object reaching through a pointer, view or callback whose target died.
// Derived:   from the body: a member initialiser or assignment of a value that flows from the parameter, or a
//            construction in place into a member (`new (&member) T(...)`, as optional and expected do).
//            An aggregate stores what its members are initialised with.

#include "rules.hpp"
#include "toy.hpp"

#include <string>
#include <string_view>

using rules::sink;

namespace a2 {
struct cursor {
  const toy::str *at;
  explicit cursor(const toy::str &s) : at(&s) {}
  char peek() const {
    RULES_UNSAFE("at is the str this object borrows, kept alive by the borrow check") { return (*at)[0]; }
  }
};
struct copied {
  toy::str own;
  explicit copied(const toy::str &s) : own(s.size(), s[0]) {}
};
struct watcher {
  const toy::str *at = nullptr;
  long seen = 0;
  void watch(const toy::str &s) { at = &s; }
  void count(const toy::str &s) { seen += static_cast<long>(s.size()); }
  char peek() const {
    RULES_UNSAFE("at is the str this object borrows, kept alive by the borrow check") { return (*at)[0]; }
  }
};
} // namespace a2

// case: bad constructor_stores_temporary run
void bad_constructor_stores_temporary() {
  const a2::cursor c = a2::cursor(toy::str(40)); // expect: reloco-borrow @dies
  sink(c.peek());                                // expect: reloco-borrow @dies
}

// case: good constructor_copies_argument run
void good_constructor_copies_argument() {
  const a2::copied c = a2::copied(toy::str(40));
  sink(c.own[0]);
}

// case: bad member_stores_argument run
void bad_member_stores_argument() {
  a2::watcher w;
  {
    const toy::str s(40);
    w.watch(s); // expect: reloco-borrow @dies
  }
  sink(w.peek()); // expect: reloco-borrow @dies
}

// case: good member_reads_argument run
void good_member_reads_argument() {
  a2::watcher w;
  {
    const toy::str s(40);
    w.count(s);
  }
  sink(w.seen);
}

// case: good stored_borrow_dropped_by_reassignment run
void good_stored_borrow_dropped_by_reassignment() {
  a2::watcher w;
  {
    const toy::str s(40);
    w.watch(s);
    sink(w.peek());
    w = a2::watcher(); // the whole object is replaced: nothing it stored survives
  }
  sink(w.seen);
}

// Storing a second borrow does not release the first: like a Rust struct with one lifetime, the object borrows
// both for as long as it lives. (Telling which member a store replaces would need member-level tracking.)

namespace a2 {
// A list of borrowed strings: splicing moves the other list's borrows in; it does not borrow the other list.
struct shelf {
  toy::vec<const toy::str *> items;
  void put(const toy::str &s) { items.push(&s); }
  void take_all(shelf &from) {
    for (std::size_t i = 0; i < from.items.size(); ++i)
      items.push(from.items[i]);
    from.items.clear();
  }
};
} // namespace a2

// case: good splice_stores_what_argument_carries run
void good_splice_stores_what_argument_carries() {
  const toy::str a(8);
  a2::shelf dst;
  {
    a2::shelf src;
    src.put(a);
    dst.take_all(src);
  } // `src` dies; `dst` holds borrows of `a`, not of `src`
  RULES_UNSAFE("the shelf holds a pointer to a, which is alive") { sink((*dst.items[0])[0]); }
}

// case: bad splice_carries_short_borrow run
void bad_splice_carries_short_borrow() {
  a2::shelf dst;
  {
    const toy::str a(8);
    a2::shelf src;
    src.put(a); // expect: reloco-borrow @dies
    dst.take_all(src);
  }
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink((*dst.items[0])[0]);
  } // expect: reloco-borrow @dies
}

namespace a2 {
struct pin {
  const int *at;
};
struct ref {
  const int *at;
  const int &get() const {
    RULES_UNSAFE("a ref is built from the address of a live int it borrows") { return *at; }
  }
};
// An optional built in place, as expected and optional are.
template <typename T> struct maybe {
  union {
    T value;
  };
  explicit maybe(const T &v) {
    RULES_UNSAFE("value is the union's storage, not yet alive: placement new starts it") { new (&value) T(v); }
  }
  T *operator->() { return &value; }
};
} // namespace a2

// case: bad aggregate_outlives_target run
void bad_aggregate_outlives_target() {
  a2::pin p{nullptr};
  {
    const int y = 4;
    RULES_UNSAFE("assumes the pointer stays valid: the borrow check shows it does not") {
      p = a2::pin{&y}; // expect: reloco-borrow @dies
    }
  }
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink(*p.at);
  } // expect: reloco-borrow @dies
}

// case: bad value_built_in_place_outlives_target run
void bad_value_built_in_place_outlives_target() {
  const int *p = nullptr;
  {
    const int y = 5;
    RULES_UNSAFE("assumes the pointer stays valid: the borrow check shows it does not") {
      a2::maybe<a2::ref> m(a2::ref{&y}); // expect: reloco-borrow @dies
      p = &m->get();
    }
  }
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink(*p);
  } // expect: reloco-borrow @dies
}

// case: good reference_through_arrow_outlives_holder run
void good_reference_through_arrow_outlives_holder() {
  const int y = 6;
  const int *p = nullptr;
  {
    RULES_UNSAFE("&y is a live int") {
      a2::maybe<a2::ref> m(a2::ref{&y});
      p = &m->get(); // refers to `y`, not into `m`
    }
  }
  RULES_UNSAFE("p points to y, which is alive") { sink(*p); }
}

namespace a2 {
// Copy assignment of a member copies the view: the object keeps what the other object's view borrows.
struct viewer {
  toy::span<const int> view; // Rust: `&'a [i32]`, a shared view
  void adopt(const viewer &other) { view = other.view; }
};
} // namespace a2

// case: good copy_assigned_view_outlives_source_object run
void good_copy_assigned_view_outlives_source_object() {
  toy::vec<int> v;
  v.push(7);
  a2::viewer kept{toy::span<const int>(v)};
  {
    const a2::viewer short_lived{toy::span<const int>(v)};
    kept.adopt(short_lived);
  } // `short_lived` dies; `kept` borrows `v`, not `short_lived`
  sink(kept.view[0]);
}

// case: bad copy_assigned_view_outlives_target run
void bad_copy_assigned_view_outlives_target() {
  toy::vec<int> w;
  w.push(1);
  a2::viewer kept{toy::span<const int>(w)};
  {
    toy::vec<int> v;
    v.push(7);
    const a2::viewer short_lived{toy::span<const int>(v)}; // expect: reloco-borrow @dies
    kept.adopt(short_lived);
  }
  sink(kept.view[0]); // expect: reloco-borrow @dies
}

namespace a2 {
// An owner whose member takes another owner's buffer, as a container's move helper does (Rust's mem::take).
struct buffer {
  int *p = nullptr;
  buffer() {
    RULES_UNSAFE("the buffer owns the int and frees it once") { p = new int(3); }
  }
  buffer(const buffer &) = delete;
  buffer &operator=(const buffer &) = delete;
  ~buffer() {
    RULES_UNSAFE("p is null or the int this buffer owns") { delete p; }
  }
  void take_from(buffer &other) {
    RULES_UNSAFE("p is null or the int this buffer owns") { delete p; }
    p = other.p;
    other.p = nullptr;
  }
};
// Looks into an owner's buffer without taking it.
struct peek {
  const int *at = nullptr;
  void look_into(const buffer &b) { at = b.p; }
};
} // namespace a2

// case: good taken_buffer_outlives_its_old_owner run
void good_taken_buffer_outlives_its_old_owner() {
  a2::buffer dst;
  {
    a2::buffer src;
    dst.take_from(src);
  } // `src` dies empty; the buffer is `dst`'s now
  RULES_UNSAFE("dst owns a live buffer") { sink(*dst.p); }
}

// case: bad peeked_buffer_outlives_its_owner run
void bad_peeked_buffer_outlives_its_owner() {
  a2::peek view;
  {
    a2::buffer src;
    view.look_into(src); // expect: reloco-borrow @dies
  }
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink(*view.at);
  } // expect: reloco-borrow @dies
}

// case: bad borrow_pushed_into_owning_vector run
// What an owning container's buffer holds is part of the container: a pointer stored there is stored in it.
void bad_borrow_pushed_into_owning_vector() {
  toy::vec<const int *> v;
  {
    const int x = 1;
    v.push(&x); // expect: reloco-borrow
  }
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") { sink(*v[0]); }
}

// case: good mutable_borrow_passed_on_to_store
// Handing a mutable borrow on to a member that stores it is not a use of it while the object holds it: the object
// borrows it from the call on, as Rust's `self.inner.keep(s)` moves `s: &'a mut T` into the call.
namespace a2 {
struct keeper {
  toy::str *at = nullptr;
  void keep(toy::str &s [[clang::lifetime_capture_by(this)]]) { at = &s; }
};
struct outer {
  keeper inner;
  void keep(toy::str &s [[clang::lifetime_capture_by(this)]]) { inner.keep(s); }
};
} // namespace a2
void good_mutable_borrow_passed_on_to_store() {
  toy::str s(40);
  a2::outer o;
  o.keep(s);
  sink(o.inner.at != nullptr ? 1 : 0);
}

// case: good owned_value_filled_through_a_generic_store run
// A generic function may keep its source in `v` (lifetime_capture_by(v), for a `T` that views it); a `T` that owns
// its text cannot hold the borrow, so the source may die first (Rust: `T: DeserializeOwned` takes nothing from 'de).
namespace a2g {
template <typename T> void fill(std::string_view s [[clang::lifetime_capture_by(v)]], T &v) { v = T(s); }
} // namespace a2g
void good_owned_value_filled_through_a_generic_store() {
  std::string kept;
  {
    const std::string source = "text";
    a2g::fill(std::string_view(source), kept);
  }
  sink(static_cast<int>(kept.size()));
}

// case: bad converting_assignment_keeps_its_argument run
// A converting operator= builds the object's value from its argument: the reference it makes borrows the argument
// itself (Rust: `slot = Some(&s)`), so the slot may not outlive it.
namespace a2c {
template <typename T> struct slot {
  toy::ref<T> held;
  template <typename U> slot &operator=(U &&u) {
    held = toy::ref<T>(std::forward<U>(u));
    return *this;
  }
};
} // namespace a2c
void bad_converting_assignment_keeps_its_argument() {
  a2c::slot<toy::str> keep;
  {
    const toy::str s(40);
    keep = s; // expect: reloco-borrow @dies
  }
  sink(keep.held.get()[0]); // expect: reloco-borrow @dies
}

// case: good converting_assignment_from_a_live_argument run
void good_converting_assignment_from_a_live_argument() {
  const toy::str s(40);
  a2c::slot<toy::str> keep;
  keep = s;
  sink(keep.held.get()[0]);
}
