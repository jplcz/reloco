// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C6: a class that releases a resource in its destructor may not be copied by the compiler's memberwise copy:
// its copy operations are deleted or written to duplicate the resource, and its move operations leave the source
// without it.
//
// Rust:      a Drop type cannot be Copy (E0184); Clone is written by hand; a moved-from value is never dropped. The
//            raw allocation and release are unsafe code, as in Rust.
// Prevents:  double free and use after free through two objects that both own one resource.
// Derived:   from the destructor body (it releases a member) and the copy and move operations the class has.

#include "rules.hpp"

#include <reloco/lifetime.hpp>

#include <utility>

using rules::sink;

// case: bad implicitly_copyable_owner run
namespace c6_owner {
class RELOCO_OWNER buffer { // expect: reloco-borrow
public:
  buffer() { RULES_UNSAFE("data_ is released once, by the destructor") { data_ = new int[16](); } }
  ~buffer() { RULES_UNSAFE("data_ is null or the array the constructor allocated") { delete[] data_; } }
  int first() const { RULES_UNSAFE("data_ holds 16 ints") { return data_[0]; } }

private:
  int *data_ = nullptr;
};
} // namespace c6_owner
void bad_implicitly_copyable_owner() {
  c6_owner::buffer a;
  {
    const c6_owner::buffer b = a; // the copy owns the same array and frees it here
    sink(b.first());
  }
  sink(a.first());
}

// case: good move_only_owner run
namespace c6_owner_ok {
class RELOCO_OWNER buffer {
public:
  buffer() { RULES_UNSAFE("data_ is released once, by the destructor") { data_ = new int[16](); } }
  buffer(const buffer &) = delete;
  buffer &operator=(const buffer &) = delete;
  buffer(buffer &&o) noexcept : data_(std::exchange(o.data_, nullptr)) {}
  buffer &operator=(buffer &&o) noexcept {
    std::swap(data_, o.data_);
    return *this;
  }
  ~buffer() { RULES_UNSAFE("data_ is null or the array the constructor allocated") { delete[] data_; } }
  int first() const { RULES_UNSAFE("data_ holds 16 ints") { return data_[0]; } }

private:
  int *data_ = nullptr;
};
} // namespace c6_owner_ok
void good_move_only_owner() {
  c6_owner_ok::buffer a;
  c6_owner_ok::buffer b = std::move(a);
  sink(b.first());
}

// case: bad move_leaves_source_owning run
namespace c6_move {
class RELOCO_OWNER buffer {
public:
  buffer() { RULES_UNSAFE("data_ is released once, by the destructor") { data_ = new int[16](); } }
  buffer(const buffer &) = delete;
  buffer &operator=(const buffer &) = delete;
  buffer(buffer &&o) noexcept : data_(o.data_) {} // expect: reloco-borrow
  buffer &operator=(buffer &&) = delete;
  ~buffer() { RULES_UNSAFE("data_ is null or the array the constructor allocated") { delete[] data_; } }
  int first() const { RULES_UNSAFE("data_ holds 16 ints") { return data_[0]; } }

private:
  int *data_ = nullptr;
};
} // namespace c6_move
void bad_move_leaves_source_owning() {
  c6_move::buffer a;
  {
    c6_move::buffer b = std::move(a);
    sink(b.first());
  }
}
