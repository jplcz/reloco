// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// One plugin library (compiled twice, SO_TEST_PLUGIN=a and b): a
// RELOCO_SHARED consumer of the core library that only sees declarations.

#include "reloco/lifetime.hpp"
#include "so_slots.hpp"

#include <reloco/duration.hpp>
#include <reloco/masked_pointer.hpp>
#include <reloco/park.hpp>

#include <cstring>
#include <functional>

#if defined(_WIN32)
#define SO_PLUGIN_EXPORT                                                                                               \
  RELOCO_UNSAFE_ATTR("SO_FN puts the plugin's own name in front, so no other module defines it")                       \
  extern "C" __declspec(dllexport)
#else
#define SO_PLUGIN_EXPORT                                                                                               \
  RELOCO_UNSAFE_ATTR("SO_FN puts the plugin's own name in front, so no other module defines it")                       \
  extern "C" __attribute__((visibility("default")))
#endif

#define SO_CAT_(a, b) a##b
#define SO_CAT(a, b) SO_CAT_(a, b)
#define SO_FN(name) SO_CAT(SO_TEST_PLUGIN, SO_CAT(_, name))

namespace {

// tls_provider<T, Tag>::get() yields result<T &> or result<T>,
// depending on the model and T.
template <typename T> [[nodiscard]] T value_of(T value) noexcept { return value; }

using pointer_slot = reloco::tls_provider<int *, so_test::pointer_tag>;
using record_slot = reloco::tls_provider<so_test::record, so_test::record_tag>;

} // namespace

SO_PLUGIN_EXPORT void SO_FN(set_pointer)(int *value) noexcept { (void)pointer_slot::set(value); }

SO_PLUGIN_EXPORT int *SO_FN(get_pointer)() noexcept {
  const auto slot = pointer_slot::get();
  return slot.has_value() ? value_of(*slot) : nullptr;
}

SO_PLUGIN_EXPORT void SO_FN(set_record)(std::int64_t first) noexcept {
  so_test::record r;
  r.values[0] = first;
  (void)record_slot::set(r);
}

SO_PLUGIN_EXPORT std::int64_t SO_FN(get_record)() noexcept {
  const auto slot = record_slot::get();
  return slot.has_value() ? slot->values[0] : -1;
}

SO_PLUGIN_EXPORT std::int64_t SO_FN(bump_cpu)() noexcept {
  const so_test::no_migration pinned;
  return ++reloco::per_cpu_provider<so_test::counter, so_test::cpu_tag>::get().hits;
}

SO_PLUGIN_EXPORT std::int64_t SO_FN(bump_singleton)() noexcept {
  RELOCO_UNSAFE("tests run on one thread, holding the instance only through this pointer") {
    auto instance = reloco::fallible_singleton<so_test::counter>::instance();
    return instance.has_value() ? ++(*instance)->hits : -1;
  }
}

SO_PLUGIN_EXPORT std::int64_t SO_FN(bump_registry)() noexcept {
  RELOCO_UNSAFE("tests run on one thread, holding the instance only through this pointer") {
    auto instance = reloco::atomic_fallible_singleton<so_test::registry>::instance();
    return instance.has_value() ? ++(*instance)->entries : -1;
  }
}

SO_PLUGIN_EXPORT std::size_t SO_FN(slot_index)() noexcept {
  return reloco::tls_slot_index<std::int64_t, so_test::index_tag>::get();
}

SO_PLUGIN_EXPORT std::int64_t SO_FN(add_local_slot)(std::int64_t value) noexcept {
  auto total = reloco::tls_local_slots<>::with_or_create<std::int64_t, so_test::index_tag>(
      0, [value](std::int64_t &slot) noexcept { return slot += value; });
  return total ? *total : -1;
}

SO_PLUGIN_EXPORT so_masked_bytes SO_FN(mask)(int *pointer) noexcept {
  const reloco::masked_pointer<int> masked(pointer);
  static_assert(sizeof(masked) <= sizeof(so_masked_bytes));
  so_masked_bytes out{};
  RELOCO_UNSAFE("Copying a masked pointer's raw bytes in and out is the point of these two test-only functions: a "
                "pointer masked in one module must unmask in another.") {
    std::memcpy(out.bytes, static_cast<const void *>(&masked), sizeof(masked));
  }
  return out;
}

// masked_pointer::get() is RELOCO_LIFETIMEBOUND by design, so the decoded
// pointer does not outlive its masked holder; this test returns it anyway,
// as the address to compare.
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunknown-warning-option"
#pragma clang diagnostic ignored "-Wlifetime-safety-return-stack-addr"
#pragma clang diagnostic ignored "-Wreturn-stack-address"
#endif
SO_PLUGIN_EXPORT int *SO_FN(unmask)(so_masked_bytes in) noexcept {
  reloco::masked_pointer<int> masked;
  RELOCO_UNSAFE("Copying a masked pointer's raw bytes in and out is the point of these two test-only functions: a "
                "pointer masked in one module must unmask in another.") {
    std::memcpy(static_cast<void *>(&masked), in.bytes, sizeof(masked));
  }
  return masked.get();
}
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

SO_PLUGIN_EXPORT void SO_FN(current_thread)(reloco::optional<reloco::thread_handle> *out) noexcept {
  RELOCO_UNSAFE("the C interface: callers pass valid out-pointers") { out->emplace(reloco::this_thread::current()); }
}

SO_PLUGIN_EXPORT bool SO_FN(park_for)(std::int64_t millis) noexcept {
  return reloco::this_thread::park_timeout(reloco::duration::from_millis(static_cast<std::uint64_t>(millis)));
}

namespace {
// One per plugin, deliberately TU-local: two modules' private copies of "the
// same" registered type, which only RELOCO_TYPE_ID_BY_NAME joins.
struct module_local_type {};
} // namespace
RELOCO_TYPE_ID_NAME(module_local_type, "so_test::module_local_type");

SO_PLUGIN_EXPORT void SO_FN(type_ids)(reloco::type_id *shared, reloco::type_id *module_local,
                                      reloco::type_id *module_local_ref) noexcept {
  RELOCO_UNSAFE("the C interface: callers pass valid out-pointers") {
    *shared = reloco::type_id_of<so_test::cross_module_fault>();
    *module_local = reloco::type_id_of<module_local_type>();
    *module_local_ref = reloco::type_id_of<const module_local_type &>(); // as a fault-point argument would carry it
  }
}

namespace {
reloco::result<void> may_fail() noexcept {
  RELOCO_FAULT_FAIL(so_test::cross_module_failure, reloco::error::io_error);
  return {};
}
} // namespace

/** Whether the fault point in this module let it pass. */
SO_PLUGIN_EXPORT bool SO_FN(can_fail)() noexcept { return may_fail().has_value(); }

SO_PLUGIN_EXPORT int SO_FN(fire_fault)(int value) noexcept {
  RELOCO_FAULT_POINT_ARGS(so_test::cross_module_fault, value);
  return value;
}
