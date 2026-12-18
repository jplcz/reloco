// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// The slots under test, declared the way a library header would: each
// RELOCO_TLS_DECLARE/RELOCO_PER_CPU_DECLARE right after its Tag, so every
// translation unit that can name the slot also sees its declaration.
// owner.cpp owns (defines) them; test_slot_ownership.cpp only uses them.

#pragma once

#include <reloco/atomic_context.hpp>
#include <reloco/fallible_singleton.hpp>
#include <reloco/per_cpu_provider.hpp>
#include <reloco/tls_provider.hpp>
#include <reloco/tls_slot_vector.hpp>

#include <cstddef>
#include <cstdint>

namespace slot_ownership {

// What a kernel caller does before touching per-CPU data (disable preemption). Under the hosted per-CPU models a
// thread never changes CPU, so there is nothing to disable: the scope only tells reloco-atomic-context where the
// atomic section is.
struct RELOCO_ATOMIC_SCOPE no_migration {
  no_migration() noexcept {}
  ~no_migration() noexcept {}
  no_migration(const no_migration &) = delete;
  no_migration &operator=(const no_migration &) = delete;
};

struct pointer_tag {};
struct value_tag {};
struct record_tag {};
struct cpu_tag {};

// Bigger than a pointer and non-trivial: the pthread model's heap-allocated
// specialization, and dynamic TLS initialization under the thread_local model.
struct record {
  RELOCO_UNSAFE("a fixed payload, indexed within its four values") std::int64_t values[4] = { 0, 0, 0, 0 };
  record() noexcept {} // NOLINT(modernize-use-equals-default): deliberately non-trivial
};

struct cpu_block {
  std::int64_t hits;
};

struct settings {
  std::int64_t level = 1;
};

struct registry {
  std::int64_t entries = 0;
};

struct index_tag {};

// Owner-side accessors, compiled only into owner.cpp: they read each slot
// through the owner's own instantiation.
[[nodiscard]] int *owner_pointer() noexcept;
[[nodiscard]] std::int32_t owner_value() noexcept;
[[nodiscard]] std::int64_t owner_record() noexcept;
[[nodiscard]] std::int64_t owner_cpu_hits() noexcept;
[[nodiscard]] settings *owner_settings() noexcept;
[[nodiscard]] registry *owner_registry() noexcept;
[[nodiscard]] std::size_t owner_slot_index() noexcept;

} // namespace slot_ownership

RELOCO_TLS_DECLARE(int *, slot_ownership::pointer_tag);
RELOCO_TLS_DECLARE(std::int32_t, slot_ownership::value_tag);
RELOCO_TLS_DECLARE(slot_ownership::record, slot_ownership::record_tag);
RELOCO_PER_CPU_DECLARE(slot_ownership::cpu_block, slot_ownership::cpu_tag);
RELOCO_SINGLETON_DECLARE(slot_ownership::settings);
RELOCO_ATOMIC_SINGLETON_DECLARE(slot_ownership::registry);
RELOCO_TLS_SLOT_INDEX_DECLARE(std::int64_t, slot_ownership::index_tag);
