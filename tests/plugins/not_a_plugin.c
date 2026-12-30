/* SPDX-FileCopyrightText: 2026 Jarosław Pelczar
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/* A module that is no plugin. */

#include <reloco/plugin_abi.h>

RELOCO_PLUGIN_EXPORT int something_else;
int something_else = 1;
