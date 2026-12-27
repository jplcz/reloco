// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once
#include <cstddef>
#include <new>
#include <reloco/lifetime.hpp>

namespace reloco {

/*
 * @class uninit
 * @brief Storage for a T that may not be initialized (Rust: `MaybeUninit<T>`).
 *
 * @details
 * The slot does not track whether it holds a value. Every accessor is in the
 * unsafe tier (`RELOCO_UNSAFE`): its caller states, in the unsafe block's
 * reason, why the slot is (or is not) initialized at that point.
 *
 * @code
 * reloco::uninit<TelemetryPacket> pkt;
 * RELOCO_UNSAFE("pkt is empty: written once, read, then destroyed") {
 *   pkt.write(0x01, 100);
 *   transmit(pkt.get());
 *   pkt.destroy();
 * }
 * @endcode
 */
template <typename T> class RELOCO_OWNER uninit {
public:
  /**
   * @brief Allocates the memory but leaves it completely uninitialized.
   * @note Starts in the 'consumed' (empty/invalid) state.
   */
  // ReSharper disable once CppPossiblyUninitializedMember
  constexpr uninit() noexcept {} // NOLINT(*-pro-type-member-init)

  uninit(const uninit &) = delete;
  uninit &operator=(const uninit &) = delete;

  /**
   * @brief Constructs the object in-place.
   * @pre The memory must be uninitialized ('consumed').
   * @post The memory is now initialized ('unconsumed').
   */
  template <typename... Args>
  RELOCO_UNSAFE("callers ensure the slot is not initialized")
  [[nodiscard]] T &write(Args &&...args) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("callers ensure the slot is not initialized") {
      return *(new (&m_storage) T(std::forward<Args>(args)...));
    }
  }

  /**
   * @brief Escape hatch: Tells the compiler the memory was filled externally (e.g., via DMA).
   * @pre The memory must be uninitialized ('consumed').
   * @post The memory is now considered initialized ('unconsumed').
   */
  RELOCO_UNSAFE("callers ensure the memory holds an initialized T")
  [[nodiscard]] T *assume_init() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("this function's contract: callers ensure the memory holds an initialized T") {
      return std::launder(reinterpret_cast<T *>(&m_storage));
    }
  }

  /**
   * @brief Destroys the initialized object and returns the memory to the uninitialized state.
   * @pre The memory must be initialized ('unconsumed').
   * @post The memory is uninitialized ('consumed').
   */
  RELOCO_UNSAFE("callers ensure the slot is initialized")
  void destroy() & noexcept {
    RELOCO_UNSAFE("this function's contract: callers ensure the slot is initialized") {
      std::launder(reinterpret_cast<T *>(&m_storage))->~T();
    }
  }

  /**
   * @brief Safe read-only access to the initialized memory.
   * @pre The memory MUST be initialized ('unconsumed').
   */
  RELOCO_UNSAFE("callers ensure the slot is initialized")
  [[nodiscard]] const T &get() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("this function's contract: callers ensure the slot is initialized") {
      return *std::launder(reinterpret_cast<const T *>(&m_storage));
    }
  }

  RELOCO_UNSAFE("callers ensure the slot is initialized") [[nodiscard]] const T &get() const && = delete;

  /**
   * @brief Safe mutable access to the initialized memory.
   * @pre The memory MUST be initialized ('unconsumed').
   */
  RELOCO_UNSAFE("callers ensure the slot is initialized")
  [[nodiscard]] T &get_mut() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("this function's contract: callers ensure the slot is initialized") {
      return *std::launder(reinterpret_cast<T *>(&m_storage));
    }
  }

  /**
   * @brief Extracts the value via move-semantics and resets the state to uninitialized.
   * @pre The memory MUST be initialized ('unconsumed').
   * @post The memory is returned to the uninitialized ('consumed') state.
   */
  RELOCO_UNSAFE("callers ensure the slot is initialized")
  [[nodiscard]] T extract() & noexcept {
    RELOCO_UNSAFE("callers ensure the slot is initialized") {
      T val = std::move(get_mut());
      destroy(); // Optional depending on if T is trivially destructible, but good practice.
      return val;
    }
  }

private:
  // Guarantees exact size and alignment, but leaves it uninitialized
  RELOCO_UNSAFE("raw storage: holds a value only while the owner says it is initialized")
  alignas(T) std::byte m_storage[sizeof(T)];
};

} // namespace reloco
