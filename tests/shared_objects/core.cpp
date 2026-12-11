// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// The core shared library: reloco's own RELOCO_SHARED_BUILD translation unit
// (reloco_compile.hpp) and the owner of every slot in so_slots.hpp.

#define SO_TEST_BUILDING_CORE
#include <reloco/reloco_compile.hpp>

#include "so_slots.hpp"

RELOCO_TLS_DEFINE_API(SO_CORE_API, int *, so_test::pointer_tag);
RELOCO_TLS_DEFINE_API(SO_CORE_API, so_test::record, so_test::record_tag);
RELOCO_PER_CPU_DEFINE_API(SO_CORE_API, so_test::counter, so_test::cpu_tag);
RELOCO_SINGLETON_DEFINE_API(SO_CORE_API, so_test::counter);
RELOCO_ATOMIC_SINGLETON_DEFINE_API(SO_CORE_API, so_test::registry);
RELOCO_TLS_SLOT_INDEX_DEFINE_API(SO_CORE_API, std::int64_t, so_test::index_tag);
