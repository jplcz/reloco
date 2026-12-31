// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file boxed_slice.hpp
 * @brief Fixed-size, allocator-backed owned array, matching Rust's
 * `Box<[T]>`.
 *
 * `boxed_slice<T>` owns exactly `size()` heap-allocated elements of `T`,
 * with no spare capacity and no ability to grow/shrink after construction
 * -- the allocation-free-of-slack counterpart to `vector<T>` (see
 * `vector.hpp`), exactly like Rust's `Box<[T]>` versus `Vec<T>`. Prefer
 * `boxed_slice<T>` over `vector<T>` once a collection's size is finalized
 * and it will be stored for a while: it never wastes capacity headroom
 * and is one word smaller (no separate capacity field).
 *
 * Construct via `try_allocate`/`try_create` (default-constructs every
 * element) or their `(count, value)` overloads (copy-constructs `value`
 * into every element), or convert an already-built `vector<T>` via
 * `try_from_vector` (Rust's `Vec::into_boxed_slice`), which moves each
 * element into an exactly-sized allocation and releases the source
 * vector's own (possibly larger) buffer.
 *
 * Move-only, checked/fallible/unsafe tri-tier element access matching
 * every other reloco container (see `docs/hardened-containers.md`).
 */

#include "construction_helpers.hpp"
#include "convert.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "int_ops.hpp"
#include "iterator.hpp"
#include "lifetime.hpp"
#include "relocatable.hpp"
#include "rvalue_safety.hpp"
#include "vector.hpp"

#include <cstddef>
#include <functional>
#include <type_traits>
#include <utility>

namespace reloco {

template <typename T> class RELOCO_OWNER boxed_slice {
public:
  using value_type = T;
  using size_type = std::size_t;

  RELOCO_GENERATE_STATIC_OWNING_ITERATORS(T, ptr_, size_)
  RELOCO_GENERATE_ITER()

  constexpr boxed_slice() noexcept = default;

  boxed_slice(const boxed_slice &) = delete;
  boxed_slice &operator=(const boxed_slice &) = delete;

  boxed_slice(boxed_slice &&other) noexcept : ptr_(other.ptr_), size_(other.size_), alloc_(other.alloc_) {
    other.ptr_ = nullptr;
    other.size_ = 0;
  }

  boxed_slice &operator=(boxed_slice &&other) noexcept {
    if (this != &other) {
      destroy();
      ptr_ = other.ptr_;
      size_ = other.size_;
      alloc_ = other.alloc_;
      other.ptr_ = nullptr;
      other.size_ = 0;
    }
    return *this;
  }

  ~boxed_slice() { destroy(); }

  /**
   * @brief Allocates room for @p count elements and default-constructs
   * each one, using @p alloc explicitly. Returns an empty (null, zero-size)
   * `boxed_slice` for `count == 0` without allocating.
   */
  [[nodiscard]] static result<boxed_slice> try_allocate(allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                        size_type count) noexcept {
    RELOCO_UNSAFE(
        "Allocates the block this owner will hold and constructs into it; a failure frees it before returning.") {
      static_assert(std::is_default_constructible_v<T>,
                    "try_allocate(alloc, count) requires T to be default-constructible; "
                    "use try_allocate(alloc, count, value) instead.");
      if (count == 0)
        return boxed_slice();

      const auto bytes = checked_mul(count, sizeof(T));
      if (!bytes)
        return reloco::unexpected(bytes.error());
      auto block = alloc.allocate(*bytes, alignof(T));
      if (!block)
        return reloco::unexpected(block.error());
      auto *ptr = static_cast<T *>(block->ptr);

      size_type constructed = 0;
      for (; constructed < count; ++constructed) {
        auto ctor_res = construction_helpers::try_construct<T>(alloc, ptr + constructed);
        if (!ctor_res) {
          for (size_type i = 0; i < constructed; ++i)
            ptr[i].~T();
          alloc.deallocate(ptr, count * sizeof(T));
          return reloco::unexpected(ctor_res.error());
        }
      }
      return boxed_slice(ptr, count, alloc);
    }
  }

  /**
   * @brief Allocates room for @p count elements and copy-constructs
   * @p value into each one, using @p alloc explicitly.
   */
  [[nodiscard]] static result<boxed_slice> try_allocate(allocator_ref alloc RELOCO_LIFETIMEBOUND, size_type count,
                                                        const T &value) noexcept {
    return try_allocate_aligned(alloc, count, value, alignof(T));
  }

  /**
   * @brief As `try_allocate(alloc, count, value)`, with the block aligned to @p alignment: memory another party maps
   * by pages (a guest's view of a device buffer), as Rust's `Box<[T]>` built from a `Layout` with a larger alignment.
   * `invalid_argument` unless @p alignment is a power of two of at least `alignof(T)`.
   */
  [[nodiscard]] static result<boxed_slice> try_allocate_aligned(allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                                size_type count, const T &value,
                                                                std::size_t alignment) noexcept {
    if (alignment < alignof(T) || (alignment & (alignment - 1)) != 0)
      return reloco::unexpected(error::invalid_argument);
    RELOCO_UNSAFE(
        "Allocates the block this owner will hold and constructs into it; a failure frees it before returning.") {
      if (count == 0)
        return boxed_slice();

      const auto bytes = checked_mul(count, sizeof(T));
      if (!bytes)
        return reloco::unexpected(bytes.error());
      auto block = alloc.allocate(*bytes, alignment);
      if (!block)
        return reloco::unexpected(block.error());
      auto *ptr = static_cast<T *>(block->ptr);

      size_type constructed = 0;
      for (; constructed < count; ++constructed) {
        auto ctor_res = construction_helpers::try_construct<T>(alloc, ptr + constructed, value);
        if (!ctor_res) {
          for (size_type i = 0; i < constructed; ++i)
            ptr[i].~T();
          alloc.deallocate(ptr, count * sizeof(T));
          return reloco::unexpected(ctor_res.error());
        }
      }
      return boxed_slice(ptr, count, alloc);
    }
  }

  /**
   * @brief Copy-constructs every element of @p items into a new `boxed_slice` using @p alloc. Empty input yields an
   * empty (null) slice without allocating.
   */
  [[nodiscard]] static result<boxed_slice> try_allocate_from(allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                             span<const T> items) noexcept {
    RELOCO_UNSAFE(
        "Allocates the block this owner will hold and constructs into it; a failure frees it before returning.") {
      if (items.empty())
        return boxed_slice();

      auto block = alloc.allocate(items.size() * sizeof(T), alignof(T));
      if (!block)
        return reloco::unexpected(block.error());
      auto *ptr = static_cast<T *>(block->ptr);

      size_type constructed = 0;
      for (; constructed < items.size(); ++constructed) {
        auto ctor_res = construction_helpers::try_construct<T>(alloc, ptr + constructed, items[constructed]);
        if (!ctor_res) {
          for (size_type i = 0; i < constructed; ++i)
            ptr[i].~T();
          alloc.deallocate(ptr, items.size() * sizeof(T));
          return reloco::unexpected(ctor_res.error());
        }
      }
      return boxed_slice(ptr, items.size(), alloc);
    }
  }

  /** @brief `try_allocate_from` using the default allocator. */
  [[nodiscard]] static result<boxed_slice> try_create_from(span<const T> items) noexcept {
    return try_allocate_from(default_allocator(), items);
  }

  /** @brief `try_allocate(default_allocator(), count)`. */
  [[nodiscard]] static result<boxed_slice> try_create(size_type count) noexcept {
    return try_allocate(default_allocator(), count);
  }

  /** @brief `try_allocate(default_allocator(), count, value)`. */
  [[nodiscard]] static result<boxed_slice> try_create(size_type count, const T &value) noexcept {
    return try_allocate(default_allocator(), count, value);
  }

  /**
   * @brief Rust `Vec::into_boxed_slice` equivalent: consumes @p v, moving
   * its elements into a freshly, exactly-sized allocation (dropping any
   * spare capacity `v` was holding) using `v`'s own allocator. Accepts any vector flavour (`vector`,
   * `sso_vector`, `inline_vector`, `outline_vector`, ...).
   */
  template <typename Base>
  [[nodiscard]] static result<boxed_slice> try_from_vector(detail::typed_vector_base<T, Base> &&v) noexcept {
    RELOCO_UNSAFE(
        "Allocates the block this owner will hold and constructs into it; a failure frees it before returning.") {
      static_assert(std::is_move_constructible_v<T>, "try_from_vector requires T to be move-constructible");
      const size_type count = v.size();
      if (count == 0)
        return boxed_slice();

      allocator_ref alloc = v.get_allocator();
      const auto bytes = checked_mul(count, sizeof(T));
      if (!bytes)
        return reloco::unexpected(bytes.error());
      auto block = alloc.allocate(*bytes, alignof(T));
      if (!block)
        return reloco::unexpected(block.error());
      auto *ptr = static_cast<T *>(block->ptr);

      for (size_type i = 0; i < count; ++i)
        new (static_cast<void *>(ptr + i)) T(std::move(v[i]));

      return boxed_slice(ptr, count, alloc);
    }
  }

  [[nodiscard]] constexpr size_type size() const noexcept { return size_; }

  /// Copies the elements into a new container of type @p Other (e.g. `vector<T>`), in memory of this slice's allocator.
  template <typename Other> [[nodiscard]] result<Other> try_convert_to() const noexcept {
    RELOCO_UNSAFE("ptr_ points to this slice's size_ elements") {
      return detail::copy_with<Other>(alloc_, span<const T>(ptr_, size_));
    }
  }
  [[nodiscard]] constexpr bool empty() const noexcept { return size_ == 0; }
  // The allocator is externally owned, not part of this object; the handle may outlive it.
  [[nodiscard]] constexpr allocator_ref get_allocator() const noexcept { return alloc_; }

  [[nodiscard]] T &operator[](size_type index) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(index < size_, "boxed_slice index out of bounds");
    RELOCO_UNSAFE("operator[] checks index < size_ before indexing ptr_, which holds size_ elements") {
      return ptr_[index];
    }
  }

  [[nodiscard]] const T &operator[](size_type index) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(index < size_, "boxed_slice index out of bounds");
    RELOCO_UNSAFE("operator[] checks index < size_ before indexing ptr_, which holds size_ elements") {
      return ptr_[index];
    }
  }

  [[nodiscard]] const T &operator[](size_type index) const && = delete;

  [[nodiscard]] result<T &> try_at(size_type index) & noexcept RELOCO_LIFETIMEBOUND {
    if (index >= size_)
      return reloco::unexpected(error::out_of_bounds);
    RELOCO_UNSAFE("index was checked against size_ above; ptr_ holds size_ elements") { return ptr_[index]; }
  }

  [[nodiscard]] result<const T &> try_at(size_type index) const & noexcept RELOCO_LIFETIMEBOUND {
    if (index >= size_)
      return reloco::unexpected(error::out_of_bounds);
    RELOCO_UNSAFE("index was checked against size_ above; ptr_ holds size_ elements") { return ptr_[index]; }
  }

  [[nodiscard]] RELOCO_UNSAFE("callers pass an index below size()") T &unsafe_at(size_type index) & noexcept
      RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("callers pass an index below size()") {
      RELOCO_DEBUG_ASSERT(index < size_, "boxed_slice index out of bounds");
      return ptr_[index];
    }
  }

  [[nodiscard]] RELOCO_UNSAFE("callers pass an index below size()") const T &unsafe_at(size_type index) const & noexcept
      RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("callers pass an index below size()") {
      RELOCO_DEBUG_ASSERT(index < size_, "boxed_slice index out of bounds");
      return ptr_[index];
    }
  }

  [[nodiscard]] RELOCO_UNSAFE("callers pass an index below size()") const T &unsafe_at(size_type index) const && =
      delete;

  [[nodiscard]] T &front() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!empty(), "boxed_slice is empty");
    RELOCO_UNSAFE("the slice was checked not to be empty, so ptr_[0] exists") { return ptr_[0]; }
  }

  [[nodiscard]] const T &front() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!empty(), "boxed_slice is empty");
    RELOCO_UNSAFE("the slice was checked not to be empty, so ptr_[0] exists") { return ptr_[0]; }
  }

  [[nodiscard]] const T &front() const && = delete;

  [[nodiscard]] T &back() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!empty(), "boxed_slice is empty");
    RELOCO_UNSAFE("the slice was checked not to be empty, so ptr_[size_ - 1] exists") { return ptr_[size_ - 1]; }
  }

  [[nodiscard]] const T &back() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!empty(), "boxed_slice is empty");
    RELOCO_UNSAFE("the slice was checked not to be empty, so ptr_[size_ - 1] exists") { return ptr_[size_ - 1]; }
  }

  [[nodiscard]] const T &back() const && = delete;

  [[nodiscard]] T *data() & noexcept RELOCO_LIFETIMEBOUND { return ptr_; }
  [[nodiscard]] const T *data() const & noexcept RELOCO_LIFETIMEBOUND { return ptr_; }

  [[nodiscard]] const T *data() const && = delete;

  /** @brief The elements as a slice (Rust's `Deref<Target = [T]>` for `Box<[T]>`). */
  [[nodiscard]] span<T> as_span() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("ptr_ holds size_ live elements, owned by this slice") { return span<T>(ptr_, size_); }
  }
  [[nodiscard]] span<const T> as_span() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("ptr_ holds size_ live elements, owned by this slice") { return span<const T>(ptr_, size_); }
  }
  [[nodiscard]] span<const T> as_span() const && = delete;

private:
  boxed_slice(T *ptr, size_type size, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : ptr_(ptr), size_(size), alloc_(alloc) {}

  void destroy() noexcept {
    RELOCO_UNSAFE("Ends what this owner holds, once: nothing refers to it afterwards.") {
      if (ptr_) {
        if constexpr (!std::is_trivially_destructible_v<T>)
          for (size_type i = 0; i < size_; ++i)
            ptr_[i].~T();
        alloc_.deallocate(ptr_, size_ * sizeof(T));
        ptr_ = nullptr;
        size_ = 0;
      }
    }
  }

  T *ptr_{nullptr};
  size_type size_{0};
  allocator_ref alloc_{};
};

/**
 * @brief `boxed_slice<T>` holds only a `T *`, a size, and an
 * `allocator_ref` -- none of which are self-referential -- so relocating
 * those bytes to a new address and abandoning the old one is always sound.
 */
template <typename T>
struct RELOCO_UNSAFE("it holds pointers to memory it owns or shares, sizes and an allocator reference: nothing refers "
                     "to its own address, so copying its bytes moves it")
    is_trivially_relocatable<boxed_slice<T>> : std::true_type {};

namespace detail {
template <typename T, typename Base> Base *vector_base_of(typed_vector_base<T, Base> *) noexcept;
template <typename T, typename V, typename = void> struct is_vector_of : std::false_type {};
template <typename T, typename V>
struct is_vector_of<T, V, std::void_t<decltype(vector_base_of<T>(std::declval<V *>()))>> : std::true_type {};
} // namespace detail

/** @brief `try_from<boxed_slice<T>>(std::move(vec))` for any vector flavour of `T`, via `try_from_vector`. */
template <typename T, typename V>
struct try_from_traits<boxed_slice<T>, V, std::enable_if_t<detail::is_vector_of<T, V>::value>> {
  static result<boxed_slice<T>> convert(V &&v) noexcept { return boxed_slice<T>::try_from_vector(std::move(v)); }
};

} // namespace reloco
