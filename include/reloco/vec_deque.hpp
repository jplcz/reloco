#pragma once
#include "vector.hpp"

namespace reloco {

template <typename T> class RELOCO_OWNER vec_deque : public detail::typed_deque_base<T, detail::heap_deque_base> {
  using base = detail::typed_deque_base<T, detail::heap_deque_base>;

public:
  using value_type = T;
  using allocator_type = allocator_ref;
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;

  /**
   * @brief Constructs an empty deque with no allocation.
   */
  constexpr vec_deque() noexcept = default;

  /**
   * @brief Constructs an empty deque using a specific allocator.
   */
  constexpr explicit vec_deque(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : base(alloc) {}

  vec_deque(const vec_deque &) = delete;
  vec_deque &operator=(const vec_deque &) = delete;

  vec_deque(vec_deque &&other) noexcept : base(other.get_allocator()) {
    this->move_construct_from_base(std::move(other));
  }

  vec_deque &operator=(vec_deque &&other) noexcept {
    if (this != &other) {
      RELOCO_UNSAFE("the operations and metadata passed are T's own, the element type of both deques") {
        this->move_assign_from_base(detail::get_operations_for<T>(), detail::metadata_for<T>, std::move(other));
      }
    }
    return *this;
  }

  ~vec_deque() noexcept {
    RELOCO_UNSAFE("the operations and metadata are T's own, matching the elements this container holds; the destructor "
                  "ends them once") {
      this->deallocate_elements(detail::get_operations_for<T>(), detail::metadata_for<T>);
    }
  }

  // ---- Factories ----

  [[nodiscard]] static result<vec_deque> try_allocate(allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                      size_type initial_cap = 0) noexcept {
    vec_deque deque(alloc);
    if (initial_cap > 0) {
      auto res = deque.try_reserve(initial_cap);
      if (!res)
        return reloco::unexpected(res.error());
    }
    return deque;
  }

  [[nodiscard]] static result<vec_deque> try_create(size_type initial_cap = 0) noexcept {
    return try_allocate(default_allocator(), initial_cap);
  }

  /// Copies @p items into a new deque (`T` must be copy-constructible).
  [[nodiscard]] static result<vec_deque> try_allocate_from(allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                           span<const T> items) noexcept {
    auto deque = try_allocate(alloc, items.size());
    if (!deque)
      return deque;
    if (auto res = deque->try_append(items); !res)
      return reloco::unexpected(res.error());
    return deque;
  }

  [[nodiscard]] static result<vec_deque> try_create_from(span<const T> items) noexcept {
    return try_allocate_from(default_allocator(), items);
  }

  // ---- Fallible Cloning ----

  [[nodiscard]] result<vec_deque> try_clone(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
    auto res = try_allocate(alloc, this->size());
    if (!res)
      return reloco::unexpected(res.error());
    vec_deque clone = std::move(*res);

    auto ops = detail::get_operations_for<T>();
    const auto &type = detail::metadata_for<T>;

    RELOCO_UNSAFE("ops is T's operation table, never null") {
      if (!ops->clone_range) {
        return reloco::unexpected(error::unsupported_operation);
      }
    }

    // A vec_deque can be wrapped, so we must clone its physical slices sequentially.
    // We clone them directly into the contiguous layout of the newly allocated target.
    auto [s1, s2] = this->as_slices();

    if (!s1.empty()) {
      RELOCO_UNSAFE("clone was reserved for size() elements; s1 is the first slice of this deque's live elements, "
                    "copied to the start of clone's empty storage") {
        auto cr1 = ops->clone_range(type, s1.data(), clone.data_, s1.size(), alloc);
        if (!cr1)
          return reloco::unexpected(cr1.error());
        clone.len_ += s1.size();
      }
    }

    if (!s2.empty()) {
      RELOCO_UNSAFE("clone was reserved for size() elements; s2 is the second slice, copied right after s1's copies") {
        auto cr2 = ops->clone_range(type, s2.data(), static_cast<T *>(clone.data_) + s1.size(), s2.size(), alloc);
        if (!cr2)
          return reloco::unexpected(cr2.error());
        clone.len_ += s2.size();
      }
    }

    return clone;
  }

  /** @brief A deep copy in memory of this deque's allocator. */
  [[nodiscard]] result<vec_deque> try_clone() const noexcept { return try_clone(this->get_allocator()); }

  [[nodiscard]] static result<void> try_clone_at(const allocator_ref alloc, vec_deque *storage,
                                                 const vec_deque &source) noexcept {
    RELOCO_UNSAFE("Constructs the value in place, in storage this object owns that holds no live value yet.") {
      auto res = source.try_clone(alloc);
      if (!res)
        return reloco::unexpected(res.error());
      new (storage) vec_deque(std::move(*res));
      return {};
    }
  }
};

/**
 * @brief `vec_deque<T>` is unconditionally trivially relocatable.
 * Its state consists entirely of a heap pointer, size/capacity/head indices,
 * and an allocator reference, with no self-references.
 */
template <typename T>
struct RELOCO_UNSAFE("it holds pointers to memory it owns or shares, sizes and an allocator reference: nothing refers "
                     "to its own address, so copying its bytes moves it")
    is_trivially_relocatable<vec_deque<T>> : std::true_type {};

/**
 * @brief Adapts `vec_deque<T>` for collection views.
 * Notice that `has_data` is `false` because the queue might wrap around physically.
 */
template <typename T> struct collection_view_traits<reloco::vec_deque<T>> {
  using element_type = T;
  static constexpr bool is_random_access = true;
  static constexpr bool has_data = false;
  static constexpr bool is_mutable = true;

  static std::size_t size(const reloco::vec_deque<T> &c) noexcept { return c.size(); }
  static bool empty(const reloco::vec_deque<T> &c) noexcept { return c.empty(); }
  static T &at(reloco::vec_deque<T> &c, std::size_t index) noexcept { return c[index]; }
  static const T &at(const reloco::vec_deque<T> &c, std::size_t index) noexcept { return c[index]; }
};

/**
 * @brief Adapts `vec_deque<T>` for `mutable_container_ref`.
 */
template <typename T> struct container_ref_traits<reloco::vec_deque<T>> {
  using element_type = std::decay_t<T>;
  static constexpr bool is_associative = false;

  static std::size_t size(const reloco::vec_deque<T> &c) noexcept { return c.size(); }
  static bool empty(const reloco::vec_deque<T> &c) noexcept { return c.empty(); }
  static void clear(reloco::vec_deque<T> &c) noexcept { c.clear(); }
  static T &at(reloco::vec_deque<T> &c, std::size_t index) noexcept { return c[index]; }

  static result<void> try_push_back(reloco::vec_deque<T> &c, T value) noexcept {
    return c.try_push_back(std::move(value));
  }

  static result<void> try_push_front(reloco::vec_deque<T> &c, T value) noexcept {
    return c.try_push_front(std::move(value));
  }

  static result<void> try_insert_at(reloco::vec_deque<T> &c, std::size_t index, T value) noexcept {
    return c.try_insert_at(index, std::move(value));
  }

  static result<void> try_erase_at(reloco::vec_deque<T> &c, std::size_t index) noexcept {
    return c.try_erase_at(index);
  }
};

} // namespace reloco
