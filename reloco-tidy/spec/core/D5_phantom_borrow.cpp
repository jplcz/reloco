// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule D5: a class declared a phantom borrow (RELOCO_PHANTOM_BORROW) stores nothing, yet borrows what its
// constructor takes by reference, as Rust's PhantomData<&'a T> does. A handle to a resource that is not memory (a
// descriptor number, a kernel handle) keeps one to borrow the object that owns the resource, so the handle cannot
// outlive its owner; built without an owner it borrows nothing.
//
// Rust:      struct BorrowedFd<'fd> { fd: RawFd, _phantom: PhantomData<&'fd OwnedFd> }.
// Prevents:  a handle to a closed descriptor or a released kernel object, reached through a copy kept too long.
// Declared:  [[clang::annotate("reloco_phantom_borrow")]] on the class (reloco::phantom_borrow<T>).

// checks: reloco-borrow,reloco-annotation

#include "rules.hpp"

using rules::sink;

#define D5_PHANTOM [[clang::annotate("reloco_phantom_borrow")]]

namespace d5 {
template <typename T> class [[gsl::Pointer]] D5_PHANTOM phantom {
public:
  constexpr phantom() noexcept = default;
  constexpr explicit phantom(const T &owner [[clang::lifetimebound]]) noexcept { (void)owner; }
};

class owned_handle;

// A borrowed handle: a number, and the owner it came from.
class [[gsl::Pointer]] handle {
public:
  static handle standard() noexcept { return handle(2); }
  [[nodiscard]] int raw() const noexcept { return id_; }

private:
  friend class owned_handle;
  explicit handle(int id) noexcept : id_(id) {}
  handle(int id, const owned_handle &owner [[clang::lifetimebound]]) noexcept : id_(id), owner_(owner) {}

  int id_;
  phantom<owned_handle> owner_{};
};

// Owns a handle number, released by the destructor.
class owned_handle {
public:
  explicit owned_handle(int id) noexcept : id_(id) {}
  owned_handle(const owned_handle &) = delete;
  owned_handle &operator=(const owned_handle &) = delete;
  ~owned_handle() { id_ = -1; }

  [[nodiscard]] handle borrow() const noexcept [[clang::lifetimebound]] { return handle(id_, *this); }

private:
  int id_;
};
} // namespace d5

// case: bad handle_outlives_its_owner
void bad_handle_outlives_its_owner() {
  d5::handle h = d5::handle::standard();
  {
    const d5::owned_handle owner(5);
    h = owner.borrow(); // expect: reloco-borrow
  }
  sink(h.raw());
}

// case: good handle_used_while_its_owner_lives
void good_handle_used_while_its_owner_lives() {
  const d5::owned_handle owner(5);
  const d5::handle h = owner.borrow();
  sink(h.raw());
}

// case: good handle_without_an_owner_borrows_nothing
d5::handle good_handle_without_an_owner_borrows_nothing() {
  const d5::handle h = d5::handle::standard();
  return h;
}

// case: bad handle_returned_from_a_local_owner
d5::handle bad_handle_returned_from_a_local_owner() {
  const d5::owned_handle owner(5);
  return owner.borrow(); // expect: reloco-borrow
}
