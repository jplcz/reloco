// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B1: while a borrow of an object is alive (a reference, pointer, iterator or view into it, or a value that
// carries one), the object may not be mutated, moved from or destroyed through any other path; while a mutable
// borrow is alive, the object may not be used through any other path. A borrow is alive from where it is created to
// its last use.
//
// Rust:      "cannot borrow `v` as mutable because it is also borrowed as immutable".
// Prevents:  use after free and stale reads when a mutation reallocates, destroys or replaces what a borrow refers to.
// Derived:   which calls mutate comes from constness and the callee's body (A4/A5 refine it for interior-mutable
//            classes); what a result borrows comes from A1.

#include "rules.hpp"

#include <reloco/flat_map.hpp>
#include <reloco/json.hpp>
#include <reloco/optional.hpp>
#include <reloco/rc.hpp>
#include <reloco/slot_map.hpp>
#include <reloco/span.hpp>
#include <reloco/sso_string.hpp>
#include <reloco/string.hpp>
#include <reloco/string_interner.hpp>
#include <reloco/string_view.hpp>
#include <reloco/unique_ptr.hpp>
#include <reloco/value_ptr.hpp>
#include <reloco/value_ref.hpp>
#include <reloco/variant.hpp>
#include <reloco/vector.hpp>

#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using rules::sink;

// case: bad vector_ref_then_push run
void bad_vector_ref_then_push() {
  std::vector<int> v(1, 7);
  int &r = v.at(0);
  for (int i = 0; i < 64; ++i)
    v.push_back(i); // expect: reloco-borrow
  sink(r);
}

// case: good vector_push_then_ref run
void good_vector_push_then_ref() {
  std::vector<int> v(1, 7);
  for (int i = 0; i < 64; ++i)
    v.push_back(i);
  int &r = v.at(0);
  sink(r);
}

// case: bad range_for_push run
void bad_range_for_push() {
  std::vector<int> v(4, 7);
  for (int &e : v)
    if (e == 7)
      v.push_back(e + 1); // expect: reloco-borrow
}

// case: bad iterator_after_reassign run
void bad_iterator_after_reassign() {
  std::vector<int> v(1, 7);
  auto it = v.begin();
  v = std::vector<int>(64, 1); // expect: reloco-borrow
  RULES_UNSAFE("assumes the iterator is still valid: the borrow check shows it is not") { sink(*it); }
}

// case: bad string_view_then_assign run
void bad_string_view_then_assign() {
  std::string s(40, 'x');
  std::string_view sv = s;
  s = std::string(80, 'y'); // expect: reloco-borrow
  sink(sv.at(0));
}

// case: bad span_then_resize run
void bad_span_then_resize() {
  std::vector<int> v(1, 7);
  std::span<int> sp(v);
  v.resize(100); // expect: reloco-borrow
  RULES_UNSAFE("std::span checks nothing; assumes sp is still valid: the borrow check shows it is not") {
    sink(sp.front());
  }
}

// case: bad mutable_span_then_read_owner run
void bad_mutable_span_then_read_owner() {
  std::vector<int> v(1, 7);
  std::span<int> sp(v);
  v.resize(100); // expect: reloco-borrow
  RULES_UNSAFE("std::span checks nothing; assumes sp is still valid: the borrow check shows it is not") {
    sp.front() = 1;
  }
}

// case: bad map_ref_then_erase run
void bad_map_ref_then_erase() {
  std::map<int, std::string> m;
  m[1] = std::string(40, 'x');
  std::string &r = m[1];
  m.erase(1); // expect: reloco-borrow
  sink(static_cast<long>(r.size()));
}

// case: bad unique_get_then_reset run
void bad_unique_get_then_reset() {
  auto p = std::make_unique<std::string>(40, 'x');
  std::string *raw = p.get();
  p.reset(); // expect: reloco-borrow
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink(static_cast<long>(raw->size()));
  }
}

// case: good unique_get_use_then_reset run
void good_unique_get_use_then_reset() {
  auto p = std::make_unique<std::string>(40, 'x');
  std::string *raw = p.get();
  RULES_UNSAFE("raw points to the string p owns, which is alive until the reset below") {
    sink(static_cast<long>(raw->size()));
  }
  p.reset();
}

// case: bad reloco_vector_ref_then_push run
void bad_reloco_vector_ref_then_push() {
  reloco::vector<int> v;
  (void)v.try_push_back(7);
  int &r = v[0];
  for (int i = 0; i < 64; ++i)
    (void)v.try_push_back(i); // expect: reloco-borrow
  sink(r);
}

// case: bad reloco_span_then_grow run
void bad_reloco_span_then_grow() {
  reloco::vector<int> v;
  (void)v.try_push_back(7);
  reloco::span<int> sp(v);
  for (int i = 0; i < 64; ++i)
    (void)v.try_push_back(i); // expect: reloco-borrow
  sink(sp[0]);
}

// case: bad reloco_optional_ref_then_reset run
void bad_reloco_optional_ref_then_reset() {
  reloco::optional<std::string> o(std::string(40, 'x'));
  std::string &r = *o;
  o.reset(); // expect: reloco-borrow
  sink(r.at(0));
}

// case: bad reloco_variant_ref_then_assign run
void bad_reloco_variant_ref_then_assign() {
  reloco::variant<std::string, int> v(std::string(40, 'x'));
  std::string &r = std::get<std::string>(v);
  v = 5; // expect: reloco-borrow
  sink(r.at(0));
}

// case: bad reloco_rc_deref_then_reset run
void bad_reloco_rc_deref_then_reset() {
  auto made = reloco::try_create_rc<std::string>(40, 'x');
  reloco::rc<std::string> p = std::move(*made);
  const std::string &r = *p;
  p.reset(); // expect: reloco-borrow
  sink(r.at(0));
}

// case: good reloco_rc_shared_owner_then_reset run
void good_reloco_rc_shared_owner_then_reset() {
  auto made = reloco::try_create_rc<std::string>(40, 'x');
  reloco::rc<std::string> p = std::move(*made);
  reloco::rc<std::string> other = p;
  const std::string &r = *other;
  p.reset(); // another owner keeps the value: resetting `p` does not touch what `r` refers to
  sink(r.at(0));
}

// case: bad reloco_slot_map_lookup_then_insert run
void bad_reloco_slot_map_lookup_then_insert() {
  reloco::slot_map<std::string> m;
  auto ins = m.try_insert(std::string(40, 'x'));
  auto got = m.try_get(*ins);
  std::string &r = *got;
  for (int i = 0; i < 64; ++i)
    (void)m.try_insert(std::string(40, 'y')); // expect: reloco-borrow
  sink(r.at(0));
}

// case: bad reloco_flat_map_lookup_then_insert run
void bad_reloco_flat_map_lookup_then_insert() {
  reloco::flat_map<int, std::string> m;
  (void)m.try_insert(0, std::string(40, 'x'));
  auto got = m.try_at(0);
  std::string &r = *got;
  for (int i = 1; i < 64; ++i)
    (void)m.try_insert(i, std::string(40, 'y')); // expect: reloco-borrow
  sink(r.at(0));
}

// case: bad reloco_string_view_then_append run
void bad_reloco_string_view_then_append() {
  auto made = reloco::string::try_create("abcdefghijklmnopqrstuvwxyz0123456789");
  reloco::string s = std::move(*made);
  reloco::string_view sv = s.view();
  for (int i = 0; i < 8; ++i)
    (void)s.try_append("abcdefghijklmnopqrstuvwxyz0123456789"); // expect: reloco-borrow
  sink(sv[0]);
}

// case: bad sso_view_across_element_move run
void bad_sso_view_across_element_move() {
  // A short string lives inside the element, so a view of it dangles when the vector moves its elements,
  // even though no character buffer was reallocated.
  reloco::vector<reloco::sso_string> v;
  auto first = reloco::sso_string::try_create("short");
  (void)v.try_push_back(std::move(*first));
  reloco::string_view sv = v[0];
  for (int i = 0; i < 64; ++i) {
    auto more = reloco::sso_string::try_create("more");
    (void)v.try_push_back(std::move(*more)); // expect: reloco-borrow
  }
  sink(sv[0]);
}

// case: bad interner_view_then_clear run
void bad_interner_view_then_clear() {
  reloco::string_interner names;
  auto sym = names.try_intern("cpu.load.average.over.the.last.minute");
  reloco::string_view text = names.resolve(*sym);
  names.clear(); // expect: reloco-borrow
  sink(text[0]);
}

// case: good interner_view_then_intern run
void good_interner_view_then_intern() {
  reloco::string_interner names;
  auto sym = names.try_intern("cpu.load");
  reloco::string_view text = names.resolve(*sym);
  sink(text[0]);
  (void)names.try_intern("cpu.idle");
}

// case: good disjoint_fields_of_a_reference_taken_out_of_an_optional
// Option<&mut T>::take().unwrap() hands back the reference itself: its fields are places of their own, as through
// any `&mut T`.
namespace b1lib {
struct parts {
  int a = 0;
  int b = 0;
};
} // namespace b1lib
void good_disjoint_fields_of_a_reference_taken_out_of_an_optional(b1lib::parts &p) {
  reloco::optional<b1lib::parts &> slot = p;
  b1lib::parts &whole = slot.take().value();
  const int &a = whole.a;
  whole.b = 1;
  sink(a);
}

// case: bad same_field_of_a_reference_taken_out_of_an_optional
void bad_same_field_of_a_reference_taken_out_of_an_optional(b1lib::parts &p) {
  reloco::optional<b1lib::parts &> slot = p;
  b1lib::parts &whole = slot.take().value();
  const int &a = whole.a; // expect: reloco-borrow @a
  whole.a = 1;            // expect: reloco-borrow @a
  sink(a);                // expect: reloco-borrow @a
}

// value_ref<T> is reloco's `&mut T` (value_ref<const T> its `&T`): a copy is a reborrow of what it refers to, so the
// source is not used while the copy is (Rust: `let s: &mut T = r;` then `r` before `s`'s last use, E0499).
namespace b1lib {
inline void lend(reloco::value_ref<parts> p) { p->a += 1; }
inline void look(reloco::value_ref<const parts> p) { sink(p->a); }
inline void hand(reloco::value_ptr<parts> p) { sink(p.get() != nullptr); }
} // namespace b1lib

// case: bad handle_copy_then_source_used
void bad_handle_copy_then_source_used(b1lib::parts &p) {
  reloco::value_ref<b1lib::parts> r(p);
  reloco::value_ref<b1lib::parts> s = r;
  b1lib::lend(r); // expect: reloco-borrow
  b1lib::lend(s);
}

// case: bad handle_copy_then_source_written
void bad_handle_copy_then_source_written(b1lib::parts &p) {
  reloco::value_ref<b1lib::parts> r(p);
  reloco::value_ref<b1lib::parts> s = r;
  r->b = 2; // expect: reloco-borrow
  s->a = 1;
}

// case: bad handle_lent_while_read_only_copy_lives
void bad_handle_lent_while_read_only_copy_lives(reloco::value_ref<b1lib::parts> r) {
  reloco::value_ref<const b1lib::parts> s(r);
  b1lib::lend(r); // expect: reloco-borrow
  b1lib::look(s);
}

// case: good handle_copy_used_before_source
void good_handle_copy_used_before_source(b1lib::parts &p) {
  reloco::value_ref<b1lib::parts> r(p);
  reloco::value_ref<b1lib::parts> s = r;
  b1lib::lend(s);
  b1lib::lend(r);
}

// case: good handle_lent_one_call_after_another
void good_handle_lent_one_call_after_another(reloco::value_ref<b1lib::parts> r) {
  b1lib::lend(r);
  b1lib::lend(r);
  r->a = 3;
  b1lib::lend(r);
}

// case: good read_only_handles_copied_freely
void good_read_only_handles_copied_freely(reloco::value_ref<const b1lib::parts> r) {
  reloco::value_ref<const b1lib::parts> s = r;
  b1lib::look(r);
  b1lib::look(s);
  b1lib::look(r);
  sink(r->a + (*s).b);
}

// case: good raw_pointer_handles_copied_freely
// value_ptr is `*mut T`: Copy, and holding one asserts nothing.
void good_raw_pointer_handles_copied_freely(reloco::value_ptr<b1lib::parts> p) {
  reloco::value_ptr<b1lib::parts> q = p;
  b1lib::hand(p);
  b1lib::hand(q);
  b1lib::hand(p);
}

// case: good handle_coerced_to_read_only_twice
// `&mut T` coerced to `&T` is a shared reborrow: a holder of one and a second coercion read side by side.
namespace b1lib {
struct viewer {
  explicit viewer(reloco::value_ref<const parts> p RELOCO_LIFETIMEBOUND) noexcept : p_(p) {}
  [[nodiscard]] int a() const noexcept { return p_->a; }
  reloco::value_ref<const parts> p_;
};
} // namespace b1lib
void good_handle_coerced_to_read_only_twice(b1lib::parts &p) {
  reloco::value_ref<b1lib::parts> r(p);
  const b1lib::viewer v(r);
  b1lib::look(r);
  sink(v.a());
}

// case: good optional_reference_walk_writes_through_itself
// Option<&mut Json> walking down a document: a value built from what `node` reaches is stored through `node`, and
// `node` moves on to a child (`node = next`), as Rust's NLL accepts.
void good_optional_reference_walk_writes_through_itself(reloco::json &root) {
  reloco::optional<reloco::json &> node = root;
  for (int depth = 0; depth < 3; ++depth) {
    if (node->is_null()) {
      *node = reloco::json::object(node->get_allocator());
    }
    reloco::result<reloco::json &> next = node->try_at("child");
    if (!next) {
      next = node->try_set("child", reloco::json(nullptr));
    }
    if (!next) {
      return;
    }
    node = next.value();
  }
  sink(node->is_null());
}
