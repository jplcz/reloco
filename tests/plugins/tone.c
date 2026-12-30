/* SPDX-FileCopyrightText: 2026 Jarosław Pelczar
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/* A plugin in C. */

#include <reloco/plugin_abi.h>

struct tone {
  int32_t calls;
};
struct tone_table {
  int32_t (*frequency)(void *state, int32_t key);
  int32_t (*calls)(void *state);
};

static struct tone the_tone;

static int32_t start(const struct reloco_plugin_host *host, void **state) {
  (void)host;
  the_tone.calls = 0;
  *state = &the_tone;
  return 0;
}
static int32_t frequency(void *state, int32_t key) {
  ((struct tone *)state)->calls++;
  return key == 69 ? 440 : 0;
}
static int32_t calls(void *state) { return ((struct tone *)state)->calls; }

static const struct tone_table table = {frequency, calls};
static const struct reloco_plugin_service offers[] = {{"plugin_test.tone", "1.0.0", 0, sizeof(table), &table, 0}};

RELOCO_PLUGIN_EXPORT const struct reloco_plugin_descriptor reloco_plugin_entry;
const struct reloco_plugin_descriptor reloco_plugin_entry = {
    RELOCO_PLUGIN_MAGIC, sizeof(struct reloco_plugin_descriptor), "tone", "1.0.2", 0, 0, offers, 1, start, 0};
