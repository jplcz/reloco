// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// State shared by the shared-object test (see CMakeLists.txt's
// jplcz_reloco_shared_objects_*): owned by the core library (core.cpp,
// which is also the RELOCO_SHARED_BUILD translation unit) and used from
// two plugin libraries (plugin.cpp) and the test program, all built with
// -fvisibility=hidden. Declared the way a library header would: each
// *_DECLARE_API right after its type, with the library's own export switch.

#pragma once

#include <reloco/atomic_context.hpp>
#include <reloco/fallible_singleton.hpp>
#include <reloco/fault_injection.hpp>
#include <reloco/per_cpu_provider.hpp>
#include <reloco/tls_provider.hpp>
#include <reloco/tls_slot_vector.hpp>
#include <reloco/type_id.hpp>

#include <cstdint>

#if defined(_WIN32) && defined(SO_TEST_BUILDING_CORE)
#define SO_CORE_API __declspec(dllexport)
#elif defined(_WIN32)
#define SO_CORE_API __declspec(dllimport)
#else
#define SO_CORE_API
#endif

namespace so_test {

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
struct record_tag {};
struct cpu_tag {};
struct index_tag {};

// Larger than a pointer and non-trivial (heap-allocated under the pthread
// model, dynamically initialized under the thread_local one).
struct record {
  RELOCO_UNSAFE("a fixed payload compared across modules, indexed within its four values")
  std::int64_t values[4] = {1, 2, 3, 4};
  record() noexcept {} // NOLINT(modernize-use-equals-default): deliberately non-trivial
};

struct counter {
  std::int64_t hits = 0;
};

struct registry {
  std::int64_t entries = 0;
};

// A fault point fired in one plugin and armed from the test program: its
// Tag is matched across modules by type_id, so it is registered by name.
struct cross_module_fault {};
struct cross_module_failure {};

} // namespace so_test

// A masked pointer's bytes, so it can cross the C interface.
struct so_masked_bytes {
  RELOCO_UNSAFE("the C interface: a masked pointer's bytes, copied whole") alignas(16) unsigned char bytes[32];
};

RELOCO_TYPE_ID_NAME(so_test::cross_module_fault, "so_test::cross_module_fault");
RELOCO_TYPE_ID_NAME(so_test::cross_module_failure, "so_test::cross_module_failure");

RELOCO_TLS_DECLARE_API(SO_CORE_API, int *, so_test::pointer_tag);
RELOCO_TLS_DECLARE_API(SO_CORE_API, so_test::record, so_test::record_tag);
RELOCO_PER_CPU_DECLARE_API(SO_CORE_API, so_test::counter, so_test::cpu_tag);
RELOCO_SINGLETON_DECLARE_API(SO_CORE_API, so_test::counter);
RELOCO_ATOMIC_SINGLETON_DECLARE_API(SO_CORE_API, so_test::registry);
RELOCO_TLS_SLOT_INDEX_DECLARE_API(SO_CORE_API, std::int64_t, so_test::index_tag);
