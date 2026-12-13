/* SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/**
 * @file shared_ref.h
 * @brief Plain-C storage slot for one `reloco::shared_ptr` reference.
 *
 * Legacy C structures cannot hold a C++ `shared_ptr`. A `shared_ptr` is two
 * pointers (the object it points at plus its control block), so this struct
 * stores both verbatim. C++ code moves a reference in with
 * `shared_ptr::unsafe_release()` and back out with
 * `shared_ptr::unsafe_adopt()`; C code only stores, copies and clears the slot
 * and must never dereference `block`.
 *
 * Ownership rule: a slot filled by `unsafe_release` owns exactly one
 * reference. Copying the struct does not add a reference, so adopt it exactly
 * once (a missed adopt leaks, a double adopt over-releases).
 */

#ifndef RELOCO_SHARED_REF_H
#define RELOCO_SHARED_REF_H

#ifdef __cplusplus
extern "C" {
#endif

/* A C struct: no initializers or C++ annotations; RELOCO_SHARED_REF_INIT and reloco::shared_ref manage it. */
/* NOLINTBEGIN(reloco-pointer-annotation, reloco-member-init, reloco-no-raw-pointer) */
struct reloco_shared_ref {
  void *ptr;   /* the object pointer; may be read by C while the slot owns a reference */
  void *block; /* opaque control block; NULL means the slot is empty */
};
/* NOLINTEND(reloco-pointer-annotation, reloco-member-init, reloco-no-raw-pointer) */

/* Initializer for an empty slot: `struct reloco_shared_ref r = RELOCO_SHARED_REF_INIT;` */
#define RELOCO_SHARED_REF_INIT {0, 0}

#ifdef __cplusplus
}
#endif

#endif /* RELOCO_SHARED_REF_H */
