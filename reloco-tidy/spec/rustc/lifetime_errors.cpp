// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Port of rustc's lifetime-error UI tests (rust-lang/rust, tests/ui/lifetimes/lifetime-errors; MIT or Apache-2.0):
// a signature that does not say a parameter is kept or returned, while the body keeps or returns it (E0621, "lifetime
// may not live long enough", E0106). In C++ the signature's lifetimes are the hints: `[[clang::lifetimebound]]` for a
// result that refers to a parameter (`-> &'a T` from `x: &'a T`), `[[clang::lifetime_capture_by(x)]]` for a parameter
// stored into what `x` refers to (`x: &mut Vec<&'a u8>, y: &'a u8`). A Rust test that expects an error is a bad case:
// reloco-annotation names the hint the signature lacks. Rust's fix, the hint written, is the matching good case.
// `&'a T` as a value is `toy::ref<T>`, `Vec<T>` is `toy::vec<T>`, a tuple is `std::pair`.
//
// Not ported, as C++ has no counterpart:
// - by-value parameters whose types carry lifetimes (`fn foo(mut x: Vec<Ref>, y: Ref) { x.push(y) }`,
//   ex3-both-anon-regions-both-are-structs*.rs, -one-is-struct{,-2,-3}.rs, -using-fn-items.rs,
//   -using-trait-objects.rs): `x` is a local of the function, which drops it; nothing outlives the call.
// - signatures without bodies or with lifetime-generic traits (elision-error-omits-lifetimeless-params.rs,
//   trait-method-return-lifetime-mismatch.rs, iterator-next-extra-named-lifetime.rs, issue_74400.rs).
// - `let x;` assigned twice (liveness-assign-imm-local-notes.rs): a C++ `const` local is initialized once.
// - reborrowing a `&mut [u8]` field through a shorter `&mut` (e0621-mut-ref-aliases-pointee-lifetime.rs): a C++
//   span is copied, not reborrowed.
// - `fn modify(&'a mut self)` called through a shorter borrow (ex3-both-anon-regions-one-is-struct-4.rs).
//
// Rust:      the signature check of `fn` items: a body may only keep or return what its signature allows.
// Prevents:  callers that trust the signature keeping a value past the borrow it came from.
// Derived:   see the A rules.
//
// checks: reloco-borrow,reloco-annotation

#include "../core/toy.hpp"
#include "rules.hpp"

#include <utility>

using rules::sink;

namespace le {
using u8 = unsigned char;
struct ref_pair {
  toy::ref<u8> first;
  toy::ref<u8> second;
};
// `struct Ref<'a, T: 'a> { data: &'a T }`
struct Ref {
  toy::ref<int> data;
};
struct Foo {
  int field = 0;
};
} // namespace le

// ---- stored into what a parameter refers to (`x.push(y)`) ----

// case: bad ex3_both_anon_regions
// ex3-both-anon-regions.rs: `fn foo(x: &mut Vec<&u8>, y: &u8) { x.push(y); }`
namespace le {
inline void ex3(toy::vec<toy::ref<u8>> &x, const u8 &y) { x.push(y); } // expect: reloco-annotation
} // namespace le
void bad_ex3_both_anon_regions() {
  toy::vec<toy::ref<le::u8>> v;
  const le::u8 b = 1;
  le::ex3(v, b);
  sink(static_cast<long>(v.size()));
}

// case: good ex3_both_anon_regions_fixed
// ex3-both-anon-regions.rs, fixed: `fn foo<'a>(x: &mut Vec<&'a u8>, y: &'a u8)`
namespace le {
inline void ex3_fixed(toy::vec<toy::ref<u8>> &x, const u8 &y [[clang::lifetime_capture_by(x)]]) { x.push(y); }
} // namespace le
void good_ex3_both_anon_regions_fixed() {
  toy::vec<toy::ref<le::u8>> v;
  const le::u8 b = 1;
  le::ex3_fixed(v, b);
  sink(static_cast<long>(v.size()));
}

// case: bad ex3_both_anon_regions_latebound_regions
// ex3-both-anon-regions-latebound-regions.rs and e0621-mut-ref-aliases-pointee-lifetime-distinct.rs:
// `fn foo<'a, 'b>(x: &mut Vec<&'a u8>, y: &'b u8) { x.push(y); }`; naming the element lifetime alone is not enough.
namespace le {
template <typename T> void latebound(toy::vec<toy::ref<T>> &x, const T &y) { x.push(y); } // expect: reloco-annotation
} // namespace le
void bad_ex3_both_anon_regions_latebound_regions() {
  toy::vec<toy::ref<le::u8>> v;
  const le::u8 b = 1;
  le::latebound(v, b);
  sink(static_cast<long>(v.size()));
}

// case: bad ex3_both_anon_regions_using_impl_items
// ex3-both-anon-regions-using-impl-items.rs: the same push in an associated function.
namespace le {
struct unit {
  static void foo(toy::vec<toy::ref<u8>> &x, const u8 &y) { x.push(y); } // expect: reloco-annotation
};
} // namespace le
void bad_ex3_both_anon_regions_using_impl_items() {
  toy::vec<toy::ref<le::u8>> v;
  const le::u8 b = 1;
  le::unit::foo(v, b);
  sink(static_cast<long>(v.size()));
}

// case: bad ex2a_push_one_existing_name
// ex2a-push-one-existing-name.rs and ex2b-push-no-existing-names.rs:
// `fn foo<'a>(x: &mut Vec<Ref<'a, i32>>, y: Ref<i32>) { x.push(y); }`, a struct carrying the borrow.
namespace le {
inline void ex2a(toy::vec<Ref> &x, Ref y) { x.push(y); } // expect: reloco-annotation
} // namespace le
void bad_ex2a_push_one_existing_name() {
  toy::vec<le::Ref> v;
  const int i = 1;
  le::ex2a(v, le::Ref{i});
  sink(static_cast<long>(v.size()));
}

// case: good ex2a_push_one_existing_name_fixed
// ex2a-push-one-existing-name.rs, fixed: `y: Ref<'a, i32>`.
namespace le {
inline void ex2a_fixed(toy::vec<Ref> &x, Ref y [[clang::lifetime_capture_by(x)]]) { x.push(y); }
} // namespace le
void good_ex2a_push_one_existing_name_fixed() {
  toy::vec<le::Ref> v;
  const int i = 1;
  le::ex2a_fixed(v, le::Ref{i});
  sink(static_cast<long>(v.size()));
}

// case: bad ex2a_push_one_existing_name_2
// ex2a-push-one-existing-name-2.rs: the vector is the second parameter, `y.push(x)`.
namespace le {
inline void ex2a_2(Ref x, toy::vec<Ref> &y) { y.push(x); } // expect: reloco-annotation
} // namespace le
void bad_ex2a_push_one_existing_name_2() {
  toy::vec<le::Ref> v;
  const int i = 1;
  le::ex2a_2(le::Ref{i}, v);
  sink(static_cast<long>(v.size()));
}

// case: bad ex2c_push_inference_variable
// ex2c-push-inference-variable.rs: `let z = Ref { data: y.data }; x.push(z);`, the borrow copied into a new value.
namespace le {
inline void ex2c(toy::vec<Ref> &x, Ref y) { // expect: reloco-annotation
  const Ref z{y.data};
  x.push(z);
}
} // namespace le
void bad_ex2c_push_inference_variable() {
  toy::vec<le::Ref> v;
  const int i = 1;
  le::ex2c(v, le::Ref{i});
  sink(static_cast<long>(v.size()));
}

// case: bad ex2d_push_inference_variable_2
// ex2d-push-inference-variable-2.rs and ex2e-push-inference-variable-3.rs: through a reborrow of the vector,
// `let a: &mut Vec<Ref<i32>> = x; a.push(Ref { data: y.data });`.
namespace le {
inline void ex2d(toy::vec<Ref> &x, Ref y) { // expect: reloco-annotation
  toy::vec<Ref> &a = x;
  a.push(Ref{y.data});
}
} // namespace le
void bad_ex2d_push_inference_variable_2() {
  toy::vec<le::Ref> v;
  const int i = 1;
  le::ex2d(v, le::Ref{i});
  sink(static_cast<long>(v.size()));
}

// case: bad ex3_both_anon_regions_2
// ex3-both-anon-regions-2.rs: `fn foo(&mut (ref mut v, w): &mut (&u8, &u8), x: &u8) { *v = x; }`
namespace le {
inline void ex3_2(ref_pair &p, const u8 &x) { // expect: reloco-annotation
  toy::ref<u8> &v = p.first;
  v = x;
}
} // namespace le
void bad_ex3_both_anon_regions_2() {
  const le::u8 a = 1;
  const le::u8 b = 2;
  le::ref_pair p{a, a};
  le::ex3_2(p, b);
  sink(p.first.get());
}

// case: good ex3_both_anon_regions_2_fixed
// ex3-both-anon-regions-2.rs, fixed: `&mut (&'a u8, &u8), x: &'a u8`.
namespace le {
inline void ex3_2_fixed(ref_pair &p, const u8 &x [[clang::lifetime_capture_by(p)]]) {
  toy::ref<u8> &v = p.first;
  v = x;
}
} // namespace le
void good_ex3_both_anon_regions_2_fixed() {
  const le::u8 a = 1;
  const le::u8 b = 2;
  le::ref_pair p{a, a};
  le::ex3_2_fixed(p, b);
  sink(p.first.get());
}

// case: bad ex3_both_anon_regions_3
// ex3-both-anon-regions-3.rs: `fn foo(z: &mut Vec<(&u8, &u8)>, (x, y): (&u8, &u8)) { z.push((x, y)); }`
namespace le {
inline void ex3_3(toy::vec<ref_pair> &z, ref_pair xy) { z.push(xy); } // expect: reloco-annotation
} // namespace le
void bad_ex3_both_anon_regions_3() {
  toy::vec<le::ref_pair> v;
  const le::u8 a = 1;
  le::ex3_3(v, le::ref_pair{a, a});
  sink(static_cast<long>(v.size()));
}

// ---- returned (`-> &'a T`) ----

// case: bad ex1_return_one_existing_name_if_else
// ex1-return-one-existing-name-if-else.rs (and -2, -3): `fn foo<'a>(x: &'a i32, y: &i32) -> &'a i32 { if x > y { x }
// else { y } }`
namespace le {
inline const int &ex1(const int &x [[clang::lifetimebound]], const int &y) { // expect: reloco-annotation
  return x > y ? x : y;
}
} // namespace le
void bad_ex1_return_one_existing_name_if_else() {
  const int a = 1;
  const int b = 2;
  sink(le::ex1(a, b));
}

// case: good ex1_return_one_existing_name_if_else_fixed
// ex1-return-one-existing-name-if-else.rs, fixed: `y: &'a i32`.
namespace le {
inline const int &ex1_fixed(const int &x [[clang::lifetimebound]], const int &y [[clang::lifetimebound]]) {
  return x > y ? x : y;
}
} // namespace le
void good_ex1_return_one_existing_name_if_else_fixed() {
  const int a = 1;
  const int b = 2;
  sink(le::ex1_fixed(a, b));
}

// case: bad ex1b_return_no_names_if_else
// ex1b-return-no-names-if-else.rs: `fn foo(x: &i32, y: &i32) -> &i32 { if x > y { x } else { y } }` (E0106).
namespace le {
inline const int &ex1b(const int &x, const int &y) { // expect: reloco-annotation
  return x > y ? x : y;
}
} // namespace le
void bad_ex1b_return_no_names_if_else() {
  const int a = 1;
  const int b = 2;
  sink(le::ex1b(a, b));
}

// case: bad ex1_return_one_existing_name_if_else_using_impl
// ex1-return-one-existing-name-if-else-using-impl.rs (and -2): the same in an associated function.
namespace le {
struct unit_ret {
  static const int &foo(const int &x, const int &y [[clang::lifetimebound]]) { // expect: reloco-annotation
    return x > y ? x : y;
  }
};
} // namespace le
void bad_ex1_return_one_existing_name_if_else_using_impl() {
  const int a = 1;
  const int b = 2;
  sink(le::unit_ret::foo(a, b));
}

// case: bad _42701_one_named_and_one_anonymous
// 42701_one_named_and_one_anonymous.rs: one branch reborrows a field of the named parameter, the other returns the
// unnamed one.
namespace le {
inline const int &foo2(const Foo &a [[clang::lifetimebound]], const int &x, bool which) { // expect: reloco-annotation
  if (which) {
    const int &p = a.field;
    return p;
  }
  return x;
}
} // namespace le
void bad__42701_one_named_and_one_anonymous() {
  const le::Foo f;
  const int b = 2;
  sink(le::foo2(f, b, true));
}

// case: bad ex1_return_one_existing_name_if_else_using_impl_3
// ex1-return-one-existing-name-if-else-using-impl-3.rs: `fn foo<'a>(&'a self, x: &i32) -> &i32 { if true {
// &self.field } else { x } }`; elision ties the result to `self`.
namespace le {
struct holder {
  int field = 0;
  const int &foo(const int &x, bool which) const [[clang::lifetimebound]] { // expect: reloco-annotation
    return which ? field : x;
  }
};
} // namespace le
void bad_ex1_return_one_existing_name_if_else_using_impl_3() {
  const le::holder h;
  const int b = 2;
  sink(h.foo(b, true));
}

// case: bad ex3_both_anon_regions_return_type_is_anon
// ex3-both-anon-regions-return-type-is-anon.rs and ex1-return-one-existing-name-return-type-is-anon.rs:
// `fn foo<'a>(&self, x: &i32) -> &i32 { x }`
namespace le {
struct anon {
  int field = 0;
  const int &foo(const int &x) const { return x; } // expect: reloco-annotation
};
} // namespace le
void bad_ex3_both_anon_regions_return_type_is_anon() {
  const le::anon h;
  const int b = 2;
  sink(h.foo(b));
}

// case: bad ex3_both_anon_regions_self_is_anon
// ex3-both-anon-regions-self-is-anon.rs and ex1-return-one-existing-name-self-is-anon.rs: `fn foo<'a>(&self, x:
// &'a Foo) -> &'a Foo { if true { x } else { self } }`
namespace le {
struct self_anon {
  int field = 0;
  const self_anon &foo(const self_anon &x [[clang::lifetimebound]], bool which) const { // expect: reloco-annotation
    return which ? x : *this;
  }
};
} // namespace le
void bad_ex3_both_anon_regions_self_is_anon() {
  const le::self_anon a;
  const le::self_anon b;
  sink(a.foo(b, true).field);
}

// case: good ex3_both_anon_regions_self_is_anon_fixed
// ex3-both-anon-regions-self-is-anon.rs, fixed: `fn foo<'a>(&'a self, x: &'a Foo) -> &'a Foo`.
namespace le {
struct self_named {
  int field = 0;
  const self_named &foo(const self_named &x [[clang::lifetimebound]], bool which) const [[clang::lifetimebound]] {
    return which ? x : *this;
  }
};
} // namespace le
void good_ex3_both_anon_regions_self_is_anon_fixed() {
  const le::self_named a;
  const le::self_named b;
  sink(a.foo(b, true).field);
}

// case: bad ex1_return_one_existing_name_early_bound_in_struct
// ex1-return-one-existing-name-early-bound-in-struct.rs: `fn bar(&self, other: Foo) -> Foo<'a>` returning `other`,
// whose borrow the signature does not tie to `'a`.
namespace le {
struct named {
  toy::ref<int> s;
  named bar(named other, bool which) const { // expect: reloco-annotation
    if (which)
      return other;
    return *this;
  }
};
} // namespace le
void bad_ex1_return_one_existing_name_early_bound_in_struct() {
  const int i = 1;
  const le::named a{i};
  sink(a.bar(le::named{i}, true).s.get());
}

// case: bad mut_slice_struct_lifetime_transmute
// mut-slice-struct-lifetime-transmute.rs: `y` written through a reborrow of a local, then returned as `&'a T`.
namespace le {
template <typename T> struct head_struct {
  toy::ref<T> head;
};
template <typename T>
const T &transmute_struct(const T &x [[clang::lifetimebound]], const T &y) { // expect: reloco-annotation
  head_struct<T> out{x};
  {
    head_struct<T> &dst = out;
    dst.head = y;
  }
  return out.head.get();
}
} // namespace le
void bad_mut_slice_struct_lifetime_transmute() {
  const int a = 1;
  const int b = 2;
  sink(le::transmute_struct(a, b));
}
