// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B3: a borrow may not be used after the object it borrows is destroyed: at the end of its scope, at the end
// of the full expression for a temporary, or when its owner frees it.
//
// Rust:      "`x` does not live long enough", "temporary value dropped while borrowed".
// Prevents:  use after scope, use after free.
// Derived:   scopes and temporaries from the code; what a value borrows from how it was made.
//
// An outlives error may be reported where the borrow is created or where it is used (@dies groups both).

#include "rules.hpp"
#include "toy.hpp"

using rules::sink;

// case: bad pointer_to_inner_scope run
void bad_pointer_to_inner_scope() {
  const toy::str *p = nullptr;
  {
    const toy::str s(40);
    p = &s; // expect: reloco-borrow @dies
  }
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink((*p)[0]);
  } // expect: reloco-borrow @dies
}

// case: good pointer_within_scope run
void good_pointer_within_scope() {
  const toy::str s(40);
  const toy::str *p = &s;
  RULES_UNSAFE("p points to s, which is alive") { sink((*p)[0]); }
}

// case: bad reference_to_temporary_member run
namespace b3_temp {
struct box {
  toy::vec<int> items;
  box() { items.push(1); }
  const toy::vec<int> &get() const { return items; }
};
} // namespace b3_temp
void bad_reference_to_temporary_member() {
  const toy::vec<int> &v = b3_temp::box().get(); // expect: reloco-borrow @dies
  sink(v[0]);                                    // expect: reloco-borrow @dies
}

// case: bad c_str_of_temporary run
void bad_c_str_of_temporary() {
  const char *p = toy::str(40).c_str(); // expect: reloco-borrow @dies
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink(p[0]);
  } // expect: reloco-borrow @dies
}

// case: good temporary_used_in_full_expression run
void good_temporary_used_in_full_expression() {
  RULES_UNSAFE("the temporary lives to the end of the full expression") { sink(*toy::str(40).c_str()); }
}

// case: bad view_of_vector_in_inner_scope run
void bad_view_of_vector_in_inner_scope() {
  toy::span<int> s;
  {
    toy::vec<int> v;
    v.push(1);
    s = toy::span<int>(v); // expect: reloco-borrow @dies
  }
  sink(s[0]); // expect: reloco-borrow @dies
}

// case: bad struct_field_outlives_target run
namespace b3_field {
struct cursor {
  const toy::str *at = nullptr;
};
} // namespace b3_field
void bad_struct_field_outlives_target() {
  b3_field::cursor c;
  {
    const toy::str s(40);
    RULES_UNSAFE("assumes the pointer stays valid: the borrow check shows it does not") {
      c.at = &s; // expect: reloco-borrow @dies
    }
  }
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink((*c.at)[0]);
  } // expect: reloco-borrow @dies
}

// case: bad reference_member_to_temporary run
namespace b3_refmember {
struct holder {
  const toy::str &s;
  explicit holder(const toy::str &x) : s(x) {}
};
} // namespace b3_refmember
void bad_reference_member_to_temporary() {
  const b3_refmember::holder h(toy::str(40)); // expect: reloco-borrow @dies
  sink(h.s[0]);                               // expect: reloco-borrow @dies
}

// case: good reference_member_to_local run
void good_reference_member_to_local() {
  const toy::str text(40);
  const b3_refmember::holder h(text);
  sink(h.s[0]);
}

// case: bad loop_keeps_pointer_to_iteration_local run
void bad_loop_keeps_pointer_to_iteration_local() {
  const toy::str *last = nullptr;
  for (int i = 0; i < 2; ++i) {
    if (last)
      RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
        sink((*last)[0]);
      } // expect: reloco-borrow @dies
    const toy::str s(40);
    last = &s; // expect: reloco-borrow @dies
  }
}
