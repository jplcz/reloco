// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// The slots under test, declared the way a library header would: each
// RELOCO_TLS_DECLARE/RELOCO_PER_CPU_DECLARE right after its Tag, so every
// translation unit that can name the slot also sees its declaration.
// owner.cpp owns (defines) them; test_slot_ownership.cpp only uses them.

#pragma once

#include <reloco/per_cpu_provider.hpp>
#include <reloco/tls_provider.hpp>

#include <cstdint>

namespace slot_ownership {

struct pointer_tag {};
struct value_tag {};
struct record_tag {};
struct cpu_tag {};

// Bigger than a pointer and non-trivial: the pthread model's heap-allocated
// specialization, and dynamic TLS initialization under the thread_local model.
struct record {
  std::int64_t values[4] = {0, 0, 0, 0};
  record() noexcept {} // NOLINT(modernize-use-equals-default): deliberately non-trivial
};

struct cpu_block {
  std::int64_t hits;
};

// Owner-side accessors, compiled only into owner.cpp: they read each slot
// through the owner's own instantiation.
[[nodiscard]] int *owner_pointer() noexcept;
[[nodiscard]] std::int32_t owner_value() noexcept;
[[nodiscard]] std::int64_t owner_record() noexcept;
[[nodiscard]] std::int64_t owner_cpu_hits() noexcept;

} // namespace slot_ownership

RELOCO_TLS_DECLARE(int *, slot_ownership::pointer_tag);
RELOCO_TLS_DECLARE(std::int32_t, slot_ownership::value_tag);
RELOCO_TLS_DECLARE(slot_ownership::record, slot_ownership::record_tag);
RELOCO_PER_CPU_DECLARE(slot_ownership::cpu_block, slot_ownership::cpu_tag);
