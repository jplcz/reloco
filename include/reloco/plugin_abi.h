/* SPDX-FileCopyrightText: 2026 Jarosław Pelczar
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/**
 * @file plugin_abi.h
 * @brief What a plugin and the program that loads it agree on, in plain C: see `plugin.hpp`.
 *
 * A plugin defines one `reloco_plugin_descriptor`, called `reloco_plugin_entry` where it is found by its name:
 *
 *     static const struct reloco_plugin_service offers[] = {{"codec", "1.2.0", 0, sizeof(table), &table, 0}};
 *     RELOCO_PLUGIN_EXPORT const struct reloco_plugin_descriptor reloco_plugin_entry = {
 *         RELOCO_PLUGIN_MAGIC, sizeof(struct reloco_plugin_descriptor), "flac", "1.0.3", 0, 0, offers, 1, start, stop};
 *
 * Everything in it stays as it is while the plugin is loaded. New versions only add members at the end of a struct
 * that has its size in it.
 */

#ifndef RELOCO_PLUGIN_ABI_H
#define RELOCO_PLUGIN_ABI_H

#include <stddef.h>
#include <stdint.h>

/* For reloco-tidy: constants, which any thread may read. */
#ifdef __cplusplus
#include "lifetime.hpp"
#include "markers.hpp"
#define RELOCO_PLUGIN_CONSTANT                                                                                         \
  RELOCO_SEND RELOCO_SYNC RELOCO_UNSAFE("what a plugin says about itself never changes while it is loaded")
#else
#define RELOCO_PLUGIN_CONSTANT
#endif

/** "RPL" and the version of this interface. */
#define RELOCO_PLUGIN_MAGIC UINT32_C(0x52504C01)

/** The longest name of a plugin: letters, digits, '_', '-' and '.', of which the last does not come first. */
#define RELOCO_PLUGIN_NAME_MAX 63

#if defined(_WIN32)
#define RELOCO_PLUGIN_VISIBLE __declspec(dllexport)
#elif defined(__GNUC__)
#define RELOCO_PLUGIN_VISIBLE __attribute__((visibility("default")))
#else
#define RELOCO_PLUGIN_VISIBLE
#endif

#ifdef __cplusplus
#define RELOCO_PLUGIN_EXPORT extern "C" RELOCO_PLUGIN_VISIBLE
extern "C" {
#else
#define RELOCO_PLUGIN_EXPORT extern RELOCO_PLUGIN_VISIBLE
#endif

/** Another plugin that has to run as long as this one does. */
struct RELOCO_PLUGIN_CONSTANT reloco_plugin_dependency {
  const char *name;
  const char *version; /**< Which versions will do, such as "^1.4" (`semver.hpp`); NULL: any. */
  uint32_t optional;   /**< Not 0: the plugin can do without it. */
};

/** Something a plugin offers to others: a table of functions in C, or a C++ interface. */
struct RELOCO_PLUGIN_CONSTANT reloco_plugin_service {
  const char *name;
  const char *version;
  uint64_t abi;      /**< 0 for a table in C; for a C++ interface, what its layout depends on. */
  size_t size;       /**< Of the table, which grows at its end; or of the C++ interface. */
  const void *table; /**< The functions, which get the plugin's state first. NULL for a C++ interface. */
  const void *(*object)(void *state); /**< The C++ interface of the running plugin. NULL for a table. */
};

/** What `find` found. */
struct reloco_plugin_found {
  const void *object; /**< The table, or the C++ interface. */
  void *state;        /**< What to call the functions of a table with. */
};

/** What a plugin gets when it starts. Only valid until `start` returns; what it found, until the plugin has stopped. */
struct reloco_plugin_host {
  size_t size; /**< Of this struct. */
  const void *context;
  /** Finds a service of the program or of a plugin that this one depends on; `size` is what the caller knows of the
   * table. 0 if it is there. */
  int32_t (*find)(const struct reloco_plugin_host *host, const char *name, const char *version, uint64_t abi,
                  size_t size, struct reloco_plugin_found *found);
};

struct RELOCO_PLUGIN_CONSTANT reloco_plugin_descriptor {
  uint32_t magic; /**< `RELOCO_PLUGIN_MAGIC` */
  size_t size;    /**< Of this struct. */
  const char *name;
  const char *version; /**< A semantic version, such as "1.4.2". */
  const struct reloco_plugin_dependency *dependencies;
  size_t dependency_count;
  const struct reloco_plugin_service *services;
  size_t service_count;
  /** Starts the plugin, whose dependencies run already, and sets its state. 0 for success; after anything else, `stop`
   * is not called. May be NULL. */
  int32_t (*start)(const struct reloco_plugin_host *host, void **state);
  /** Undoes `start`: nothing uses the plugin any more. May be NULL. */
  void (*stop)(void *state);
};

#ifdef __cplusplus
}
#endif

#endif /* RELOCO_PLUGIN_ABI_H */
