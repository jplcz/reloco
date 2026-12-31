// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause
// Rule P7: who was given an allocator passes it on, and does not take memory from the default one.
//
// `try_create()`, a default constructor or an argument that is left out take the default allocator without a word.
// In a function that was given another one, a part of its data then comes from elsewhere: the arena is not all that is
// freed, the limit of a pool does not hold, and a kernel gets memory of the wrong kind.
//
// Rust:      `Vec::new_in(alloc)`; a collection hands its allocator on, and there is no other in reach by accident.
// Prevents:  CWE-770.
// Derived:   from the parameters of a function, the allocator that its object keeps, and what the called functions do;
//            reported only where the call could be given one.
// checks: reloco-surprise
#include <reloco/allocator.hpp>
#include <reloco/default_allocator.hpp>
#include <reloco/string.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <utility>

namespace p7 {

using reloco::allocator_ref;
using reloco::result;
using text = reloco::string;
using numbers = reloco::vector<int>;

result<numbers> made(std::size_t n, allocator_ref alloc RELOCO_LIFETIMEBOUND = reloco::default_allocator()) noexcept {
  return numbers::try_allocate(alloc, n);
}

// case: bad a_parameter_is_forgotten
result<numbers> by_factory(allocator_ref alloc) noexcept {
  (void)alloc;
  return numbers::try_create(4); // expect: reloco-surprise
}
result<numbers> by_argument(allocator_ref alloc) noexcept {
  (void)alloc;
  return made(4); // expect: reloco-surprise
}
result<text> by_constructor(allocator_ref alloc) noexcept {
  (void)alloc;
  text out; // expect: reloco-surprise
  if (auto r = out.try_append("x"); !r)
    return reloco::unexpected(r.error());
  return out;
}
result<numbers> by_name(allocator_ref alloc) noexcept {
  (void)alloc;
  return made(4, reloco::default_allocator()); // expect: reloco-surprise
}

// case: bad the_object_has_one
class journal {
public:
  explicit journal(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : lines_(alloc) {}
  result<numbers> copy() const noexcept {
    return numbers::try_create_from(lines_); // expect: reloco-surprise
  }

private:
  numbers lines_;
};
class forgetful {
public:
  explicit forgetful(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : lines_(alloc) {} // expect: reloco-surprise
  [[nodiscard]] std::size_t size() const noexcept { return lines_.size() + names_.size(); }

private:
  numbers lines_;
  numbers names_;
};

// case: bad known_in_the_instantiation
template <typename C> result<C> collected(allocator_ref alloc) noexcept {
  (void)alloc;
  C out; // expect: reloco-surprise
  if (auto r = out.try_push_back(1); !r)
    return reloco::unexpected(r.error());
  return out;
}
result<numbers> collect(allocator_ref alloc) noexcept { return collected<numbers>(alloc); }

// case: good it_is_passed_on
result<numbers> passed(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
  numbers out(alloc);
  if (auto r = out.try_push_back(1); !r)
    return reloco::unexpected(r.error());
  return made(4, alloc);
}

// case: good nobody_gave_one
result<numbers> free_choice() noexcept { return numbers::try_create(4); }

// case: good filled_from_the_allocator
struct entry { // takes no allocator: what it is filled with has one
  numbers data{};
};
result<entry> filled(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
  entry e;
  auto data = numbers::try_allocate(alloc, 4);
  if (!data)
    return reloco::unexpected(data.error());
  e.data = std::move(*data);
  return e;
}

} // namespace p7
