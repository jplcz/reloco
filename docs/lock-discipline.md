<!--
SPDX-FileCopyrightText: 2026 Jarosław Pelczar

SPDX-License-Identifier: BSD-2-Clause
-->

# Lock discipline

reloco follows Rust's split between safe locking and unsafe unlocking (`lock_api::RawMutex`):

| Operation | Tier | Why |
|---|---|---|
| `lock()`, `lock_shared()`, `try_lock()` | safe | A lock that is never released only deadlocks; Rust treats leaks and deadlocks as safe. |
| `unlock()`, `unlock_shared()` on a mutex, spin lock or kernel lock | **unsafe** (`RELOCO_UNSAFE`) | Releasing a lock the thread does not hold is undefined behaviour (pthread), or lets another thread into the data the lock guards (a spin lock). |
| `unique_lock::unlock()`, `shared_lock::unlock()`, a guard's destructor | safe | The guard knows whether it holds the lock and asserts it. |

`reloco-tidy`'s `reloco-unsafe` check reports a raw `unlock()` outside unsafe code. There is no separate
balance check: safe code that needs to release a lock early, or drop it around a slow call, does so
through a guard.

```cpp
// "Unlock, allocate, relock" without a raw unlock: the guard releases on every path.
result<std::reference_wrapper<T>> get_or_create(const key &k) & noexcept {
  unique_lock<Lock> locked(lock_);
  if (auto found = table_.try_find(k))
    return std::ref(found->get().value);   // the guard unlocks on return
  locked.unlock();                         // never call into the allocator while holding lock_
  auto created = allocate_node(k);
  if (!created)
    return reloco::unexpected(created.error());
  locked.lock();
  ...
}
```

A lock implementation calls the raw release of the lock beneath it inside an unsafe block whose reason
shows the lock is held:

```cpp
RELOCO_API result<void> error_checking_mutex::unlock() const & noexcept {
  if (owner_.load(std::memory_order_acquire) != std::this_thread::get_id())
    return reloco::unexpected(error::invalid_owner);
  owner_.store(std::thread::id{}, std::memory_order_relaxed);
  RELOCO_UNSAFE("owner_ named this thread (checked above), so this thread holds mutex_") { mutex_.unlock(); }
  return {};
}
```

`error_checking_mutex::unlock()` is safe because it checks the owner and reports `error::invalid_owner`.

Clang's `-Wthread-safety` (with `RELOCO_CAPABILITY`, `RELOCO_GUARDED_BY` and `RELOCO_REQUIRES`) still
checks which data a lock guards; see [lock-annotations.md](lock-annotations.md).
