// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file vector_base.hpp
 * @brief Shared, type-erased implementation backing `vector<T>`,
 * `inline_vector<T, Capacity>`, `sso_vector<T, InlineCapacity>`, and
 * `outline_vector<T>`.
 *
 * `vector_base.hpp` factors out every storage-management primitive the
 * four vector flavors need -- growth, resize, insert/erase, retain/dedup,
 * move construction/assignment (where supported), destruction -- into a
 * single type-erased engine driven by a per-`T` `vector_operations`
 * function-pointer table (`get_operations_for<T>()`), so the four public
 * headers (`vector.hpp`, `inline_vector.hpp`, `sso_vector.hpp`,
 * `outline_vector.hpp`) only need to declare thin, strongly-typed wrappers
 * rather than re-implementing the same logic four times over.
 *
 * The design has two layers:
 *
 * - `unowned_vector_base`/`heap_vector_base`/`inline_vector_base`/
 *   `mixed_vector_base`/`outline_vector_base`: untyped storage policies
 *   holding a `void*`/`size_t size_`/`size_t cap_` triple (plus,
 *   respectively, nothing extra, an `allocator_ref`, an inline capacity,
 *   both, or a caller-owned capacity). Each policy knows only how to
 *   grow/shrink/move its *own* storage kind; all per-element logic is
 *   forwarded through the `vector_operations` table so these bases never
 *   need to know `T`.
 * - `typed_vector_base<T, Base>`: the strongly-typed layer derived classes
 *   (`vector<T>`, `inline_vector<T, Capacity>`, `sso_vector<T,
 *   InlineCapacity>`, `outline_vector<T>`) actually inherit from. It
 *   reintroduces `T`-aware member types (`iterator`, `reference`, ...) and
 *   the full public `try_*`/checked/`unsafe_*` mutation and access surface,
 *   delegating every operation straight through to the untyped `Base`
 *   policy plus `metadata_for<T>`.
 *
 * `vector_operations` resolves, per function pointer and per `T`, to either
 * `trivial_operator_set`'s `memcpy`/`memset`-based implementations (for
 * trivially destructible/relocatable/copyable `T`) or a compiler-generated
 * closure that loops element-by-element through `construction_helpers`
 * (see `construction_helpers.hpp`), exactly mirroring the tiered dispatch
 * `construction_helpers` itself uses for individual elements.
 *
 * `type_metadata`/`metadata_for<T>` -- the per-`T` size/alignment/
 * triviality facts `vector_operations`' bodies are parameterized over --
 * live in `type_metadata.hpp` rather than here: they describe `T` alone,
 * with nothing specific to *contiguous array* storage, so a future
 * type-erased engine for a node- or bucket-based container (map, list, ...)
 * can reuse `type_metadata` as-is instead of duplicating it.
 *
 * The *per-element* construct/clone/destroy/relocate dispatch itself --
 * tiered through `construction_helpers` for non-trivial `T` -- similarly
 * lives in its own header, `type_operations.hpp`, as `type_operations`/
 * `get_type_operations_for<T>()`: `vector_operations`'s non-trivial range
 * resolvers below loop over that single-element table rather than
 * duplicating the tiered dispatch inline, so the same logic is shared with
 * any future node- or bucket-based container engine instead of being
 * rewritten per engine. Only the *trivial* range fast path
 * (`trivial_operator_set`, whole-range `memcpy`/`memset`) stays specific
 * to this header -- looping a single-element operation once per index
 * would be strictly slower than one range-wide `memcpy` for trivial `T`.
 *
 * Like `flat_container_base.hpp`, this is deliberately not public API: it
 * lives in `reloco::detail` and is included only by the four vector
 * headers, guarded on `RELOCO_SHARED_PROVIDE_DEFINITIONS` for its
 * out-of-line `vector_base.ipp` bodies exactly like `heap_allocator.hpp`/
 * `error_std.hpp` guard theirs (see `docs/shared-library.md`).
 */

#include "../construction_helpers.hpp"
#include "../contiguous_iterator.hpp"
#include "../error.hpp"
#include "../function_ref.hpp"
#include "../int_ops.hpp"
#include "../iterator.hpp"
#include "../reloco_extern.hpp"
#include "type_metadata.hpp"
#include "type_operations.hpp"

#include "../lifetime.hpp"
#include "../range.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <tuple>
#include <type_traits>
#include <utility>

namespace reloco {

namespace detail {

/**
 * @brief Per-`T` table of type-erased element operations the untyped
 * `*_base` classes call through instead of knowing `T` directly; resolved
 * once at compile time by `get_operations_for<T>()`.
 */
struct RELOCO_EXPORT vector_operations {
  /// @brief Destroy element range
  RELOCO_UNSAFE("callers pass data holding live elements of the type described by type at [from, to)")
  void (*destroy_range)(const type_metadata &type, void *data, std::size_t from, std::size_t to) noexcept;
  /// @brief Clone element range using fallible clone
  RELOCO_UNSAFE("callers pass src holding size live elements and dest with room for size uninitialized ones, of the "
                "type described by type")
  result<void> (*clone_range)(const type_metadata &type, const void *src, void *dest, std::size_t size,
                              allocator_ref alloc) noexcept;
  /// @brief Copy (if value is not nullptr) or default-construct range
  RELOCO_UNSAFE("callers pass data with uninitialized room at [from, to) and value_ptr null or pointing at a live "
                "element, of the type described by type")
  result<void> (*copy_construct_range)(const type_metadata &type, allocator_ref alloc, void *data, std::size_t from,
                                       std::size_t to, const void *value_ptr) noexcept;
  /// @brief Move elements where to < from
  RELOCO_UNSAFE("callers pass from holding count live elements and to with room for count, of the type described by "
                "type; the ranges may overlap only as the move direction allows")
  void (*move_range)(const type_metadata &type, void *to, const void *from, std::size_t count);
  /// @brief Move elements where to > from
  RELOCO_UNSAFE("callers pass from holding count live elements and to with room for count, of the type described by "
                "type; the ranges may overlap only as the move direction allows")
  void (*move_range_up)(const type_metadata &type, void *to, const void *from, std::size_t count);
};

/**
 * @brief `memcpy`/`memset`-based `vector_operations` bodies shared by every
 * trivially destructible/relocatable/copyable `T`, avoiding a
 * per-element loop entirely.
 */
struct RELOCO_EXPORT trivial_operator_set {
  RELOCO_UNSAFE("callers pass src holding size live elements and dest with room for size uninitialized ones, of the "
                "type described by type")
  RELOCO_API static result<void> clone_range(const type_metadata &type, const void *src, void *dest, std::size_t size,
                                             allocator_ref alloc) noexcept;
  RELOCO_UNSAFE("callers pass data with uninitialized room at [from, to) and value_ptr null or pointing at a live "
                "element, of the type described by type")
  RELOCO_API static result<void> copy_construct_range(const type_metadata &type, allocator_ref alloc, void *data,
                                                      std::size_t from, std::size_t to, const void *value_ptr) noexcept;
  RELOCO_UNSAFE("callers pass from holding count live elements and to with room for count, of the type described by "
                "type; the ranges may overlap only as the move direction allows")
  RELOCO_API static void move_range(const type_metadata &type, void *to, const void *from, std::size_t count);
  RELOCO_UNSAFE("callers pass from holding count live elements and to with room for count, of the type described by "
                "type; the ranges may overlap only as the move direction allows")
  RELOCO_API static void move_range_up(const type_metadata &type, void *to, const void *from, std::size_t count);
};

#if defined(_WIN32) && defined(RELOCO_SHARED) && !defined(RELOCO_SHARED_BUILD)
/**
 * @brief Module-local forwarders to `trivial_operator_set`, used by the `constexpr` operation tables.
 *
 * On Windows the address of a `dllimport` function is not a constant expression, so a consumer of a `RELOCO_SHARED`
 * DLL cannot put `&trivial_operator_set::clone_range` in a `constexpr vector_operations`. The address of an inline
 * forwarder is constant; the body still runs in the DLL.
 */
struct trivial_operator_ref {
  RELOCO_UNSAFE("callers pass src holding size live elements and dest with room for size uninitialized ones, of the "
                "type described by type")
  static result<void> clone_range(const type_metadata &type, const void *src, void *dest, std::size_t size,
                                  allocator_ref alloc) noexcept {
    return trivial_operator_set::clone_range(type, src, dest, size, alloc);
  }
  RELOCO_UNSAFE("callers pass data with uninitialized room at [from, to) and value_ptr null or pointing at a live "
                "element, of the type described by type")
  static result<void> copy_construct_range(const type_metadata &type, allocator_ref alloc, void *data, std::size_t from,
                                           std::size_t to, const void *value_ptr) noexcept {
    return trivial_operator_set::copy_construct_range(type, alloc, data, from, to, value_ptr);
  }
  RELOCO_UNSAFE("callers pass from holding count live elements and to with room for count, of the type described by "
                "type; the ranges may overlap only as the move direction allows")
  static void move_range(const type_metadata &type, void *to, const void *from, std::size_t count) {
    trivial_operator_set::move_range(type, to, from, count);
  }
  RELOCO_UNSAFE("callers pass from holding count live elements and to with room for count, of the type described by "
                "type; the ranges may overlap only as the move direction allows")
  static void move_range_up(const type_metadata &type, void *to, const void *from, std::size_t count) {
    trivial_operator_set::move_range_up(type, to, from, count);
  }
};
#else
/// @brief `trivial_operator_set` itself wherever its member addresses are constant expressions.
using trivial_operator_ref = trivial_operator_set;
#endif

inline constexpr vector_operations operations_for_trivial = {
    nullptr,
    &trivial_operator_ref::clone_range,
    &trivial_operator_ref::copy_construct_range,
    &trivial_operator_ref::move_range,
    &trivial_operator_ref::move_range_up,
};

/**
 * @brief Whether elements described by `type`/`operations` can be relocated
 * (memcpy-relocatable or move-constructible). `false` for pinned types, whose
 * `move_range`/`move_range_up` are null; growth, insertion and erase-shifts
 * on them report `error::unsupported_operation`.
 */
RELOCO_UNSAFE("callers pass null or the operations table of an element type described by type")
[[nodiscard]] inline bool can_relocate(const vector_operations *operations, const type_metadata &type) noexcept {
  RELOCO_UNSAFE("callers pass null or the operations table of an element type described by type") {
    return type.is_trivially_relocatable() || (operations->move_range && operations->move_range_up);
  }
}

// The four non-trivial range resolvers below all loop over
// `get_type_operations_for<T>()`'s single-element function pointers rather
// than re-implementing per-element tiered construction/cloning/destruction
// dispatch inline: that dispatch is written exactly once, in
// `type_operations.hpp`, and shared with any other type-erased container
// engine (e.g. a future map/list) that needs the same per-element facts.
// The *trivial* range fast path (`trivial_operator_set`, below) is
// deliberately not rebuilt on top of `type_operations` -- one whole-range
// `memcpy`/`memset` is strictly cheaper than looping a single-element
// function pointer once per index.

template <typename T, typename = void> struct destroy_range_resolver {
  static constexpr auto get() noexcept {
    if constexpr (!std::is_trivially_destructible_v<T>) {
      return [](const type_metadata &type, void *data, std::size_t from, std::size_t to) noexcept {
        constexpr const type_operations *ops = get_type_operations_for<T>();
        RELOCO_UNSAFE("this fills an unsafe vector_operations entry, whose callers pass storage of T with live "
                      "elements in the range they name") {
          T *ptr = static_cast<T *>(data);
          for (std::size_t i = from; i < to; ++i) {
            ops->destroy_one(type, ptr + i);
          }
        }
      };
    } else {
      return nullptr;
    }
  }
};

template <typename T, typename = void> struct clone_range_resolver {
  static constexpr auto get() noexcept {
    if constexpr (std::is_trivially_copyable_v<T>) {
      return &trivial_operator_ref::clone_range;
    } else if constexpr (is_try_cloneable_v<T>) {
      return [](const type_metadata &type, const void *src, void *dest, std::size_t size,
                allocator_ref alloc) noexcept -> result<void> {
        constexpr const type_operations *ops = get_type_operations_for<T>();
        RELOCO_UNSAFE("this fills an unsafe vector_operations entry, whose callers pass storage of T with live "
                      "elements in the range they name") {
          const T *s = static_cast<const T *>(src);
          T *d = static_cast<T *>(dest);
          std::size_t cloned = 0;
          for (std::size_t i = 0; i < size; ++i) {

            auto elem_res = ops->clone_one(type, alloc, d + i, s + i);
            if (!elem_res) {
              // destroy_one is nullptr for trivially destructible T, so this
              // check is needed; GCC 11/12 only sees the non-null instantiation
              // and wrongly warns (-Waddress).
              RELOCO_BEGIN_SUPPRESS_GCC_ADDRESS_FALSE_POSITIVE;

              if (ops->destroy_one) {
                for (std::size_t j = 0; j < cloned; ++j) {
                  ops->destroy_one(type, d + j);
                }
              }

              RELOCO_END_SUPPRESS_GCC_ADDRESS_FALSE_POSITIVE;
              return reloco::unexpected(elem_res.error());
            }
            ++cloned;
          }
          return {};
        }
      };
    } else {
      return static_cast<decltype(&trivial_operator_ref::clone_range)>(nullptr);
    }
  }
};

template <typename T> struct copy_construct_range_resolver {
  static constexpr auto get() noexcept {
    if constexpr (std::is_trivially_copyable_v<T> && is_zero_by_default<T>) {
      return &trivial_operator_ref::copy_construct_range;
    } else {
      return [](const type_metadata &type, allocator_ref alloc, void *data, std::size_t from, std::size_t to,
                const void *value_ptr) noexcept -> result<void> {
        constexpr const type_operations *ops = get_type_operations_for<T>();
        RELOCO_UNSAFE("this fills an unsafe vector_operations entry, whose callers pass storage of T with live "
                      "elements in the range they name") {
          T *ptr = static_cast<T *>(data);
          std::size_t constructed = from;
          for (std::size_t i = from; i < to; ++i) {

            auto ctor_res = ops->copy_construct_one(type, alloc, ptr + i, value_ptr);
            if (!ctor_res) {
              // Same -Waddress false positive as in clone_range above: the null
              // check is required for trivially destructible T.
              RELOCO_BEGIN_SUPPRESS_GCC_ADDRESS_FALSE_POSITIVE;

              if (ops->destroy_one) {
                // GCC (13/14/15) can misanalyze this rollback loop's trip count
                // as huge under -O3, treating an unreachable overflow of
                // `constructed` as possible -- see lifetime.hpp for the full
                // rationale behind this suppression.
                RELOCO_BEGIN_SUPPRESS_GCC_BOUNDS_FALSE_POSITIVE;
                for (std::size_t j = from; j < constructed; ++j) {
                  ops->destroy_one(type, ptr + j);
                }
                RELOCO_END_SUPPRESS_GCC_BOUNDS_FALSE_POSITIVE;
              }

              RELOCO_END_SUPPRESS_GCC_ADDRESS_FALSE_POSITIVE;
              return reloco::unexpected(ctor_res.error());
            }
            ++constructed;
          }
          return {};
        }
      };
    }
  }
};

// Resolver for forward move/relocate range
template <typename T> struct move_range_resolver {
  static constexpr auto get() noexcept {
    if constexpr (is_trivially_relocatable_v<T>) {
      return &trivial_operator_ref::move_range;
    } else if constexpr (!std::is_move_constructible_v<T>) {
      // Pinned types cannot be relocated; callers report unsupported_operation.
      return static_cast<decltype(&trivial_operator_ref::move_range)>(nullptr);
    } else {
      return [](const type_metadata &type, void *to, const void *from, std::size_t count) noexcept {
        constexpr const type_operations *ops = get_type_operations_for<T>();
        RELOCO_UNSAFE("this fills an unsafe vector_operations entry, whose callers pass storage of T with live "
                      "elements in the range they name") {
          T *d = static_cast<T *>(to);
          const T *s = static_cast<const T *>(from);
          for (std::size_t i = 0; i < count; ++i) {
            ops->relocate_one(type, d + i, s + i);
          }
        }
      };
    }
  }
};

// Resolver for backward move/relocate range (used when regions overlap upwards)
template <typename T> struct move_range_up_resolver {
  static constexpr auto get() noexcept {
    if constexpr (is_trivially_relocatable_v<T>) {
      return &trivial_operator_ref::move_range_up;
    } else if constexpr (!std::is_move_constructible_v<T>) {
      // Pinned types cannot be relocated; callers report unsupported_operation.
      return static_cast<decltype(&trivial_operator_ref::move_range_up)>(nullptr);
    } else {
      return [](const type_metadata &type, void *to, const void *from, std::size_t count) noexcept {
        constexpr const type_operations *ops = get_type_operations_for<T>();
        RELOCO_UNSAFE("this fills an unsafe vector_operations entry, whose callers pass storage of T with live "
                      "elements in the range they name") {
          T *d = static_cast<T *>(to);
          const T *s = static_cast<const T *>(from);
          for (std::size_t i = count; i-- > 0;) {
            ops->relocate_one(type, d + i, s + i);
          }
        }
      };
    }
  }
};

template <typename T>
inline constexpr vector_operations vector_operations_for = {
    // 1. destroy_range: nullptr if trivially destructible, else loops get_type_operations_for<T>()->destroy_one
    destroy_range_resolver<T>::get(),

    // 2. clone_range: nullptr if not cloneable, trivial_operator_set if trivially copyable, else loops
    // get_type_operations_for<T>()->clone_one
    clone_range_resolver<T>::get(),

    // 3. copy_construct_range: trivial_operator_set if both copyable and default-constructible are trivial, else
    // loops get_type_operations_for<T>()->copy_construct_one
    copy_construct_range_resolver<T>::get(),

    // 4. move_range
    move_range_resolver<T>::get(),

    // 5. move_range_up
    move_range_up_resolver<T>::get(),
};

// Reused from `type_operations.hpp`: a range of `T` can take the whole-range
// `memcpy`/`memset` fast path under exactly the same condition that lets a
// single `T` take the shared `operations_for_trivial_element` table.
template <typename T> constexpr inline bool has_trivial_vector_ops = has_trivial_type_ops<T>;

template <typename T, typename = void> struct vector_operations_maker {
  static constexpr const vector_operations *make() noexcept {
    if constexpr (has_trivial_vector_ops<T>) {
      return &operations_for_trivial;
    } else {
      return &vector_operations_for<T>;
    }
  }
};

template <typename T1, typename T2>
struct vector_operations_maker<std::pair<T1, T2>,
                               std::enable_if_t<(has_trivial_vector_ops<T1> && has_trivial_vector_ops<T2>), void>> {
  static constexpr const vector_operations *make() noexcept { return &operations_for_trivial; }
};

/**
 * @brief Master dispatcher returning operations_for_trivial for fully POD types,
 * or vector_operations_for<T> with selective trivial backend routing for hybrid types.
 */
template <typename T> inline constexpr const vector_operations *get_operations_for() noexcept {
  return vector_operations_maker<T>::make();
}

/**
 * @brief Untyped core shared by every storage policy: a `void*`/`size_t
 * size_`/`size_t cap_` triple plus the `vector_operations` table, and every
 * `try_*_base` primitive (`try_reserve_base`, `try_resize_base`,
 * `try_insert_at_base`, `try_erase_at_base`, `retain_base`, `dedup_by_base`,
 * ...) that operates purely in terms of byte offsets and the operations
 * table, with no knowledge of `T` or of where the storage itself lives.
 */
class RELOCO_EXPORT unowned_vector_base {
protected:
  constexpr unowned_vector_base() noexcept {}

  constexpr unowned_vector_base(void *data, std::size_t size, std::size_t cap) noexcept
      : data_(data), size_(size), cap_(cap) {}

public:
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;

  ~unowned_vector_base() noexcept = default;

  unowned_vector_base(const unowned_vector_base &) = delete;
  unowned_vector_base &operator=(const unowned_vector_base &) = delete;
  unowned_vector_base(unowned_vector_base &&) = delete;
  unowned_vector_base &operator=(unowned_vector_base &&) = delete;

  [[nodiscard]] constexpr size_type size() const noexcept { return size_; }
  [[nodiscard]] constexpr size_type capacity() const noexcept { return cap_; }
  [[nodiscard]] constexpr bool empty() const noexcept { return size_ == 0; }

protected:
  // --- Base Engine Operations (Requiring explicit allocator_ref) ---

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  void destroy_elements_base(const vector_operations *operations, const type_metadata &type) const noexcept {
    RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type") {
      if (data_ && operations) {
        if (operations->destroy_range) {
          operations->destroy_range(type, data_, 0, size_);
        }
      }
    }
  }

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  [[nodiscard]] RELOCO_API result<void> try_reserve_base(const vector_operations *operations, allocator_ref alloc,
                                                         const type_metadata &type, std::size_t new_cap,
                                                         void *inline_storage, std::size_t max_inline,
                                                         std::size_t max_cap) noexcept;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  [[nodiscard]] RELOCO_API result<void> try_resize_base(const vector_operations *operations, allocator_ref alloc,
                                                        const type_metadata &type, std::size_t count,
                                                        const void *value_ptr, void *inline_storage,
                                                        std::size_t max_inline, std::size_t max_cap) noexcept;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  [[nodiscard]] RELOCO_API result<void> shrink_to_base(const vector_operations *operations, allocator_ref alloc,
                                                       const type_metadata &type, void *inline_storage,
                                                       std::size_t max_inline, std::size_t min_cap) noexcept;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  RELOCO_API result<void> try_pop_back_base(const vector_operations *operations, const type_metadata &type) noexcept;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  [[nodiscard]] RELOCO_API result<void> try_erase_at_base(const vector_operations *operations,
                                                          const type_metadata &type, std::size_t index) noexcept;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  RELOCO_API void retain_base(const vector_operations *operations, const type_metadata &type,
                              function_ref<bool(const void *)> pred) noexcept;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  RELOCO_API void dedup_by_base(const vector_operations *operations, const type_metadata &type,
                                function_ref<bool(const void *, const void *)> same) noexcept;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  [[nodiscard]] RELOCO_API result<void *> try_insert_at_base(const vector_operations *operations, allocator_ref alloc,
                                                             const type_metadata &type, std::size_t index,
                                                             function_ref<result<void>(void *dest)> construct_fn,
                                                             void *inline_storage, std::size_t max_inline,
                                                             std::size_t max_cap) noexcept RELOCO_LIFETIMEBOUND;

  void *data_ = nullptr;
  std::size_t size_ = 0;
  std::size_t cap_ = 0;
};

/**
 * @brief Storage policy backing `vector<T>`: an `allocator_ref`-owned heap
 * allocation with no inline capacity, growable without bound (up to
 * `max_capacity`).
 */
class RELOCO_EXPORT heap_vector_base : public unowned_vector_base {
protected:
  constexpr explicit heap_vector_base(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : alloc_(alloc) {}

  ~heap_vector_base() noexcept = default;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  RELOCO_API void destroy_elements(const vector_operations *operations, const type_metadata &type) noexcept;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  constexpr void move_construct_from_base(const vector_operations *, const type_metadata &,
                                          heap_vector_base &&other) noexcept {
    data_ = other.data_;
    size_ = other.size_;
    cap_ = other.cap_;
    alloc_ = other.alloc_;

    other.data_ = nullptr;
    other.size_ = 0;
    other.cap_ = 0;
  }

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  RELOCO_API void move_assign_from_base(const vector_operations *operations, const type_metadata &type,
                                        heap_vector_base &&other) noexcept;

  [[nodiscard]] static constexpr void *get_inline_storage() noexcept { return nullptr; }

public:
  [[nodiscard]] constexpr static bool is_inline() noexcept { return false; }

  [[nodiscard]] allocator_ref get_allocator() const noexcept { return alloc_; }

  [[nodiscard]] static constexpr std::size_t inline_capacity() noexcept { return 0; }

  [[nodiscard]] static constexpr std::size_t max_capacity(const type_metadata &mt) noexcept {
    return std::numeric_limits<size_t>::max() / mt.element_size;
  }

private:
  allocator_ref alloc_;
};

/**
 * @brief Storage policy backing `inline_vector<T, Capacity>`: a
 * fixed-capacity buffer embedded directly in the object, with no allocator
 * and a hard `Capacity` ceiling that growth beyond fails against.
 */
class RELOCO_EXPORT inline_vector_base : public unowned_vector_base {
protected:
  constexpr inline_vector_base(void *storage RELOCO_LIFETIMEBOUND, std::size_t capacity) noexcept
      : unowned_vector_base(storage, 0, capacity) {}

  ~inline_vector_base() noexcept = default;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  RELOCO_API void destroy_elements(const vector_operations *operations, const type_metadata &type) noexcept;

  // Uses `data_` directly as the destination since unowned_vector_base already points it to local storage!
  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  RELOCO_API void move_construct_from_base(const vector_operations *operations, const type_metadata &type,
                                           inline_vector_base &&other) noexcept;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  RELOCO_API void move_assign_from_base(const vector_operations *operations, const type_metadata &type,
                                        inline_vector_base &&other) noexcept;

  [[nodiscard]] constexpr void *get_inline_storage() noexcept RELOCO_LIFETIMEBOUND { return data_; }

public:
  [[nodiscard]] constexpr static bool is_inline() noexcept { return true; }

  // There's no real allocator with inline vector
  [[nodiscard]] static allocator_ref get_allocator() noexcept { return default_allocator(); }

  [[nodiscard]] std::size_t inline_capacity() const noexcept { return cap_; }

  [[nodiscard]] constexpr std::size_t max_capacity(const type_metadata &) const noexcept { return cap_; }
};

/**
 * @brief Storage policy backing `outline_vector<T>`: elements live in a
 * caller-supplied, caller-owned byte span bound once at construction --
 * never rebound, reallocated, or grown past that span's capacity. Unlike
 * every other storage policy here, `outline_vector_base` supports no move
 * (nor, transitively, relocation) at all: there is no well-defined way to
 * "steal" a borrowed span out from under whoever actually owns it, the way
 * `heap_vector_base` steals an owned heap pointer or `inline_vector_base`/
 * `mixed_vector_base` relocate an embedded buffer's contents into another
 * object's own embedded buffer.
 */
class RELOCO_EXPORT outline_vector_base : public unowned_vector_base {
protected:
  constexpr outline_vector_base(void *storage RELOCO_LIFETIMEBOUND, std::size_t capacity) noexcept
      : unowned_vector_base(storage, 0, capacity) {}

  ~outline_vector_base() noexcept = default;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  RELOCO_API void destroy_elements(const vector_operations *operations, const type_metadata &type) noexcept;

  [[nodiscard]] constexpr void *get_inline_storage() noexcept RELOCO_LIFETIMEBOUND { return data_; }

public:
  // The caller-supplied span is external, not embedded in *this.
  [[nodiscard]] constexpr static bool is_inline() noexcept { return false; }

  // There's no real allocator with an outline vector; nested fallible `T`
  // construction still needs one to forward to, exactly like inline_vector_base.
  [[nodiscard]] static allocator_ref get_allocator() noexcept { return default_allocator(); }

  [[nodiscard]] std::size_t inline_capacity() const noexcept { return cap_; }

  // The bound span's capacity is fixed for the lifetime of *this: growth past it
  // always fails with `error::capacity_exceeded`, never spills onto the heap.
  [[nodiscard]] constexpr std::size_t max_capacity(const type_metadata &) const noexcept { return cap_; }
};

/**
 * @brief Storage policy backing `sso_vector<T, InlineCapacity>`: starts
 * using an embedded inline buffer like `inline_vector_base`, but falls back
 * to an `allocator_ref`-owned heap allocation once `InlineCapacity` is
 * exceeded, mirroring `basic_string`'s small-string optimization.
 */
class RELOCO_EXPORT mixed_vector_base : public unowned_vector_base {
private:
  void *inline_storage_;
  std::size_t inline_capacity_;
  allocator_ref alloc_;

protected:
  constexpr mixed_vector_base(void *inline_storage RELOCO_LIFETIMEBOUND, std::size_t inline_capacity,
                              const allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : unowned_vector_base(inline_storage, 0, inline_capacity), inline_storage_(inline_storage),
        inline_capacity_(inline_capacity), alloc_(alloc) {}

  ~mixed_vector_base() noexcept = default; // Deallocation handled by typed/derived layer or custom cleanup helper

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  RELOCO_API void destroy_elements(const vector_operations *operations, const type_metadata &type) noexcept;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  RELOCO_API void move_construct_from_base(const vector_operations *operations, const type_metadata &type,
                                           mixed_vector_base &&other) noexcept;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  RELOCO_API void move_assign_from_base(const vector_operations *operations, const type_metadata &type,
                                        mixed_vector_base &&other) noexcept;

  [[nodiscard]] constexpr void *get_inline_storage() noexcept { return inline_storage_; }

public:
  [[nodiscard]] constexpr bool is_inline() const noexcept { return data_ == inline_storage_; }

  [[nodiscard]] allocator_ref get_allocator() const noexcept { return alloc_; }

  [[nodiscard]] std::size_t inline_capacity() const noexcept { return inline_capacity_; }

  [[nodiscard]] static constexpr std::size_t max_capacity(const type_metadata &mt) noexcept {
    return std::numeric_limits<size_t>::max() / mt.element_size;
  }
};

/**
 * @brief Strongly-typed layer `vector<T>`/`inline_vector<T, Capacity>`/
 * `sso_vector<T, InlineCapacity>`/`outline_vector<T>` actually derive from:
 * reintroduces `T`-aware member types and the full checked/`try_*`/
 * `unsafe_*` mutation and access surface (see
 * `docs/hardened-containers.md`), delegating every operation to the
 * untyped `Base` storage policy plus `metadata_for<T>`.
 */
template <typename T, typename Base> class RELOCO_EXPORT typed_vector_base : public Base {
public:
  using value_type = T;
  using allocator_type = allocator_ref;
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;
  using reference = T &;
  using const_reference = const T &;
  using pointer = T *;
  using const_pointer = const T *;

  RELOCO_BLOCK_RVALUE_ACCESS(T);
  RELOCO_GENERATE_DYNAMIC_CONTIGUOUS_ITERATORS(T, typed_vector_base, static_cast<T *>(this->data_), this->size())
  RELOCO_GENERATE_ITER()

protected:
  template <typename, typename> friend class typed_vector_base;

  // Forward constructors to the underlying Base policy
  template <typename... Args>
  constexpr explicit typed_vector_base(Args &&...args) noexcept : Base(std::forward<Args>(args)...) {}

  ~typed_vector_base() noexcept = default;

  static constexpr std::size_t not_aliased = static_cast<std::size_t>(-1);

  /// Index of `items.data()` within this vector's elements, or `not_aliased` if the span points elsewhere.
  [[nodiscard]] std::size_t own_offset_of(span<const T> items) const noexcept {
    if (this->empty()) {
      return not_aliased;
    }
    const std::less<const T *> before;
    const T *first = this->data();
    if (before(items.data(), first) || !before(items.data(), first + this->size())) {
      return not_aliased;
    }
    return static_cast<std::size_t>(items.data() - first);
  }

public:
  /**
   * @brief Ensures storage for at least @p new_cap elements, growing the
   * backing allocation if needed.
   */
  [[nodiscard]] result<void> try_reserve(size_type new_cap) & noexcept {
    RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type") {
      void *const inline_storage = Base::get_inline_storage(); // taken before the call lends *this
      return Base::try_reserve_base(detail::get_operations_for<T>(), Base::get_allocator(), metadata_for<T>, new_cap,
                                    inline_storage, Base::inline_capacity(),
                                    Base::max_capacity(detail::metadata_for<T>));
    }
  }

  /**
   * @brief Releases unused capacity back to the allocator, if supported.
   */
  [[nodiscard]] result<void> shrink_to_fit() & noexcept {
    RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type") {
      void *const inline_storage = Base::get_inline_storage(); // taken before the call lends *this
      return Base::shrink_to_base(detail::get_operations_for<T>(), Base::get_allocator(), metadata_for<T>,
                                  inline_storage, Base::inline_capacity(), 0);
    }
  }

  /**
   * @brief Releases capacity above the larger of `size()` and @p min_capacity (Rust's `Vec::shrink_to`); never
   * grows. Fails as `shrink_to_fit` does, leaving the vector unchanged.
   */
  [[nodiscard]] result<void> try_shrink_to(size_type min_capacity) & noexcept {
    RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type") {
      void *const inline_storage = Base::get_inline_storage(); // taken before the call lends *this
      return Base::shrink_to_base(detail::get_operations_for<T>(), Base::get_allocator(), metadata_for<T>,
                                  inline_storage, Base::inline_capacity(), min_capacity);
    }
  }

  // ---- mutation ----

  /**
   * @brief Constructs a new element in place at the end of the vector,
   * growing storage first if needed.
   * Completely flattened: storage management and error safety are delegated
   * to the type-erased base engine via `try_insert_at_base`.
   */
  template <typename... Args>
  [[nodiscard]] result<T &> try_emplace_back(Args &&...args) & noexcept RELOCO_LIFETIMEBOUND {
    // INLINED FAST PATH: Zero function calls, zero vtable jumps when capacity exists
    if (this->size_ < this->capacity())
      RELOCO_LIKELY {
        RELOCO_UNSAFE("size_ is below capacity, checked above: the slot at size_ is allocated and holds no element") {
          T *ptr = static_cast<T *>(this->data_) + this->size_;
          auto res = construction_helpers::try_construct<T>(this->get_allocator(), ptr, std::forward<Args>(args)...);
          if (!res)
            RELOCO_UNLIKELY { return reloco::unexpected(res.error()); }

          ++this->size_;
          return *ptr;
        }
      }

    // OUT-OF-LINE SLOW PATH: Capacity exhausted, fall back to base engine growth
    return try_emplace_back_slow(std::forward<Args>(args)...);
  }

  /**
   * @brief Appends a copy of @p value to the end of the vector.
   */
  [[nodiscard]] result<void> try_push_back(const T &value) & noexcept {
    auto res = try_emplace_back(value);
    return res ? result<void>{} : reloco::unexpected(res.error());
  }

  /**
   * @brief Appends a moved value to the end of the vector.
   */
  [[nodiscard]] result<void> try_push_back(T &&value) & noexcept {
    auto res = try_emplace_back(std::move(value));
    return res ? result<void>{} : reloco::unexpected(res.error());
  }

  /**
   * @brief Copies the elements into a new container of type @p Other (e.g. `vector<T>`, `sso_vector<T, N>`,
   * `boxed_slice<T>`), in memory of this container's allocator. `T` must be copy-constructible.
   */
  template <typename Other> [[nodiscard]] result<Other> try_convert_to() const noexcept {
    RELOCO_UNSAFE("data_ holds size() live elements of T") {
      return detail::copy_with<Other>(this->get_allocator(),
                                      span<const T>(static_cast<const T *>(this->data_), this->size()));
    }
  }

  /// `try_convert_to` using an explicit allocator (`Other::try_allocate_from`).
  template <typename Other> [[nodiscard]] result<Other> try_convert_to(allocator_ref alloc) const noexcept {
    return Other::try_allocate_from(alloc, span<const T>(static_cast<const T *>(this->data_), this->size()));
  }

  /**
   * @brief Appends copies of every element of @p items (`T` must be copy-constructible), in one pass after one
   * reserve (a memcpy for a trivially copyable `T`). On any failure (allocation, `error::capacity_exceeded` for a
   * fixed-capacity vector, or a fallible copy) the vector is unchanged. @p items may alias this vector's own
   * elements (Rust's `extend_from_within`).
   */
  [[nodiscard]] result<void> try_append(span<const T> items) & noexcept {
    static_assert(std::is_copy_constructible_v<T>, "appending a span requires a copy-constructible element type");
    if (items.empty()) {
      return {};
    }
    const std::size_t offset = own_offset_of(items);
    if (offset != not_aliased) {
      return try_append_within(offset, items.size());
    }
    if (auto res = this->try_reserve(this->size() + items.size()); !res) {
      return res;
    }
    RELOCO_UNSAFE("capacity for every item was reserved above, and items is not this vector's storage (checked)") {
      return append_reserved(items.data(), items.size());
    }
  }

private:
  // Copies @p count elements from @p from into the slots past size_, in one pass: a memcpy for a trivially
  // copyable T. A construction that fails destroys the copies made before it: the vector is as it was.
  RELOCO_UNSAFE("capacity for count more elements is reserved, and from..from+count are live elements that do not "
                "overlap the slots past size_")
  [[nodiscard]] result<void> append_reserved(const T *from, std::size_t count) & noexcept {
    RELOCO_UNSAFE("the caller's promise: the slots from size_ are allocated and empty, and from holds count elements") {
      T *const at = static_cast<T *>(this->data_) + this->size_;
      if constexpr (std::is_trivially_copyable_v<T>) {
        if (count > 0) {
          std::memcpy(static_cast<void *>(at), static_cast<const void *>(from), count * sizeof(T));
        }
        this->size_ += count;
      } else {
        const size_type old_size = this->size_;
        for (std::size_t i = 0; i < count; ++i) {
          auto res = construction_helpers::try_construct<T>(this->get_allocator(), at + i, from[i]);
          if (!res)
            RELOCO_UNLIKELY {
              truncate(old_size); // roll back
              return reloco::unexpected(res.error());
            }
          ++this->size_;
        }
      }
    }
    return {};
  }

  // Appends copies of @p count of this vector's own elements from @p start (Rust's `extend_from_within`). After the
  // reserve the storage stays put, and the copies go past size(), so source and destination do not overlap.
  [[nodiscard]] result<void> try_append_within(std::size_t start, std::size_t count) & noexcept {
    const auto size = checked_add<std::size_t>(this->size(), count);
    if (!size) {
      return reloco::unexpected(size.error());
    }
    if (auto res = this->try_reserve(*size); !res) {
      return res;
    }
    RELOCO_UNSAFE("start + count <= size() (the callers' ranges), and capacity for count more was reserved above") {
      return append_reserved(static_cast<const T *>(this->data_) + start, count);
    }
  }

public:
  /**
   * @brief Rust `Vec::extend_from_within` equivalent: appends copies of the elements selected by @p r
   * (`range{1, 3}`, `range_from{2}`, `range_full{}`, ...) to the end of this vector.
   *
   * Fails with `error::out_of_bounds`/`error::invalid_argument` for a bad range (see `resolve_range`) and with the
   * allocator's error if capacity cannot be reserved; in every failure case the vector is unchanged.
   */
  template <typename R, std::enable_if_t<is_range_bounds_v<R>, int> = 0>
  [[nodiscard]] result<void> try_extend_from_within(const R &r) & noexcept {
    auto resolved = resolve_range(r, this->size());
    if (!resolved) {
      return reloco::unexpected(resolved.error());
    }
    const auto sub = resolved.value();
    return try_append_within(sub.start, sub.end - sub.start);
  }

  /**
   * @brief Replaces the contents with copies of @p items. Capacity is reserved first, so allocation failure leaves
   * the vector unchanged. @p items may alias this vector (e.g. keeping only a sub-range of itself).
   */
  [[nodiscard]] result<void> try_assign(span<const T> items) & noexcept {
    static_assert(std::is_copy_constructible_v<T>, "assigning a span requires a copy-constructible element type");
    if (items.empty()) {
      this->clear();
      return {};
    }
    const std::size_t offset = own_offset_of(items);
    if (offset == not_aliased) {
      if (auto res = this->try_reserve(items.size()); !res) {
        return res;
      }
      this->clear();
      return try_append(items);
    }
    // Keep only the sub-range: drop what follows it, then what precedes it (one pass each).
    truncate(offset + items.size());
    return try_erase_range(0, offset);
  }

  /**
   * @brief Inserts copies of @p items before @p index. Capacity is reserved first, so on failure the vector is
   * unchanged (`error::out_of_bounds` if @p index > size()). @p items may alias this vector.
   */
  [[nodiscard]] result<void> try_insert_span(size_type index, span<const T> items) & noexcept {
    static_assert(std::is_nothrow_move_assignable_v<T> && std::is_nothrow_swappable_v<T>,
                  "inserting a span rotates elements and requires nothrow move-assignment and swap");
    if (index > this->size()) {
      return reloco::unexpected(error::out_of_bounds);
    }
    const size_type old_size = this->size();
    if (auto res = try_append(items); !res) {
      return res;
    }
    // The copies landed at the back; rotate them down to `index`.
    RELOCO_UNSAFE("index is at most old_size, checked above, and old_size is at most size(): every pointer stays "
                  "within the live elements") {
      T *first = static_cast<T *>(this->data_) + index;
      std::rotate(first, static_cast<T *>(this->data_) + old_size, static_cast<T *>(this->data_) + this->size());
    }
    return {};
  }

  /**
   * @brief Removes `count` elements starting at @p first in one pass (`error::out_of_bounds` if the range does not
   * fit). Surviving elements keep their relative order.
   */
  [[nodiscard]] result<void> try_erase_range(size_type first, size_type count) & noexcept {
    if (first > this->size() || count > this->size() - first) {
      return reloco::unexpected(error::out_of_bounds);
    }
    if (count == 0) {
      return {};
    }
    size_type position = 0;
    this->retain([&position, first, count](const T &) noexcept {
      const size_type here = position++;
      return here < first || here >= first + count;
    });
    return {};
  }

  /**
   * @brief Range flavour of `try_erase_range`: removes the elements selected by @p r (`range{1, 3}`, `range_from{2}`,
   * `range_full{}`, ...). A bad range fails as in `resolve_range` and leaves the vector unchanged.
   */
  template <typename R, std::enable_if_t<is_range_bounds_v<R>, int> = 0>
  [[nodiscard]] result<void> try_erase_range(const R &r) & noexcept {
    auto resolved = resolve_range(r, this->size());
    if (!resolved) {
      return reloco::unexpected(resolved.error());
    }
    return try_erase_range(resolved->start, resolved->end - resolved->start);
  }

  /**
   * @brief Rust `Vec::drain` equivalent: moves the elements selected by @p r out of this vector into a new
   * @p Container (anything with `try_reserve` and `try_push_back`, such as `vector<T>`), then removes them here.
   * Capacity is reserved first, so on any failure (bad range, allocation) the vector is unchanged.
   *
   * Unlike Rust's lazy iterator, the elements are removed eagerly: there is no half-drained state to leak if the
   * result is dropped. Iterate the returned container to consume them.
   */
  template <typename Container, typename R, std::enable_if_t<is_range_bounds_v<R>, int> = 0>
  [[nodiscard]] result<Container> try_drain(const R &r) & noexcept {
    static_assert(std::is_nothrow_move_constructible_v<T>, "drain requires a nothrow move-constructible element type");
    auto resolved = resolve_range(r, this->size());
    if (!resolved) {
      return reloco::unexpected(resolved.error());
    }
    const size_type first = resolved->start;
    const size_type count = resolved->end - resolved->start;
    auto out = detail::empty_with<Container>(this->get_allocator());
    if (auto reserved = out.try_reserve(count); !reserved) {
      return reloco::unexpected(reserved.error());
    }
    RELOCO_UNSAFE("resolve_range checked first + count against size(): every index read is a live element") {
      T *items = static_cast<T *>(this->data_);
      for (size_type i = 0; i < count; ++i) {

        if (auto pushed = out.try_push_back(std::move(items[first + i])); !pushed) {
          return reloco::unexpected(pushed.error());
        }
      }
      std::ignore = try_erase_range(first, count);
      return out;
    }
  }

  /**
   * @brief Rust `Vec::splice` equivalent (eager): replaces the elements selected by @p r with copies of @p items,
   * which may be shorter or longer than the range and may alias this vector. Capacity for the new elements is
   * reserved first, so on failure the vector is unchanged.
   */
  template <typename R, std::enable_if_t<is_range_bounds_v<R>, int> = 0>
  [[nodiscard]] result<void> try_splice(const R &r, span<const T> items) & noexcept {
    auto resolved = resolve_range(r, this->size());
    if (!resolved) {
      return reloco::unexpected(resolved.error());
    }
    // Insert after the range, then erase the range: the insert is the only step that can fail.
    if (auto res = try_insert_span(resolved->end, items); !res) {
      return res;
    }
    return try_erase_range(resolved->start, resolved->end - resolved->start);
  }

  /**
   * @brief Removes the element at @p index in O(1) by moving the last element into its place (order is not
   * preserved; Rust `Vec::swap_remove`). `error::out_of_bounds` if @p index is invalid.
   */
  [[nodiscard]] result<void> try_swap_remove(size_type index) & noexcept {
    static_assert(std::is_nothrow_swappable_v<T>, "swap_remove requires nothrow swap");
    if (index >= this->size()) {
      return reloco::unexpected(error::out_of_bounds);
    }
    RELOCO_UNSAFE("index is below size(), checked above") {
      T *items = static_cast<T *>(this->data_);
      if (index + 1 != this->size()) {
        using std::swap;
        swap(items[index], items[this->size() - 1]);
      }
      return try_pop_back();
    }
  }

  /** @brief Shortens the vector to @p new_length elements; no-op if it is already that short. */
  void truncate(size_type new_length) & noexcept {
    if (new_length >= this->size_) {
      return;
    }
    if constexpr (std::is_trivially_destructible_v<T>) {
      this->size_ = new_length;
    } else {
      RELOCO_UNSAFE("the slots below size_ hold live elements: each is destroyed once, last first, as size_ drops") {
        T *const base = static_cast<T *>(this->data_);
        while (this->size_ > new_length) {
          --this->size_;
          base[this->size_].~T();
        }
      }
    }
  }

  /**
   * @brief Removes the last element. Fails with `error::container_empty` if
   * the vector is empty.
   */
  [[nodiscard]] result<void> try_pop_back() & noexcept {
    RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type") {
      return Base::try_pop_back_base(detail::get_operations_for<T>(), metadata_for<T>);
    }
  }

  void pop_back() noexcept {
    RELOCO_ASSERT(!this->empty(), "Trying to pop back from empty container");
    std::ignore = try_pop_back();
  }

  // ---- capacity ----

  /**
   * @brief Resizes the vector to contain @p count elements, growing storage
   * first if needed.
   *
   * If @p count < size(), the trailing elements are destroyed. If @p count >
   * size(), each new slot is default-constructed. Requires `T` to be
   * default-constructible; use `try_resize(count, value)` to fill new
   * elements with a copy of @p value instead.
   *
   * When `T` is trivially default-constructible (so without default member
   * initializers), the newly added range is bulk zero-filled with a single
   * `std::memset` rather than looping a placement-new per element.
   */
  [[nodiscard]] result<void> try_resize(size_type count) & noexcept {
    static_assert(std::is_default_constructible_v<T>,
                  "try_resize(count) requires T to be default-constructible; use try_resize(count, value) instead.");
    RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type") {
      void *const inline_storage = Base::get_inline_storage(); // taken before the call lends *this
      return Base::try_resize_base(detail::get_operations_for<T>(), Base::get_allocator(), metadata_for<T>, count,
                                   nullptr, inline_storage, Base::inline_capacity(),
                                   Base::max_capacity(detail::metadata_for<T>));
    }
  }

  /**
   * @brief Resizes to @p count elements **without initializing** new ones (Rust `Vec::set_len` after
   * `reserve`, C++23's `resize_and_overwrite`). The new elements hold unspecified bytes: write every one of
   * them before reading it. Use it for buffers that are about to be overwritten anyway (received packets,
   * DMA (direct memory access) staging areas), where zero-filling first would only waste time.
   *
   * Only available when `T` is trivially default-constructible and trivially destructible, so no object is ever
   * left half-built and shrinking needs no destructor calls. Debug builds (no `NDEBUG`, or `RELOCO_DEBUG`) fill the
   * new elements with the byte 0xA5 so a read-before-write shows up in tests; release builds leave them untouched.
   * @return `error::allocation_failed` / `error::capacity_exceeded` if storage cannot grow; nothing changes then.
   */
  [[nodiscard]] RELOCO_UNSAFE("callers write every new element before reading it: the new elements are uninitialized")
      result<void> try_resize_for_overwrite(size_type count) & noexcept {
    static_assert(std::is_trivially_default_constructible_v<T> && std::is_trivially_destructible_v<T>,
                  "uninitialized resizing needs a trivially default-constructible, trivially destructible T");
    const size_type old_size = this->size();
    if (count > old_size) {
      if (auto res = try_reserve(count); !res) {
        return res;
      }
    }
    this->size_ = count;
#if !defined(NDEBUG) || defined(RELOCO_DEBUG)
    if (count > old_size) {
      RELOCO_UNSAFE("the slots from old_size to count were reserved above and hold no element yet: poisoning them "
                    "writes only owned bytes") {
        std::memset(static_cast<T *>(this->data_) + old_size, 0xA5, (count - old_size) * sizeof(T));
      }
    }
#endif
    return {};
  }

  /**
   * @brief Appends @p count uninitialized elements and returns a span over them for the caller to fill (see
   * `try_resize_for_overwrite` for the contract and restrictions). The span is valid until the vector grows,
   * shrinks or is destroyed.
   */
  [[nodiscard]] RELOCO_UNSAFE("callers write every new element before reading it: the new elements are uninitialized")
      result<span<T>> try_append_for_overwrite(size_type count) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("callers write every new element before reading it: the new elements are uninitialized") {
      const size_type old_size = this->size();
      if (count > static_cast<size_type>(-1) - old_size) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      if (auto res = try_resize_for_overwrite(old_size + count); !res) {
        return reloco::unexpected(res.error());
      }
      RELOCO_UNSAFE("the resize above made old_size + count live slots in data_") {
        return span<T>(static_cast<T *>(this->data_), old_size + count).subspan(old_size);
      }
    }
  }

  /**
   * @brief Resizes the vector to contain @p count elements, growing storage
   * first if needed and copy-constructing @p value into any newly added
   * slots.
   *
   * When `T` is trivially copyable, the newly added range is filled via a
   * plain assignment loop rather than going through the fallible
   * construction dispatcher per element.
   */
  [[nodiscard]] result<void> try_resize(size_type count, const T &value) & noexcept {
    static_assert(std::is_nothrow_copy_constructible_v<T>,
                  "try_resize(count) requires T to be default-constructible; use try_resize(count, value) instead.");
    RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type") {
      void *const inline_storage = Base::get_inline_storage(); // taken before the call lends *this
      return Base::try_resize_base(detail::get_operations_for<T>(), Base::get_allocator(), metadata_for<T>, count,
                                   &value, inline_storage, Base::inline_capacity(),
                                   Base::max_capacity(detail::metadata_for<T>));
    }
  }

  /**
   * @brief Makes it @p count copies of @p value, whatever it held before (Rust: `clear` and `resize`). Memory that it
   * has is used again. @p value may be one of its elements. After an error it is as before.
   */
  [[nodiscard]] result<void> try_assign(size_type count, const T &value) & noexcept {
    static_assert(std::is_nothrow_copy_constructible_v<T>, "try_assign needs a value whose copies cannot fail");
    const T copy(value);
    if (auto ok = try_reserve(count); !ok) {
      return ok;
    }
    clear();
    if constexpr (std::is_trivially_copyable_v<T> && std::is_trivially_default_constructible_v<T>) {
      this->size_ = count;
      RELOCO_UNSAFE("count slots were reserved above, and their type needs no construction before it is written") {
        T *const data = static_cast<T *>(this->data_);
        for (size_type i = 0; i < count; ++i) {
          data[i] = copy;
        }
      }
      return {};
    } else {
      return try_resize(count, copy);
    }
  }

  /**
   * @brief Destroys every element and resets size to zero, keeping the
   * backing allocation (advising the allocator that large buffers are no
   * longer needed).
   * Completely flattened: delegates element destruction to the type-erased
   * base engine via `destroy_elements_base`.
   */
  void clear() noexcept {
    if constexpr (!std::is_trivially_destructible_v<T>) {
      RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type") {
        this->destroy_elements_base(detail::get_operations_for<T>(), detail::metadata_for<T>);
      }
    }
    this->size_ = 0;
  }

  /**
   * @brief Passes memory usage hints to the underlying allocator for the entire backing buffer.
   * Only available for heap-backed or mixed vectors.
   */
  void advise(usage_hint hint) noexcept {
    if constexpr (!std::is_base_of_v<inline_vector_base, Base>) {
      if (this->cap_ > 0 && this->data_) {
        RELOCO_UNSAFE("data_ is a live allocation of cap_ elements, checked not null above") {
          this->get_allocator().advise(this->data_, this->cap_ * sizeof(T), hint);
        }
      }
    }
  }

  /**
   * @brief Surrenders the physical memory of the UNUSED capacity back to the OS,
   * while keeping virtual memory addresses intact.
   */
  void advise_unused(usage_hint hint = usage_hint::dont_need) noexcept {
    if constexpr (!std::is_base_of_v<inline_vector_base, Base>) {
      const size_type unused_elements = this->cap_ - this->size_;
      if (unused_elements > 0 && this->data_) {
        // Use strongly-typed data() accessor to safely perform pointer arithmetic
        pointer unused_ptr = this->data() + this->size_;
        RELOCO_UNSAFE("unused_ptr points past the live elements, at unused_elements slots of the same allocation") {
          this->get_allocator().advise(unused_ptr, unused_elements * sizeof(T), hint);
        }
      }
    }
  }

  /**
   * @brief Removes the element at @p index, shifting subsequent elements
   * down by one.
   * Completely flattened: delegates bounds checking, vtable-driven destruction,
   * and safe shifting/relocation to the base engine via `try_erase_at_base`.
   */
  [[nodiscard]] result<void> try_erase_at(size_type index) & noexcept {
    RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type") {
      return this->try_erase_at_base(detail::get_operations_for<T>(), detail::metadata_for<T>, index);
    }
  }

  /**
   * @brief Removes the element at iterator @p pos.
   */
  [[nodiscard]] result<iterator> try_erase(const_iterator pos) & noexcept {
    const auto index = static_cast<size_type>(pos - this->begin());
    auto res = this->try_erase_at(index);
    if (!res)
      return reloco::unexpected(res.error());
    return this->begin() + index;
  }

  /**
   * @brief Rust `Vec::retain` equivalent: keeps only the elements for
   * which `pred(element)` returns `true`, destroying and compacting away
   * the rest in a single forward pass.
   * Flattened: delegates compaction, shifting, and destruction to `retain_base`.
   */
  template <typename Pred> void retain(Pred &&pred) & noexcept {
    static_assert(std::is_move_constructible_v<T> || is_trivially_relocatable_v<T>,
                  "retain compacts elements and needs a relocatable (movable) T");
    // Type-erase the predicate into a function_ref taking `const void*` (the lambda must outlive the ref, so name it)
    auto thunk = [&pred](const void *elem_ptr) noexcept {
      RELOCO_UNSAFE("retain_base passes pointers to live elements of this vector, which hold T") {
        return pred(*static_cast<const T *>(elem_ptr));
      }
    };
    function_ref<bool(const void *)> erased_pred(thunk);

    RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type") {
      this->retain_base(detail::get_operations_for<T>(), detail::metadata_for<T>, erased_pred);
    }
  }

  /**
   * @brief Rust `Vec::retain_mut` equivalent: like `retain`, but @p pred receives a mutable reference, so it may
   * update the elements it keeps.
   */
  template <typename Pred> void retain_mut(Pred &&pred) & noexcept {
    static_assert(std::is_move_constructible_v<T> || is_trivially_relocatable_v<T>,
                  "retain_mut compacts elements and needs a relocatable (movable) T");
    // The erased callback is typed `const void *`, but the elements are not const objects, so removing it is sound.
    auto thunk = [&pred](const void *elem_ptr) noexcept {
      // Element storage is mutable; see above.
      RELOCO_UNSAFE("retain_base passes pointers to live elements of this vector, which hold T; *this is borrowed "
                    "mutably, so they may be changed") {
        return pred(*const_cast<T *>(static_cast<const T *>(elem_ptr)));
      }
    };
    function_ref<bool(const void *)> erased_pred(thunk);

    RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type") {
      this->retain_base(detail::get_operations_for<T>(), detail::metadata_for<T>, erased_pred);
    }
  }

  /** @brief Rust `slice::swap`: exchanges the elements at @p a and @p b; both must be in bounds. */
  void swap_at(size_type a, size_type b) & noexcept {
    RELOCO_ASSERT(a < this->size_ && b < this->size_, "vector swap_at index out of bounds");
    if (a == b)
      return;
    RELOCO_UNSAFE("a and b are distinct indices inside the vector (asserted above), so the two elements do not "
                  "overlap") {
      T *const elems = static_cast<T *>(this->data_);
      using std::swap;
      swap(elems[a], elems[b]);
    }
  }

  /**
   * @brief Rust `Vec::append`: moves every element of @p other (any vector flavor of `T`) to the end of this one,
   * leaving @p other empty: `v.try_append(std::move(w))`, as the deques' overload. Room is reserved first, so on
   * failure neither changes.
   */
  template <typename OtherBase>
  [[nodiscard]] result<void> try_append(typed_vector_base<T, OtherBase> &&other) & noexcept {
    const size_type n = other.size();
    if (n == 0 || static_cast<const void *>(&other) == static_cast<const void *>(this)) {
      return {};
    }
    RELOCO_UNSAFE("the operations are those of T; room for n more elements is reserved first, and other's first n "
                  "slots hold live elements, which move_range relocates (moves, then destroys the sources)") {
      const vector_operations *ops = detail::get_operations_for<T>();
      if (!can_relocate(ops, detail::metadata_for<T>)) {
        return reloco::unexpected(error::unsupported_operation);
      }
      if (auto reserved = try_reserve(this->size() + n); !reserved) {
        return reserved;
      }
      ops->move_range(detail::metadata_for<T>, static_cast<T *>(this->data_) + this->size_, other.data_, n);
    }
    this->size_ += n;
    other.size_ = 0;
    return {};
  }

  /**
   * @brief Rust `Vec::extract_if` (eager): moves the elements of @p r for which `pred(T &)` is true into a new
   * @p Container (anything with `try_reserve` and `try_push_back`), removing them here; the rest keep their order.
   * `pred` runs once per element of the range, in order. Room for the whole range is reserved first, so on any
   * failure (bad range, allocation) the vector is unchanged.
   */
  template <typename Container, typename R, typename Pred, std::enable_if_t<is_range_bounds_v<R>, int> = 0>
  [[nodiscard]] result<Container> try_extract_if(const R &r, Pred &&pred) & noexcept {
    static_assert(std::is_nothrow_move_constructible_v<T>,
                  "extract_if requires a nothrow move-constructible element type");
    auto resolved = resolve_range(r, this->size());
    if (!resolved) {
      return reloco::unexpected(resolved.error());
    }
    const size_type first = resolved->start;
    const size_type last = resolved->end;
    auto out = detail::empty_with<Container>(this->get_allocator());
    if (auto reserved = out.try_reserve(last - first); !reserved) {
      return reloco::unexpected(reserved.error());
    }
    size_type index = 0;
    retain_mut([&](T &item) noexcept {
      const size_type at = index++;
      if (at < first || at >= last || !pred(item)) {
        return true;
      }
      const auto pushed = out.try_push_back(std::move(item));
      RELOCO_ASSERT(pushed.has_value(), "extract_if: room for the range was reserved");
      return false;
    });
    return out;
  }

  /**
   * @brief Rust `Vec::pop_if`: removes and returns the last element if `pred(T &)` accepts it; `nullopt` for an
   * empty vector or a rejected element.
   */
  template <typename Pred> [[nodiscard]] optional<T> pop_if(Pred &&pred) & noexcept {
    static_assert(std::is_nothrow_move_constructible_v<T>, "pop_if requires a nothrow move-constructible element type");
    if (this->empty()) {
      return nullopt;
    }
    RELOCO_UNSAFE("size() is not zero, checked above: the last slot holds a live element") {
      T &last = static_cast<T *>(this->data_)[this->size_ - 1];
      if (!std::forward<Pred>(pred)(last)) {
        return nullopt;
      }
      optional<T> out(std::move(last));
      truncate(this->size_ - 1);
      return out;
    }
  }

  /** @brief Rust `Vec::pop`: removes and returns the last element, or `nullopt` if the vector is empty. */
  [[nodiscard]] optional<T> pop() & noexcept {
    return pop_if([](const T &) noexcept { return true; });
  }

  /**
   * @brief Rust `Vec::resize_with`: grows to @p count with values `f()` returns, or truncates to it. Room is
   * reserved first; if building a value fails, the values added so far are removed again.
   */
  template <typename F> [[nodiscard]] result<void> try_resize_with(size_type count, F &&f) & noexcept {
    const size_type old_size = this->size();
    if (count <= old_size) {
      truncate(count);
      return {};
    }
    if (auto reserved = try_reserve(count); !reserved) {
      return reserved;
    }
    while (this->size() < count) {
      if (auto made = try_emplace_back(f()); !made) {
        const error failure = made.error();
        truncate(old_size);
        return reloco::unexpected(failure);
      }
    }
    return {};
  }

  /**
   * @brief Rust `Vec::dedup_by` equivalent: removes consecutive elements
   * for which `same(prev, current)` returns `true`.
   * Flattened: delegates to `dedup_by_base`.
   */
  template <typename BinPred> void dedup_by(BinPred &&same) & noexcept {
    static_assert(std::is_move_constructible_v<T> || is_trivially_relocatable_v<T>,
                  "dedup_by compacts elements and needs a relocatable (movable) T");
    if (this->size_ < 2)
      return;

    // Type-erase the binary predicate into a function_ref taking two `const void*` pointers
    auto thunk = [&same](const void *a_ptr, const void *b_ptr) noexcept {
      RELOCO_UNSAFE("dedup_by_base passes pointers to live elements of this vector, which hold T") {
        return same(*static_cast<const T *>(a_ptr), *static_cast<const T *>(b_ptr));
      }
    };
    function_ref<bool(const void *, const void *)> erased_same(thunk);

    RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type") {
      this->dedup_by_base(detail::get_operations_for<T>(), detail::metadata_for<T>, erased_same);
    }
  }

  /**
   * @brief Rust `Vec::dedup_by_key` equivalent: removes consecutive elements whose `key(element)` compares equal.
   */
  template <typename KeyFn> void dedup_by_key(KeyFn &&key) & noexcept {
    dedup_by([&key](const T &a, const T &b) noexcept { return key(a) == key(b); });
  }

  /**
   * @brief Rust `Vec::dedup` equivalent: removes consecutive elements
   * that compare equal via `operator==`.
   */
  void dedup() & noexcept {
    dedup_by([](const T &a, const T &b) noexcept { return a == b; });
  }

  /**
   * @brief Constructs a new element in place at @p index, shifting
   * subsequent elements up by one and growing storage first if needed.
   *
   * Flattened: construction happens safely off-to-the-side first, and all
   * capacity management, shifting, and relocation are delegated to `try_insert_at_base`.
   */
  template <typename... Args>
  [[nodiscard]] result<T &> try_insert_at(size_type index, Args &&...args) & noexcept RELOCO_LIFETIMEBOUND {
    if (index > this->size_)
      return reloco::unexpected(error::out_of_bounds);

    // Construct off to the side first (ensuring strong guarantee if construction fails)
    auto built = construction_helpers::try_allocate<T>(this->get_allocator(), std::forward<Args>(args)...);
    if (!built)
      RELOCO_UNLIKELY { return reloco::unexpected(built.error()); }

    // Named so it can bind to the lvalue-only function_ref parameter below.
    auto construct_fn = [&built](void *dest) noexcept -> result<void> {
      static_assert(std::is_nothrow_move_constructible_v<T>, "reloco requires noexcept move-construction.");
      RELOCO_UNSAFE("try_insert_at_base passes dest, a slot of this vector's storage that holds no element yet") {
        new (dest) T(std::move(*built));
      }
      return {};
    };

    // Delegate capacity reservation, shifting, and final placement to the base engine
    RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type; the returned pointer "
                  "is the slot construct_fn filled") {
      void *const inline_storage = Base::get_inline_storage(); // taken before the call lends *this
      auto res = this->try_insert_at_base(detail::get_operations_for<T>(), this->get_allocator(),
                                          detail::metadata_for<T>, index, construct_fn, inline_storage,
                                          Base::inline_capacity(), Base::max_capacity(detail::metadata_for<T>));

      if (!res)
        RELOCO_UNLIKELY { return reloco::unexpected(res.error()); }

      T *ptr = static_cast<T *>(*res);
      return *ptr;
    }
  }

  // ---- element access ----

  [[nodiscard]] result<T &> try_at(size_type index) & noexcept RELOCO_LIFETIMEBOUND {
    if (index >= this->size_)
      return reloco::unexpected(error::out_of_bounds);
    RELOCO_UNSAFE("index is below the size, checked above") { return static_cast<T *>(this->data_)[index]; }
  }

  [[nodiscard]] result<const T &> try_at(size_type index) const & noexcept RELOCO_LIFETIMEBOUND {
    if (index >= this->size_)
      return reloco::unexpected(error::out_of_bounds);
    RELOCO_UNSAFE("index is below the size, checked above") { return static_cast<const T *>(this->data_)[index]; }
  }

  [[nodiscard]] T &operator[](size_type index) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(index < this->size_, "inline_vector index out of bounds");
    RELOCO_UNSAFE("index is below size_, asserted above") { return static_cast<T *>(this->data_)[index]; }
  }

  [[nodiscard]] const T &operator[](size_type index) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(index < this->size_, "inline_vector index out of bounds");
    RELOCO_UNSAFE("index is below size_, asserted above") { return static_cast<const T *>(this->data_)[index]; }
  }

  [[nodiscard]] RELOCO_UNSAFE("callers pass an index below size()") T &unsafe_at(size_type index) & noexcept
      RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("callers pass an index below size()") {
      RELOCO_DEBUG_ASSERT(index < this->size_, "vector index out of bounds");
      return static_cast<T *>(this->data_)[index];
    }
  }

  [[nodiscard]] RELOCO_UNSAFE("callers pass an index below size()") const T &unsafe_at(size_type index) const & noexcept
      RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("callers pass an index below size()") {
      RELOCO_DEBUG_ASSERT(index < this->size_, "vector index out of bounds");
      return static_cast<const T *>(this->data_)[index];
    }
  }

  [[nodiscard]] T &front() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!Base::empty(), "vector is empty");
    RELOCO_UNSAFE("the vector is not empty, asserted above: element 0 is live") {
      return static_cast<T *>(this->data_)[0];
    }
  }

  [[nodiscard]] const T &front() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!Base::empty(), "vector is empty");
    RELOCO_UNSAFE("the vector is not empty, asserted above: element 0 is live") {
      return static_cast<const T *>(this->data_)[0];
    }
  }

  [[nodiscard]] T &back() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!Base::empty(), "vector is empty");

    RELOCO_UNSAFE("the vector is not empty, asserted above: element size_ - 1 is live") {
      return static_cast<T *>(this->data_)[this->size_ - 1];
    }
  }

  [[nodiscard]] const T &back() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!Base::empty(), "vector is empty");
    RELOCO_UNSAFE("the vector is not empty, asserted above: element size_ - 1 is live") {
      return static_cast<const T *>(this->data_)[this->size_ - 1];
    }
  }

  [[nodiscard]] result<T &> try_front() & noexcept RELOCO_LIFETIMEBOUND {
    if (Base::empty())
      return reloco::unexpected(error::container_empty);
    RELOCO_UNSAFE("the vector is not empty, checked above: element 0 is live") {
      return static_cast<T *>(this->data_)[0];
    }
  }

  [[nodiscard]] result<const T &> try_front() const & noexcept RELOCO_LIFETIMEBOUND {
    if (Base::empty())
      return reloco::unexpected(error::container_empty);
    RELOCO_UNSAFE("the vector is not empty, checked above: element 0 is live") {
      return static_cast<const T *>(this->data_)[0];
    }
  }

  [[nodiscard]] result<T &> try_back() & noexcept RELOCO_LIFETIMEBOUND {
    if (Base::empty())
      return reloco::unexpected(error::container_empty);

    RELOCO_UNSAFE("the vector is not empty, checked above: element size_ - 1 is live") {
      return static_cast<T *>(this->data_)[this->size_ - 1];
    }
  }

  [[nodiscard]] result<const T &> try_back() const & noexcept RELOCO_LIFETIMEBOUND {
    if (Base::empty())
      return reloco::unexpected(error::container_empty);

    RELOCO_UNSAFE("the vector is not empty, checked above: element size_ - 1 is live") {
      return static_cast<const T *>(this->data_)[this->size_ - 1];
    }
  }

  [[nodiscard]] RELOCO_ASSUME_ALIGNED(
      effective_alignment_v<T>,
      "data_ is aligned to effective_alignment_v<T>: allocations ask the allocator for it (an allocator returns the "
      "alignment asked for), and inline and outline buffers are declared or asserted with it") T *data() & noexcept
      RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!Base::empty(), "vector is empty");
    RELOCO_UNSAFE("the vector is not empty, asserted above: data_ points at its live elements") {
      return static_cast<T *>(this->data_);
    }
  }

  [[nodiscard]] RELOCO_ASSUME_ALIGNED(
      effective_alignment_v<T>,
      "data_ is aligned to effective_alignment_v<T>: allocations ask the allocator for it (an allocator returns the "
      "alignment asked for), and inline and outline buffers are declared or asserted with it") const T *data()
      const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!Base::empty(), "vector is empty");
    RELOCO_UNSAFE("the vector is not empty, asserted above: data_ points at its live elements") {
      return static_cast<const T *>(this->data_);
    }
  }

  [[nodiscard]] result<T *> try_data() & noexcept RELOCO_LIFETIMEBOUND {
    if (Base::empty())
      return reloco::unexpected(error::container_empty);
    RELOCO_UNSAFE("the vector is not empty, checked above: data_ points at its live elements") {
      return static_cast<T *>(this->data_);
    }
  }

  [[nodiscard]] result<const T *> try_data() const & noexcept RELOCO_LIFETIMEBOUND {
    if (Base::empty())
      return reloco::unexpected(error::container_empty);
    RELOCO_UNSAFE("the vector is not empty, checked above: data_ points at its live elements") {
      return static_cast<const T *>(this->data_);
    }
  }

  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not empty and do not keep the pointer past the next change")
      RELOCO_ASSUME_ALIGNED(
          effective_alignment_v<T>,
          "data_ is aligned to effective_alignment_v<T>: allocations ask the allocator for it (an allocator returns "
          "the alignment asked for), and inline and outline buffers are declared or asserted with it")
          T *unsafe_data() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_DEBUG_ASSERT(this->data_ != nullptr, "vector data is null");
    RELOCO_UNSAFE(
        "this function's contract: callers ensure it is not empty and do not keep the pointer past the next change") {
      return static_cast<T *>(this->data_);
    }
  }

  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not empty and do not keep the pointer past the next change")
      RELOCO_ASSUME_ALIGNED(
          effective_alignment_v<T>,
          "data_ is aligned to effective_alignment_v<T>: allocations ask the allocator for it (an allocator returns "
          "the alignment asked for), and inline and outline buffers are declared or asserted with it")
          const T *unsafe_data() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("callers ensure it is not empty and do not keep the pointer past the next change") {
      RELOCO_DEBUG_ASSERT(this->data_ != nullptr, "vector data is null");
      return static_cast<const T *>(this->data_);
    }
  }

private:
  template <typename... Args>
  [[nodiscard]] result<T &> try_emplace_back_slow(Args &&...args) & noexcept RELOCO_LIFETIMEBOUND {
    // Named so it can bind to the lvalue-only function_ref parameter below.
    auto construct_fn = [alloc = this->get_allocator(), &args...](void *dest) noexcept -> result<void> {
      RELOCO_UNSAFE("try_insert_at_base passes dest, a slot of this vector's storage that holds no element yet") {
        return construction_helpers::try_construct<T>(alloc, static_cast<T *>(dest), std::forward<Args>(args)...);
      }
    };
    RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type; the returned pointer "
                  "is the slot construct_fn filled") {
      void *const inline_storage = Base::get_inline_storage(); // taken before the call lends *this
      auto res = this->try_insert_at_base(detail::get_operations_for<T>(), this->get_allocator(),
                                          detail::metadata_for<T>, this->size_, construct_fn, inline_storage,
                                          Base::inline_capacity(), Base::max_capacity(detail::metadata_for<T>));

      if (!res)
        return reloco::unexpected(res.error());

      // *res returns the raw void* pointer to the newly constructed element
      T *ptr = static_cast<T *>(*res);
      return *ptr;
    }
  }
};

class RELOCO_EXPORT unowned_deque_base {
public:
  using allocator_type = allocator_ref;
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;

  [[nodiscard]] constexpr size_type capacity() const noexcept { return cap_; }
  [[nodiscard]] constexpr bool empty() const noexcept { return len_ == 0; }
  [[nodiscard]] constexpr size_type size() const noexcept { return len_; }

protected:
  void *data_ = nullptr;
  std::size_t head_ = 0;
  std::size_t len_ = 0;
  std::size_t cap_ = 0;

  // Destroys all elements, handling the wrap-around
  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  void destroy_elements(const vector_operations *ops, const type_metadata &type) const noexcept {
    RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type") {
      if (len_ == 0 || !ops->destroy_range)
        return;

      if (const std::size_t tail = head_ + len_; tail <= cap_) {
        // Contiguous
        ops->destroy_range(type, data_, head_, tail);
      } else {
        // Wrapped: destroy [head, cap) and [0, tail % cap)
        ops->destroy_range(type, data_, head_, cap_);
        ops->destroy_range(type, data_, 0, tail - cap_);
      }
    }
  }

  // Grows the capacity and "unwraps" the ring buffer into a flat contiguous layout
  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  [[nodiscard]] RELOCO_API result<void> try_reserve_base(const vector_operations *ops, allocator_ref alloc,
                                                         const type_metadata &type, std::size_t new_cap,
                                                         void *inline_storage, std::size_t max_inline,
                                                         std::size_t max_cap) noexcept;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  [[nodiscard]] RELOCO_API result<void> try_make_contiguous_base(const vector_operations *ops, allocator_ref alloc,
                                                                 const type_metadata &type, void *inline_storage,
                                                                 std::size_t max_inline, std::size_t max_cap) noexcept;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  RELOCO_API void rotate_left_base(const vector_operations *ops, const type_metadata &type, std::size_t mid) noexcept;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  [[nodiscard]] RELOCO_API result<void> try_erase_at_base(const vector_operations *ops, const type_metadata &type,
                                                          std::size_t index) noexcept;
};

/**
 * @brief Storage policy backing `vec_deque<T>`: an `allocator_ref`-owned heap
 * allocation with no inline capacity, growable without bound (up to
 * `max_capacity`).
 */
class RELOCO_EXPORT heap_deque_base : public unowned_deque_base {
protected:
  constexpr explicit heap_deque_base(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : unowned_deque_base(), alloc_(alloc) {}

  ~heap_deque_base() noexcept = default;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  RELOCO_API void deallocate_elements(const vector_operations *ops, const type_metadata &type) noexcept;

  constexpr void move_construct_from_base(heap_deque_base &&other) noexcept {
    data_ = other.data_;
    head_ = other.head_;
    len_ = other.len_;
    cap_ = other.cap_;
    alloc_ = other.alloc_;

    other.data_ = nullptr;
    other.head_ = 0;
    other.len_ = 0;
    other.cap_ = 0;
  }

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  void move_assign_from_base(const vector_operations *ops, const type_metadata &type,
                             heap_deque_base &&other) noexcept {
    RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type") {
      if (this == &other)
        return;

      // Clean up current resources (destroys elements and deallocates heap)
      deallocate_elements(ops, type);

      // Perform the move transfer
      move_construct_from_base(std::move(other));
    }
  }

  [[nodiscard]] static constexpr void *get_inline_storage() noexcept { return nullptr; }

public:
  [[nodiscard]] constexpr static bool is_inline() noexcept { return false; }

  [[nodiscard]] allocator_ref get_allocator() const noexcept { return alloc_; }

  [[nodiscard]] static constexpr std::size_t inline_capacity() noexcept { return 0; }

  [[nodiscard]] static constexpr std::size_t max_capacity(const type_metadata &mt) noexcept {
    return std::numeric_limits<std::size_t>::max() / mt.element_size;
  }

private:
  allocator_ref alloc_;
};

/**
 * @brief Storage policy backing `inline_vec_deque<T, Capacity>`: a
 * fixed-capacity ring buffer embedded directly in the object, with no allocator
 * and a hard `Capacity` ceiling.
 */
class RELOCO_EXPORT inline_deque_base : public unowned_deque_base {
protected:
  constexpr inline_deque_base(void *storage RELOCO_LIFETIMEBOUND, std::size_t capacity) noexcept
      : unowned_deque_base() {
    data_ = storage;
    cap_ = capacity;
  }

  ~inline_deque_base() noexcept = default;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  void deallocate_elements(const vector_operations *ops, const type_metadata &type) noexcept {
    RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type") {
      if (data_ && len_ > 0) {
        destroy_elements(ops, type);
        len_ = 0;
        head_ = 0;
      }
    }
  }

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  RELOCO_API void move_construct_from_base(const vector_operations *ops, const type_metadata &type,
                                           inline_deque_base &&other) noexcept;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  void move_assign_from_base(const vector_operations *ops, const type_metadata &type,
                             inline_deque_base &&other) noexcept {
    RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type") {
      if (this == &other)
        return;
      destroy_elements(ops, type);
      move_construct_from_base(ops, type, std::move(other));
    }
  }

  [[nodiscard]] constexpr void *get_inline_storage() const noexcept RELOCO_LIFETIMEBOUND { return data_; }

public:
  [[nodiscard]] constexpr static bool is_inline() noexcept { return true; }
  [[nodiscard]] static allocator_ref get_allocator() noexcept { return default_allocator(); }
  [[nodiscard]] std::size_t inline_capacity() const noexcept { return cap_; }
  [[nodiscard]] constexpr std::size_t max_capacity(const type_metadata &) const noexcept { return cap_; }
};

/**
 * @brief Storage policy backing `outline_vec_deque<T>`: elements live in a
 * caller-supplied, caller-owned byte span. No allocator, no growth, no move semantics.
 */
class RELOCO_EXPORT outline_deque_base : public unowned_deque_base {
protected:
  constexpr outline_deque_base(void *storage RELOCO_LIFETIMEBOUND, std::size_t capacity) noexcept
      : unowned_deque_base() {
    data_ = storage;
    cap_ = capacity;
  }

  ~outline_deque_base() noexcept = default;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  void deallocate_elements(const vector_operations *ops, const type_metadata &type) noexcept {
    RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type") {
      if (data_ && len_ > 0) {
        destroy_elements(ops, type);
        len_ = 0;
        head_ = 0;
      }
    }
  }

  [[nodiscard]] constexpr void *get_inline_storage() const noexcept RELOCO_LIFETIMEBOUND { return data_; }

public:
  [[nodiscard]] constexpr static bool is_inline() noexcept { return false; }
  [[nodiscard]] static allocator_ref get_allocator() noexcept { return default_allocator(); }
  [[nodiscard]] std::size_t inline_capacity() const noexcept { return cap_; }
  [[nodiscard]] constexpr std::size_t max_capacity(const type_metadata &) const noexcept { return cap_; }
};

/**
 * @brief Storage policy backing `sso_vec_deque<T, InlineCapacity>`: starts
 * using an embedded inline buffer but falls back to a heap allocation.
 */
class RELOCO_EXPORT mixed_deque_base : public unowned_deque_base {
private:
  void *inline_storage_;
  std::size_t inline_capacity_;
  allocator_ref alloc_;

protected:
  constexpr mixed_deque_base(void *inline_storage RELOCO_LIFETIMEBOUND, std::size_t inline_capacity,
                             const allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : unowned_deque_base(), inline_storage_(inline_storage), inline_capacity_(inline_capacity), alloc_(alloc) {
    data_ = inline_storage;
    cap_ = inline_capacity;
  }

  ~mixed_deque_base() noexcept = default;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  RELOCO_API void deallocate_elements(const vector_operations *ops, const type_metadata &type) noexcept;
  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  RELOCO_API void move_construct_from_base(const vector_operations *ops, const type_metadata &type,
                                           mixed_deque_base &&other) noexcept;

  RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type")
  void move_assign_from_base(const vector_operations *ops, const type_metadata &type,
                             mixed_deque_base &&other) noexcept {
    RELOCO_UNSAFE("callers pass the operations and metadata of this container's element type") {
      if (this == &other)
        return;
      deallocate_elements(ops, type);
      move_construct_from_base(ops, type, std::move(other));
    }
  }

  [[nodiscard]] constexpr void *get_inline_storage() const noexcept { return inline_storage_; }

public:
  [[nodiscard]] constexpr bool is_inline() const noexcept { return data_ == inline_storage_; }
  [[nodiscard]] allocator_ref get_allocator() const noexcept { return alloc_; }
  [[nodiscard]] std::size_t inline_capacity() const noexcept { return inline_capacity_; }
  [[nodiscard]] static constexpr std::size_t max_capacity(const type_metadata &mt) noexcept {
    return std::numeric_limits<std::size_t>::max() / mt.element_size;
  }
};

template <typename T, typename Base> class RELOCO_EXPORT typed_deque_base : public Base {
public:
  using size_type = typename Base::size_type;
  using allocator_type = typename Base::allocator_type;
  using difference_type = typename Base::difference_type;
  using value_type = T;
  using reference = T &;
  using const_reference = const T &;
  using pointer = T *;
  using const_pointer = const T *;

  RELOCO_BLOCK_RVALUE_ACCESS(T);

protected:
  template <typename... Args>
  constexpr explicit typed_deque_base(Args &&...args) noexcept : Base(std::forward<Args>(args)...) {}

  ~typed_deque_base() noexcept = default;

  /// True if @p items overlaps this deque's ring storage (live or spare slots).
  [[nodiscard]] bool overlaps_storage(span<const T> items) const noexcept {
    if (items.empty() || this->data_ == nullptr || this->cap_ == 0) {
      return false;
    }
    const std::less<const T *> before;
    RELOCO_UNSAFE("items is not empty and data_ is a live allocation of cap_ elements, checked above; std::less orders "
                  "unrelated pointers") {
      const T *first = static_cast<const T *>(this->data_);
      return !(before(items.data() + items.size() - 1, first) || !before(items.data(), first + this->cap_));
    }
  }

public:
  [[nodiscard]] result<void> try_reserve(size_type new_cap) & noexcept {
    RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type") {
      void *const inline_storage = Base::get_inline_storage(); // taken before the call lends *this
      return Base::try_reserve_base(detail::get_operations_for<T>(), Base::get_allocator(), metadata_for<T>, new_cap,
                                    inline_storage, Base::inline_capacity(),
                                    Base::max_capacity(detail::metadata_for<T>));
    }
  }

  template <typename... Args>
  [[nodiscard]] result<T &> try_emplace_front(Args &&...args) & noexcept RELOCO_LIFETIMEBOUND {
    // INLINED FAST PATH
    if (this->len_ < this->cap_)
      RELOCO_LIKELY {
        this->head_ = (this->head_ == 0) ? this->cap_ - 1 : this->head_ - 1;
        RELOCO_UNSAFE(
            "len_ is below cap_, checked above: the slot before head_ (wrapping) is allocated and holds no element") {
          T *ptr = static_cast<T *>(this->data_) + this->head_;

          auto res = construction_helpers::try_construct<T>(this->get_allocator(), ptr, std::forward<Args>(args)...);
          if (!res)
            RELOCO_UNLIKELY {
              // Rollback head on failure
              this->head_ = (this->head_ == this->cap_ - 1) ? 0 : this->head_ + 1;
              return reloco::unexpected(res.error());
            }
          ++this->len_;
          return *ptr;
        }
      }
    return try_emplace_front_slow(std::forward<Args>(args)...);
  }

  [[nodiscard]] result<void> try_push_front(const T &value) & noexcept {
    auto res = try_emplace_front(value);
    return res ? result<void>{} : reloco::unexpected(res.error());
  }

  [[nodiscard]] result<void> try_push_front(T &&value) & noexcept {
    auto res = try_emplace_front(std::move(value));
    return res ? result<void>{} : reloco::unexpected(res.error());
  }

  [[nodiscard]] result<void> try_pop_front() & noexcept {
    if (this->len_ == 0)
      return reloco::unexpected(error::container_empty);

    if constexpr (!std::is_trivially_destructible_v<T>) {
      RELOCO_UNSAFE("the deque is not empty, checked above: the element at head_ is live") {
        (static_cast<T *>(this->data_) + this->head_)->~T();
      }
    }

    this->head_ = (this->head_ + 1 == this->cap_) ? 0 : this->head_ + 1;
    --this->len_;
    return {};
  }

  /** @brief Rust `VecDeque::pop_front`: takes out the first element, or nothing if there is none. */
  [[nodiscard]] optional<T> pop_front() & noexcept {
    static_assert(std::is_nothrow_move_constructible_v<T>, "pop_front requires a nothrow move-constructible type");
    if (this->len_ == 0)
      return nullopt;
    RELOCO_UNSAFE("the deque is not empty, checked above: the element at head_ is live, and removed right after") {
      optional<T> out(std::move(static_cast<T *>(this->data_)[this->head_]));
      (void)try_pop_front();
      return out;
    }
  }

  template <typename... Args>
  [[nodiscard]] result<T &> try_emplace_back(Args &&...args) & noexcept RELOCO_LIFETIMEBOUND {
    // INLINED FAST PATH
    if (this->len_ < this->cap_)
      RELOCO_LIKELY {
        std::size_t tail = this->head_ + this->len_;
        if (tail >= this->cap_)
          tail -= this->cap_; // Fast modulo

        RELOCO_UNSAFE("len_ is below cap_, checked above: the slot at tail is allocated and holds no element") {
          T *ptr = static_cast<T *>(this->data_) + tail;
          auto res = construction_helpers::try_construct<T>(this->get_allocator(), ptr, std::forward<Args>(args)...);

          if (!res)
            RELOCO_UNLIKELY { return reloco::unexpected(res.error()); }

          ++this->len_;
          return *ptr;
        }
      }
    return try_emplace_back_slow(std::forward<Args>(args)...);
  }

  [[nodiscard]] result<void> try_push_back(const T &value) & noexcept {
    auto res = try_emplace_back(value);
    return res ? result<void>{} : reloco::unexpected(res.error());
  }

  [[nodiscard]] result<void> try_push_back(T &&value) & noexcept {
    auto res = try_emplace_back(std::move(value));
    return res ? result<void>{} : reloco::unexpected(res.error());
  }

  /** @brief Rust `VecDeque::pop_back`: takes out the last element, or nothing if there is none. */
  [[nodiscard]] optional<T> pop_back() & noexcept {
    static_assert(std::is_nothrow_move_constructible_v<T>, "pop_back requires a nothrow move-constructible type");
    if (this->len_ == 0)
      return nullopt;
    std::size_t last = this->head_ + this->len_ - 1;
    if (last >= this->cap_)
      last -= this->cap_;
    RELOCO_UNSAFE("the deque is not empty, checked above: the element at last is live, and removed right after") {
      optional<T> out(std::move(static_cast<T *>(this->data_)[last]));
      (void)try_pop_back();
      return out;
    }
  }

  [[nodiscard]] result<void> try_pop_back() & noexcept {
    if (this->len_ == 0)
      return reloco::unexpected(error::container_empty);

    std::size_t tail = this->head_ + this->len_ - 1;
    if (tail >= this->cap_)
      tail -= this->cap_;

    if constexpr (!std::is_trivially_destructible_v<T>) {
      RELOCO_UNSAFE("the deque is not empty, checked above: the element at tail is live, and no longer counted after") {
        (static_cast<T *>(this->data_) + tail)->~T();
      }
    }

    --this->len_;
    return {};
  }

  void clear() noexcept {
    if constexpr (!std::is_trivially_destructible_v<T>) {
      // The ring may wrap: destroy_elements handles both halves.
      RELOCO_UNSAFE("the operations and the metadata are those of T, the type of the elements") {
        this->destroy_elements(detail::get_operations_for<T>(), detail::metadata_for<T>);
      }
    }
    this->len_ = 0;
    this->head_ = 0;
  }

  [[nodiscard]] T &operator[](size_type logical_index) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(logical_index < this->len_, "deque index out of bounds");
    std::size_t physical_index = this->head_ + logical_index;
    if (physical_index >= this->cap_)
      physical_index -= this->cap_;
    RELOCO_UNSAFE("logical_index is below len_, asserted above, so physical_index is a live slot below cap_") {
      return static_cast<T *>(this->data_)[physical_index];
    }
  }

  [[nodiscard]] const T &operator[](size_type logical_index) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(logical_index < this->len_, "deque index out of bounds");
    std::size_t physical_index = this->head_ + logical_index;
    if (physical_index >= this->cap_)
      physical_index -= this->cap_;
    RELOCO_UNSAFE("logical_index is below len_, asserted above, so physical_index is a live slot below cap_") {
      return static_cast<const T *>(this->data_)[physical_index];
    }
  }

  [[nodiscard]] result<T &> try_at(size_type index) & noexcept RELOCO_LIFETIMEBOUND {
    if (index >= this->len_)
      return reloco::unexpected(error::out_of_bounds);

    return (*this)[index];
  }

  [[nodiscard]] result<const T &> try_at(size_type index) const & noexcept RELOCO_LIFETIMEBOUND {
    if (index >= this->len_)
      return reloco::unexpected(error::out_of_bounds);

    return (*this)[index];
  }

  [[nodiscard]] T &front() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(this->len_ > 0, "deque is empty");

    RELOCO_UNSAFE("the deque is not empty, asserted above: the element at head_ is live") {
      return static_cast<T *>(this->data_)[this->head_];
    }
  }

  [[nodiscard]] const T &front() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(this->len_ > 0, "deque is empty");

    RELOCO_UNSAFE("the deque is not empty, asserted above: the element at head_ is live") {
      return static_cast<const T *>(this->data_)[this->head_];
    }
  }

  [[nodiscard]] T &back() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(this->len_ > 0, "deque is empty");
    std::size_t tail = this->head_ + this->len_ - 1;
    if (tail >= this->cap_)
      tail -= this->cap_;
    RELOCO_UNSAFE("the deque is not empty, asserted above: tail is the slot of the last live element") {
      return static_cast<T *>(this->data_)[tail];
    }
  }

  [[nodiscard]] const T &back() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(this->len_ > 0, "deque is empty");
    std::size_t tail = this->head_ + this->len_ - 1;
    if (tail >= this->cap_)
      tail -= this->cap_;
    RELOCO_UNSAFE("the deque is not empty, asserted above: tail is the slot of the last live element") {
      return static_cast<const T *>(this->data_)[tail];
    }
  }

  /**
   * @brief Returns a pair of spans representing the contiguous parts of the deque.
   * If the deque has not wrapped around, the second span is empty.
   */
  [[nodiscard]] std::pair<span<T>, span<T>> as_slices() & noexcept RELOCO_LIFETIMEBOUND {
    if (this->len_ == 0)
      return {span<T>(), span<T>()};

    RELOCO_UNSAFE("len_ > 0, checked above: the live elements run from head_, wrapping at cap_") {
      T *typed_data = static_cast<T *>(this->data_);
      std::size_t tail = this->head_ + this->len_;

      if (tail <= this->cap_) {
        return {span<T>(typed_data + this->head_, this->len_), span<T>()};
      } else {
        return {span<T>(typed_data + this->head_, this->cap_ - this->head_), span<T>(typed_data, tail - this->cap_)};
      }
    }
  }

  [[nodiscard]] std::pair<span<const T>, span<const T>> as_slices() const & noexcept RELOCO_LIFETIMEBOUND {
    if (this->len_ == 0)
      return {span<const T>(), span<const T>()};

    RELOCO_UNSAFE("len_ > 0, checked above: the live elements run from head_, wrapping at cap_") {
      const T *typed_data = static_cast<const T *>(this->data_);
      std::size_t tail = this->head_ + this->len_;

      if (tail <= this->cap_) {
        return {span<const T>(typed_data + this->head_, this->len_), span<const T>()};
      } else {
        return {span<const T>(typed_data + this->head_, this->cap_ - this->head_),
                span<const T>(typed_data, tail - this->cap_)};
      }
    }
  }

  /**
   * @brief Reorders the physical buffer so that `head_ == 0`, returning a single
   * contiguous span. Useful for passing data to C-APIs.
   */
  [[nodiscard]] result<span<T>> try_make_contiguous() & noexcept RELOCO_LIFETIMEBOUND {
    if (this->len_ == 0)
      return span<T>();

    std::size_t tail = this->head_ + this->len_;

    // Fast path: already contiguous
    if (tail <= this->cap_) {
      RELOCO_UNSAFE("tail <= cap_, checked above: len_ live elements run contiguously from head_") {
        return span<T>(static_cast<T *>(this->data_) + this->head_, this->len_);
      }
    }

    RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type; after it the live "
                  "elements run contiguously from head_") {
      void *const inline_storage = Base::get_inline_storage(); // taken before the call lends *this
      auto res = this->try_make_contiguous_base(detail::get_operations_for<T>(), this->get_allocator(),
                                                detail::metadata_for<T>, inline_storage, Base::inline_capacity(),
                                                Base::max_capacity(detail::metadata_for<T>));

      if (!res)
        return reloco::unexpected(res.error());

      return span<T>(static_cast<T *>(this->data_) + this->head_, this->len_);
    }
  }

  /**
   * @brief Rotates the deque left, shifting the element at logical index `mid` to the front.
   * Elements `[0, mid)` are appended to the back.
   * Runs in O(min(mid, len - mid)) element moves, with 0 allocations.
   */
  void rotate_left(size_type mid) & noexcept {
    static_assert(std::is_move_constructible_v<T> || is_trivially_relocatable_v<T>,
                  "rotate_left relocates elements and needs a relocatable (movable) T");
    if (this->len_ <= 1)
      return;
    mid %= this->len_;
    if (mid == 0)
      return;
    RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type; mid is below len_, "
                  "checked above") {
      this->rotate_left_base(detail::get_operations_for<T>(), detail::metadata_for<T>, mid);
    }
  }

  /**
   * @brief Rotates the deque right by `k` positions.
   * Elements `[len - k, len)` are moved to the front.
   * Equivalent to `rotate_left(size() - (k % size()))`.
   */
  void rotate_right(size_type k) & noexcept {
    static_assert(std::is_move_constructible_v<T> || is_trivially_relocatable_v<T>,
                  "rotate_right relocates elements and needs a relocatable (movable) T");
    if (this->len_ <= 1)
      return;
    k %= this->len_;
    if (k == 0)
      return;
    RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type; len_ - k is below "
                  "len_, checked above") {
      this->rotate_left_base(detail::get_operations_for<T>(), detail::metadata_for<T>, this->len_ - k);
    }
  }

  void truncate(size_type new_len) & noexcept {
    if constexpr (std::is_trivially_destructible_v<T>) {
      if (new_len < this->len_) {
        this->len_ = new_len; // nothing to destroy
      }
    } else {
      while (this->len_ > new_len) {
        std::ignore = try_pop_back(); // each destroyed, last first
      }
    }
  }

  /**
   * @brief Appends copies of every element of @p items. Capacity is reserved first, so on failure the deque is
   * unchanged. A span that points into this deque's own ring storage is rejected with `error::invalid_argument`
   * (the ring may wrap or reallocate, so supporting it would be fragile; copy via `try_clone` first).
   */
  [[nodiscard]] result<void> try_append(span<const T> items) & noexcept {
    static_assert(std::is_copy_constructible_v<T>, "appending a span requires a copy-constructible element type");
    if (items.empty()) {
      return {};
    }
    if (overlaps_storage(items)) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (auto res = this->try_reserve(this->len_ + items.size()); !res) {
      return res;
    }
    // Into the free slots after the tail, in at most two runs (up to the end of the ring, then from its start).
    std::size_t tail = this->head_ + this->len_;
    if (tail >= this->cap_) {
      tail -= this->cap_;
    }
    const std::size_t first_run = items.size() < this->cap_ - tail ? items.size() : this->cap_ - tail;
    const size_type old_len = this->len_;
    result<void> res;
    RELOCO_UNSAFE("capacity for every item was reserved above: the slots from tail to the end of the ring, then from "
                  "its start, are allocated and empty; items is not this deque's storage (checked)") {
      res = copy_run(tail, items.data(), first_run);
      if (res) {
        res = copy_run(0, items.data() + first_run, items.size() - first_run);
      }
    }
    if (!res) {
      truncate(old_len); // a construction failed: the copies made are destroyed, the deque is as it was
    }
    return res;
  }

private:
  // Copies @p count elements to the empty slots from @p at (no wrap within the run), growing len_ with each: a
  // memcpy for a trivially copyable T. On a failed construction len_ counts the copies made; the caller rolls back.
  RELOCO_UNSAFE("slots at..at+count are allocated, empty and below cap_, and from holds count live elements")
  [[nodiscard]] result<void> copy_run(std::size_t at, const T *from, std::size_t count) & noexcept {
    RELOCO_UNSAFE("the caller's promise") {
      T *const to = static_cast<T *>(this->data_) + at;
      if constexpr (std::is_trivially_copyable_v<T>) {
        if (count > 0) {
          std::memcpy(static_cast<void *>(to), static_cast<const void *>(from), count * sizeof(T));
        }
        this->len_ += count;
      } else {
        for (std::size_t i = 0; i < count; ++i) {
          auto res = construction_helpers::try_construct<T>(this->get_allocator(), to + i, from[i]);
          if (!res)
            RELOCO_UNLIKELY { return reloco::unexpected(res.error()); }
          ++this->len_;
        }
      }
    }
    return {};
  }

public:

  /**
   * @brief Replaces the contents with copies of @p items; allocation failure leaves the deque unchanged.
   * Aliasing spans are rejected as in `try_append`.
   */
  [[nodiscard]] result<void> try_assign(span<const T> items) & noexcept {
    static_assert(std::is_copy_constructible_v<T>, "assigning a span requires a copy-constructible element type");
    if (overlaps_storage(items)) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (auto res = this->try_reserve(items.size()); !res) {
      return res;
    }
    this->clear();
    return try_append(items);
  }

  template <typename OtherBase>
  [[nodiscard]] result<void> try_append(typed_deque_base<T, OtherBase> &&other) & noexcept {
    auto res = this->try_reserve(this->len_ + other.len_);
    if (!res)
      return reloco::unexpected(res.error());

    // Because `other` might be wrapped, we pull from its slices
    auto [s1, s2] = other.as_slices();
    for (auto &val : s1)
      try_push_back(std::move(val));
    for (auto &val : s2)
      try_push_back(std::move(val));

    other.clear();
    return {};
  }

  /**
   * @brief Removes the element at the specified logical index, shifting the remaining
   * elements to close the gap.
   * Uses a shortest-shift optimization to run in O(min(index, len - index)) time.
   */
  [[nodiscard]] result<void> try_erase_at(size_type index) & noexcept {
    RELOCO_UNSAFE("the operations and metadata passed are those of T, this vector's element type") {
      return this->try_erase_at_base(detail::get_operations_for<T>(), detail::metadata_for<T>, index);
    }
  }

  /**
   * @brief Rust `VecDeque::insert` equivalent: constructs a new element in place
   * at logical index @p index, shifting elements to make room.
   *
   * Composed entirely out of the public `rotate_left`/`rotate_right`/`try_emplace_front`
   * building blocks rather than a bespoke shifting routine: `rotate_left(index)` brings
   * the future predecessor of the new element to the front (cost
   * `O(min(index, len - index))`, picked automatically by `rotate_left_base`),
   * `try_emplace_front` places the new element (O(1) amortized), and
   * `rotate_right(index)` restores relative order with the new element now sitting
   * at `index`. If construction fails, the first rotation is undone so the deque is
   * left exactly as it was found.
   */
  template <typename... Args>
  [[nodiscard]] result<T &> try_emplace_at(size_type index, Args &&...args) & noexcept RELOCO_LIFETIMEBOUND {
    if (index > this->len_)
      return reloco::unexpected(error::out_of_bounds);
    if (index == this->len_)
      return try_emplace_back(std::forward<Args>(args)...);
    if (index == 0)
      return try_emplace_front(std::forward<Args>(args)...);

    auto reserved = try_reserve(this->len_ + 1);
    if (!reserved)
      return reloco::unexpected(reserved.error());

    this->rotate_left(index);
    auto pushed = try_emplace_front(std::forward<Args>(args)...);
    if (!pushed) {
      const auto err = pushed.error();
      // Restore the original arrangement; `len_` is unchanged since the push failed.
      this->rotate_right(index);
      return reloco::unexpected(err);
    }
    this->rotate_right(index);

    return (*this)[index];
  }

  [[nodiscard]] result<void> try_insert_at(size_type index, const T &value) & noexcept {
    auto res = try_emplace_at(index, value);
    return res ? result<void>{} : reloco::unexpected(res.error());
  }

  [[nodiscard]] result<void> try_insert_at(size_type index, T &&value) & noexcept {
    auto res = try_emplace_at(index, std::move(value));
    return res ? result<void>{} : reloco::unexpected(res.error());
  }

  /** @brief Rust `VecDeque::swap(a, b)`: exchanges the elements at indices @p a and @p b. */
  void swap_at(size_type a, size_type b) & noexcept {
    RELOCO_ASSERT(a < this->len_ && b < this->len_, "reloco deque: swap_at index out of bounds");
    if (a == b)
      return;
    RELOCO_UNSAFE("a and b are distinct indices below len_ (asserted above): the pointers name two live elements, "
                  "swapped once (Rust's ptr::swap)") {
      T *pa = std::addressof((*this)[a]);
      T *pb = std::addressof((*this)[b]);
      using std::swap;
      swap(*pa, *pb);
    }
  }

  /**
   * @brief Rust `VecDeque::swap_remove_back` equivalent: swaps the element at
   * @p index with the last element, then pops the back. O(1) instead of
   * `try_erase_at`'s O(min(index, len - index)) shift, at the cost of not
   * preserving relative order.
   */
  [[nodiscard]] result<void> try_swap_remove_back(size_type index) & noexcept {
    if (index >= this->len_)
      return reloco::unexpected(error::out_of_bounds);
    const size_type last = this->len_ - 1;

    if (index != last)
      swap_at(index, last);

    return try_pop_back();
  }

  /**
   * @brief Rust `VecDeque::swap_remove_front` equivalent: swaps the element at
   * @p index with the first element, then pops the front. O(1) instead of
   * `try_erase_at`'s O(min(index, len - index)) shift, at the cost of not
   * preserving relative order.
   */
  [[nodiscard]] result<void> try_swap_remove_front(size_type index) & noexcept {
    if (index >= this->len_)
      return reloco::unexpected(error::out_of_bounds);

    if (index != 0)
      swap_at(index, 0);

    return try_pop_front();
  }

  /**
   * @brief Rust `slice::contains` equivalent: `true` if any element compares
   * equal to @p value via `operator==`. Walks both physical slices from
   * `as_slices()` so wrapping is handled transparently.
   */
  [[nodiscard]] bool contains(const T &value) const & noexcept {
    auto [s1, s2] = as_slices();
    return s1.contains(value) || s2.contains(value);
  }

private:
  template <typename... Args> result<T &> try_emplace_front_slow(Args &&...args) noexcept RELOCO_LIFETIMEBOUND {
    const std::size_t new_cap = this->cap_ == 0 ? 8 : (this->cap_ * 3 + 1) / 2;
    auto res = try_reserve(new_cap);
    if (!res)
      RELOCO_UNLIKELY { return reloco::unexpected(res.error()); }
    if (this->len_ >= this->cap_)
      RELOCO_UNLIKELY { return reloco::unexpected(error::capacity_exceeded); }

    // Now retry the fast path which is guaranteed to succeed
    this->head_ = (this->head_ == 0) ? this->cap_ - 1 : this->head_ - 1;
    RELOCO_UNSAFE(
        "the reserve above left len_ below cap_, checked: the slot before head_ (wrapping) holds no element") {
      T *ptr = static_cast<T *>(this->data_) + this->head_;
      auto ctor_res = construction_helpers::try_construct<T>(this->get_allocator(), ptr, std::forward<Args>(args)...);
      if (!ctor_res) {
        this->head_ = (this->head_ == this->cap_ - 1) ? 0 : this->head_ + 1;
        return reloco::unexpected(ctor_res.error());
      }
      ++this->len_;
      return *ptr;
    }
  }

  template <typename... Args> result<T &> try_emplace_back_slow(Args &&...args) noexcept RELOCO_LIFETIMEBOUND {
    const std::size_t new_cap = this->cap_ == 0 ? 8 : (this->cap_ * 3 + 1) / 2;
    auto res = try_reserve(new_cap);
    if (!res)
      RELOCO_UNLIKELY { return reloco::unexpected(res.error()); }
    if (this->len_ >= this->cap_)
      RELOCO_UNLIKELY { return reloco::unexpected(error::capacity_exceeded); }

    std::size_t tail = this->head_ + this->len_;
    if (tail >= this->cap_)
      tail -= this->cap_;

    RELOCO_UNSAFE("the reserve above left len_ below cap_, checked: the slot at tail holds no element") {
      T *ptr = static_cast<T *>(this->data_) + tail;
      auto ctor_res = construction_helpers::try_construct<T>(this->get_allocator(), ptr, std::forward<Args>(args)...);
      if (!ctor_res)
        return reloco::unexpected(ctor_res.error());

      ++this->len_;
      return *ptr;
    }
  }
};

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "vector_base.ipp"
#endif

} // namespace detail

} // namespace reloco
