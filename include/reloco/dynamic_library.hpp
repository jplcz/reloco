// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file dynamic_library.hpp
 * @brief `reloco::dynamic_library`: that of the system being built for, `posix/dynamic_library.hpp` or
 * `windows/dynamic_library.hpp`. `RELOCO_HAS_LIBRARIES` says whether there is one.
 */

#include "posix/dynamic_library.hpp"
#include "windows/dynamic_library.hpp"

#if RELOCO_HAS_DYNAMIC_LIBRARY
#define RELOCO_HAS_LIBRARIES 1
namespace reloco {
using reloco::posix::dynamic_library;
using reloco::posix::dynamic_library_options;
using reloco::posix::library_symbol;
} // namespace reloco
#elif RELOCO_HAS_WINDOWS_LIBRARY
#define RELOCO_HAS_LIBRARIES 1
namespace reloco {
using reloco::windows::dynamic_library;
using reloco::windows::dynamic_library_options;
using reloco::windows::library_symbol;
} // namespace reloco
#else
#define RELOCO_HAS_LIBRARIES 0
#endif
