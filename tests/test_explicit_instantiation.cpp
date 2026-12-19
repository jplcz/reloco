// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Explicit instantiations compile every member of these templates, including ones no other test calls.

#include <reloco/array.hpp>
#include <reloco/binary_heap.hpp>
#include <reloco/boxed_slice.hpp>
#include <reloco/btree_map.hpp>
#include <reloco/error.hpp>
#include <reloco/expected.hpp>
#include <reloco/external_vector.hpp>
#include <reloco/flat_hash_map.hpp>
#include <reloco/flat_map.hpp>
#include <reloco/flat_set.hpp>
#include <reloco/inline_flat_map.hpp>
#include <reloco/inline_string.hpp>
#include <reloco/inline_vector.hpp>
#include <reloco/lru_cache.hpp>
#include <reloco/map.hpp>
#include <reloco/optional.hpp>
#include <reloco/slot_map.hpp>
#include <reloco/sso_flat_map.hpp>
#include <reloco/sso_vector.hpp>
#include <reloco/string.hpp>
#include <reloco/tree_map.hpp>
#include <reloco/vec_deque.hpp>
#include <reloco/vector.hpp>
template struct reloco::array<int, 4>;
template class reloco::binary_heap<int>;
template class reloco::boxed_slice<int>;
template class reloco::btree_map<int, int>;
template class reloco::expected<int &, reloco::error>;
template class reloco::expected<const int &, reloco::error>;
template class reloco::external_vector<int>;
template class reloco::flat_hash_map<int, int>;
template class reloco::flat_map<int, int>;
template class reloco::flat_set<int>;
template class reloco::inline_flat_map<int, int, 4>;
template class reloco::basic_inline_string<16>;
template class reloco::inline_vector<int, 4>;
template class reloco::lru_cache<int, int>;
template class reloco::map<int, int>;
template class reloco::optional<int &>;
template class reloco::optional<const int &>;
template class reloco::slot_map<int>;
template class reloco::sso_flat_map<int, int, 4>;
template class reloco::sso_vector<int, 4>;
template class reloco::basic_string<char>;
template class reloco::tree_map<int, int>;
template class reloco::vec_deque<int>;
template class reloco::vector<int>;
