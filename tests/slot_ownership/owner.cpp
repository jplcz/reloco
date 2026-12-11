// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// The slots' owning translation unit (RELOCO_TLS_DEFINE/
// RELOCO_PER_CPU_DEFINE). In the RELOCO_SHARED test binary it is also the
// RELOCO_SHARED_BUILD translation unit, so it owns reloco's own parker slot
// (park.hpp) via reloco_compile.hpp too.

#if defined(RELOCO_SHARED)
#define RELOCO_SHARED_BUILD
#include <reloco/reloco_compile.hpp>
#endif

#include "slots.hpp"

#include <functional>

RELOCO_TLS_DEFINE(int *, slot_ownership::pointer_tag);
RELOCO_TLS_DEFINE(std::int32_t, slot_ownership::value_tag);
RELOCO_TLS_DEFINE(slot_ownership::record, slot_ownership::record_tag);
RELOCO_PER_CPU_DEFINE(slot_ownership::cpu_block, slot_ownership::cpu_tag);

namespace slot_ownership {

namespace {

// tls_provider<T, Tag>::get() returns result<reference_wrapper<T>> or
// result<T>, depending on the model (see tls_provider.hpp).
template <typename T> [[nodiscard]] T value_of(std::reference_wrapper<T> ref) noexcept { return ref.get(); }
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

std::int64_t owner_cpu_hits() noexcept { return reloco::per_cpu_provider<cpu_block, cpu_tag>::get().hits; }

} // namespace slot_ownership
