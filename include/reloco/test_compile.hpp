// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file test_compile.hpp
 * @brief `RELOCO_CASE`, for code that a compiler has to refuse, or `reloco-tidy` to report.
 *
 * @code
 * reloco::mutex_guard a = m.lock();           // what stands outside has to compile
 * #if RELOCO_CASE(copies_a_guard)             // error: deleted
 * auto b = a;
 * #endif
 * @endcode
 *
 * `reloco_test_must_not_compile(FILE no_compile.cpp)` in CMake makes a CTest of each case, see docs/testing.md. The
 * text behind `error:` has to be in what the compiler says. Compilers use different words, so there may be several
 * texts with ` | ` between them, of which one is enough.
 */

#define RELOCO_DETAIL_CASE_SECOND(first, second, ...) second
#define RELOCO_DETAIL_CASE_CHOSEN(chosen) RELOCO_DETAIL_CASE_SECOND(chosen, 0, 0)

/** @brief For `#if`: 1 if this case is the one that is compiled now. It is defined then as `0, 1`. */
#define RELOCO_CASE(name) RELOCO_DETAIL_CASE_CHOSEN(RELOCO_CASE_IS_##name)
