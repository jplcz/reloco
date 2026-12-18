// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// The slots' owning translation unit (RELOCO_TLS_DEFINE/
// RELOCO_PER_CPU_DEFINE). In the RELOCO_SHARED test binary it is also the
// RELOCO_SHARED_BUILD translation unit, so it also provides reloco's own
// RELOCO_API definitions (park.ipp's parker among them) via reloco_compile.hpp.

#if defined(RELOCO_SHARED)
#define RELOCO_SHARED_BUILD
#include "reloco/lifetime.hpp"
#include <reloco/reloco_compile.hpp>
#endif

#include "slots.hpp"

#include <functional>

RELOCO_TLS_DEFINE(int *, slot_ownership::pointer_tag);
RELOCO_TLS_DEFINE(std::int32_t, slot_ownership::value_tag);
RELOCO_TLS_DEFINE(slot_ownership::record, slot_ownership::record_tag);
RELOCO_PER_CPU_DEFINE(slot_ownership::cpu_block, slot_ownership::cpu_tag);
RELOCO_SINGLETON_DEFINE(slot_ownership::settings);
RELOCO_ATOMIC_SINGLETON_DEFINE(slot_ownership::registry);
RELOCO_TLS_SLOT_INDEX_DEFINE(std::int64_t, slot_ownership::index_tag);

namespace slot_ownership {

namespace {

// tls_provider<T, Tag>::get() returns result<reference_wrapper<T>> or
// result<T>, depending on the model (see tls_provider.hpp).
template <typename T> [[nodiscard]] T value_of(std::reference_wrapper<T> ref RELOCO_LIFETIMEBOUND) noexcept {
  return ref.get();
}
template <typename T> [[nodiscard]] T value_of(T value) noexcept { return value; }

} // namespace

int *owner_pointer() noexcept {
  const auto slot = reloco::tls_provider<int *, pointer_tag>::get();
  return slot.has_value() ? value_of(*slot) : nullptr;
}

std::int32_t owner_value() noexcept {
  const auto slot = reloco::tls_provider<std::int32_t, value_tag>::get();
  return slot.has_value() ? value_of(*slot) : -1;
}

std::int64_t owner_record() noexcept {
  const auto slot = reloco::tls_provider<record, record_tag>::get();
  return slot.has_value() ? slot->get().values[0] : -1;
}

std::int64_t owner_cpu_hits() noexcept {
  const no_migration pinned;
  return reloco::per_cpu_provider<cpu_block, cpu_tag>::get().hits;
}

settings *owner_settings() noexcept {
  RELOCO_UNSAFE("tests run on one thread, holding the instance only through this pointer") {
    auto instance = reloco::fallible_singleton<settings>::instance();
    return instance.has_value() ? *instance : nullptr;
  }
}

registry *owner_registry() noexcept {
  RELOCO_UNSAFE("tests run on one thread, holding the instance only through this pointer") {
    auto instance = reloco::atomic_fallible_singleton<registry>::instance();
    return instance.has_value() ? *instance : nullptr;
  }
}

std::size_t owner_slot_index() noexcept { return reloco::tls_slot_index<std::int64_t, index_tag>::get(); }

} // namespace slot_ownership
