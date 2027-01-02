// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// The two plugin libraries' entry points, as the test program sees them.
// plugin.cpp defines one set per plugin, named by SO_TEST_PLUGIN (a or b).

#pragma once

#include "so_slots.hpp"

#include <reloco/optional.hpp>
#include <reloco/park.hpp>

#include <cstddef>
#include <cstdint>

#if defined(_WIN32)
#define SO_PLUGIN_IMPORT extern "C" __declspec(dllimport)
#else
#define SO_PLUGIN_IMPORT extern "C"
#endif

#define SO_TEST_PLUGIN_FUNCTIONS(attr, p)                                                                              \
  attr void p##_set_pointer(int *value) noexcept;                                                                      \
  attr int *p##_get_pointer() noexcept;                                                                                \
  attr void p##_set_record(std::int64_t first) noexcept;                                                               \
  attr std::int64_t p##_get_record() noexcept;                                                                         \
  attr std::int64_t p##_bump_cpu() noexcept;                                                                           \
  attr std::int64_t p##_bump_singleton() noexcept;                                                                     \
  attr std::int64_t p##_bump_registry() noexcept;                                                                      \
  attr std::size_t p##_slot_index() noexcept;                                                                          \
  attr std::int64_t p##_add_local_slot(std::int64_t value) noexcept;                                                   \
  attr so_masked_bytes p##_mask(int *pointer) noexcept;                                                                \
  attr int *p##_unmask(so_masked_bytes masked) noexcept;                                                               \
  attr void p##_current_thread(reloco::optional<reloco::thread_handle> *out) noexcept;                                 \
  attr bool p##_park_for(std::int64_t millis) noexcept;                                                                \
  attr int p##_fire_fault(int value) noexcept;                                                                         \
  attr bool p##_can_fail() noexcept;                                                                                   \
  attr void p##_type_ids(reloco::type_id *shared, reloco::type_id *module_local,                                       \
                         reloco::type_id *module_local_ref) noexcept

SO_TEST_PLUGIN_FUNCTIONS(SO_PLUGIN_IMPORT, a);
SO_TEST_PLUGIN_FUNCTIONS(SO_PLUGIN_IMPORT, b);
