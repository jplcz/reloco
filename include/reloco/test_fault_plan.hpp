// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_fault_plan.hpp
 * @brief Which steps of a test fail: each allocation, each call of a simulated device and each fault point asks the
 * same plan, which counts them.
 *
 * @code
 * reloco::result<void> my_disk::write(...) {
 *   RELOCO_RETURN_IF_ERROR(plan_.step("write of my_disk"));   // an error if it is the turn of this step
 *   ...
 * @endcode
 *
 * `RELOCO_TEST_EVERY_FAULT` of test_faults.hpp repeats a test with another step that fails. In all other tests none
 * fails, but the steps are counted.
 */

#pragma once

#include "allocator.hpp"
#include "call_location.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "fault_injection.hpp"
#include "guarded_mutex.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "spin_lock.hpp"
#include "sync_atomic.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::test {

/** @brief The steps that fail: @p count of them, from number @p first on, which is 1 for the first. */
struct fault_range {
  std::uint64_t first{1};
  std::uint64_t count{0};

  /** @brief As many as come. */
  static constexpr std::uint64_t all = ~std::uint64_t{0};

  [[nodiscard]] constexpr bool has(std::uint64_t step) const noexcept { return step >= first && step - first < count; }
};

/** @brief A step that failed. */
struct fault {
  std::uint64_t step;                 ///< Its number, from 1 on.
  const char *RELOCO_STATIC_STR what; ///< As `memory`.
  error why;
  call_location_ref where;
};

/** @brief Counts the steps of a test that can fail, and lets some of them fail. Threads may share it; then the order of
 * the steps may be another one each time. */
class fault_plan {
public:
  explicit fault_plan(fault_range failing = {}) noexcept : failing_(failing) {}
  fault_plan(const fault_plan &) = delete;
  fault_plan &operator=(const fault_plan &) = delete;

  /** @brief Asks whether the next step goes well. What can fail calls it before it does anything, and returns the
   * error.
   * @param what a name for people, as `write of the disk`. */
  RELOCO_EXPORT RELOCO_API result<void> step(const char *RELOCO_STATIC_STR what, error why = error::io_error,
                                             call_location_ref where = call_location_ref::current()) const noexcept;

  /** @brief Lets a step fail that is not counted, because the test has chosen it: see `RELOCO_INJECT`. */
  RELOCO_EXPORT RELOCO_API void fail_now(const char *RELOCO_STATIC_STR what, error why,
                                         call_location_ref where) const noexcept;

  /** @brief How many steps there were. */
  [[nodiscard]] std::uint64_t steps() const noexcept { return steps_.load(std::memory_order_acquire); }
  /** @brief Whether one has failed. */
  [[nodiscard]] bool happened() const noexcept { return faults_.load(std::memory_order_acquire) != 0; }
  /** @brief The first that failed. */
  [[nodiscard]] RELOCO_EXPORT RELOCO_API optional<fault> first_fault() const noexcept;
  [[nodiscard]] fault_range failing() const noexcept { return failing_; }

  [[nodiscard]] bool is_paused() const noexcept { return pauses_.load(std::memory_order_acquire) != 0; }
  class pause_guard;
  /** @brief `const auto calm = t.faults().pause();`: until it is destroyed no step is counted, and none fails. For what
   * looks at the result of a test, and not for what is tested. */
  [[nodiscard]] pause_guard pause() const noexcept RELOCO_LIFETIMEBOUND;

  class armed_thread;
  /** @brief `const auto armed = t.faults().on_this_thread();`: until it is destroyed the fault points that this thread
   * comes to are steps of the plan. A test does this for its own thread; others that it starts need it. */
  [[nodiscard]] armed_thread on_this_thread() const noexcept RELOCO_LIFETIMEBOUND;

private:
  /** @brief Keeps the first, and counts them. */
  RELOCO_API void note(const fault &one) const noexcept;

  fault_range failing_;
  // As wide as an address: many CPUs with 32 bits have no larger atomics.
  mutable sync_atomic<std::size_t> steps_{0};
  mutable sync_atomic<std::size_t> faults_{0};
  mutable sync_atomic<std::uint32_t> pauses_{0};
  guarded_mutex<optional<fault>, spin_lock> first_;
};

/** @brief See `fault_plan::pause`. */
class RELOCO_POINTER fault_plan::pause_guard {
public:
  explicit pause_guard(const fault_plan &plan RELOCO_LIFETIMEBOUND) noexcept : plan_(plan) {
    plan_.pauses_.fetch_add(1, std::memory_order_acq_rel);
  }
  ~pause_guard() { plan_.pauses_.fetch_sub(1, std::memory_order_acq_rel); }
  pause_guard(const pause_guard &) = delete;
  pause_guard &operator=(const pause_guard &) = delete;

private:
  const fault_plan &plan_;
};

inline fault_plan::pause_guard fault_plan::pause() const noexcept { return pause_guard(*this); }

/** @brief See `fault_plan::on_this_thread`. */
class RELOCO_POINTER fault_plan::armed_thread {
public:
  explicit armed_thread(const fault_plan &plan RELOCO_LIFETIMEBOUND) noexcept : ask_{plan}, armed_(ask_) {}
  armed_thread(const armed_thread &) = delete;
  armed_thread &operator=(const armed_thread &) = delete;

private:
  /** @brief What a fault point calls. */
  struct RELOCO_POINTER asks_plan {
    const fault_plan &plan;
    void operator()(bool &fails, error &why, const fault_site &site) const noexcept {
      fails = !plan.step(site.tag, why, call_location{site.file, site.line});
    }
  };
  asks_plan ask_;
  fault_injector<any_failure, bool, error, const fault_site> armed_;
};

inline fault_plan::armed_thread fault_plan::on_this_thread() const noexcept { return armed_thread(*this); }

/** @brief The state of the allocator of a test: each block is a step of the plan. */
class RELOCO_POINTER faulty_memory {
public:
  faulty_memory(const fault_plan &plan RELOCO_LIFETIMEBOUND, allocator_ref below RELOCO_LIFETIMEBOUND) noexcept
      : plan_(plan), below_(below) {}
  faulty_memory(const faulty_memory &) = delete;
  faulty_memory &operator=(const faulty_memory &) = delete;

  [[nodiscard]] const fault_plan &plan() const noexcept RELOCO_LIFETIMEBOUND { return plan_; }
  [[nodiscard]] allocator_ref below() const noexcept RELOCO_LIFETIMEBOUND { return below_; }
  [[nodiscard]] RELOCO_EXPORT RELOCO_API allocator_ref ref() const noexcept RELOCO_LIFETIMEBOUND;

private:
  const fault_plan &plan_;
  allocator_ref below_;
};

/** @brief Names the backend of `faulty_memory`. */
struct faulty_memory_tag {};

} // namespace reloco::test

namespace reloco {

/** @brief It has no way to make a block larger where it is. So what grows always asks for a new block, which can fail,
 * and always moves, which shows who still uses the old one. */
template <> struct allocator_traits<test::faulty_memory_tag> {
  using context_type = test::faulty_memory;

  RELOCO_UNSAFE("callers free the block exactly once, through this allocator")
  [[nodiscard]] static result<mem_block> allocate(value_ref<const context_type> ctx, std::size_t bytes,
                                                  std::size_t alignment) noexcept {
    RELOCO_RETURN_IF_ERROR(ctx->plan().step("memory", error::allocation_failed, call_location_ref::none()));
    RELOCO_UNSAFE("the contract of allocator_ref, handed on") { return ctx->below().allocate(bytes, alignment); }
  }
  RELOCO_UNSAFE("callers pass a block this allocator returned, with its size, and do not use it afterwards")
  static void deallocate(value_ref<const context_type> ctx, void *ptr, std::size_t bytes) noexcept {
    RELOCO_UNSAFE("the contract of allocator_ref, handed on") { ctx->below().deallocate(ptr, bytes); }
  }
};

} // namespace reloco

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "test_fault_plan.ipp"
#endif
