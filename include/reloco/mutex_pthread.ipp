// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file mutex_pthread.ipp @brief Out-of-line bodies for the
 * RELOCO_MUTEX_BACKEND_PTHREAD classes (mutex, recursive_mutex,
 * shared_mutex, condition_variable -- see mutex.hpp). Included from
 * mutex.hpp itself, guarded on RELOCO_SHARED_PROVIDE_DEFINITIONS (see
 * reloco/detail/compat.hpp). Never included directly. */

RELOCO_API mutex::~mutex() noexcept {
  RELOCO_UNSAFE("handle_ is this object's own pthread object, initialized with the object; nothing holds it any "
                "more (a destroyed lock has no guard left: guards borrow it)") {
    pthread_mutex_destroy(&handle_);
  }
}

RELOCO_API void mutex::lock() const & noexcept {
  RELOCO_UNSAFE("handle_ is this object's own pthread object, initialized with the object; locking it from any "
                "thread is what it is for") {
    const int r = pthread_mutex_lock(&handle_);
    RELOCO_ASSERT(r == 0, "pthread_mutex_lock failed");
  }
}

RELOCO_API void mutex::unlock() const & noexcept {
  RELOCO_UNSAFE("handle_ is this object's own pthread object, initialized with the object; the caller holds it "
                "(RELOCO_RELEASE: clang's thread-safety analysis checks the pairing; see the findings)") {
    RELOCO_ASSERT(pthread_mutex_unlock(&handle_) == 0, "pthread_mutex_unlock failed");
  }
}

RELOCO_API bool mutex::try_lock() const & noexcept {
  RELOCO_UNSAFE("handle_ is this object's own pthread object, initialized with the object") {
    return pthread_mutex_trylock(&handle_) == 0;
  }
}

RELOCO_API recursive_mutex::recursive_mutex() noexcept {
  pthread_mutexattr_t attr = {};
  RELOCO_UNSAFE("attr is a local attribute object, initialized before use and destroyed after; handle_ is this "
                "object's own mutex") {
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&handle_, &attr);
    pthread_mutexattr_destroy(&attr);
  }
}

RELOCO_API recursive_mutex::~recursive_mutex() noexcept {
  RELOCO_UNSAFE("handle_ is this object's own pthread object, initialized with the object; nothing holds it any "
                "more (a destroyed lock has no guard left: guards borrow it)") {
    pthread_mutex_destroy(&handle_);
  }
}

RELOCO_API void recursive_mutex::lock() const & noexcept {
  RELOCO_UNSAFE("handle_ is this object's own pthread object, initialized with the object; a recursive mutex may be "
                "locked again by its holder") {
    const int r = pthread_mutex_lock(&handle_);
    RELOCO_ASSERT(r == 0, "pthread_mutex_lock failed");
  }
}

RELOCO_API void recursive_mutex::unlock() const & noexcept {
  RELOCO_UNSAFE("handle_ is this object's own pthread object, initialized with the object; the caller holds it "
                "(RELOCO_RELEASE; see the findings)") {
    const int r = pthread_mutex_unlock(&handle_);
    RELOCO_ASSERT(r == 0, "pthread_mutex_unlock failed");
  }
}

RELOCO_API bool recursive_mutex::try_lock() const & noexcept {
  RELOCO_UNSAFE("handle_ is this object's own pthread object, initialized with the object") {
    return pthread_mutex_trylock(&handle_) == 0;
  }
}

namespace detail {
/**
 * @brief Runs @p lock, which locks a `pthread_rwlock_t`, and returns what it returned.
 *
 * MinGW's winpthreads creates a statically initialized rwlock on first use, and until it has, other threads get
 * `EINVAL` for the lock: they try again. No other `EINVAL` can come from a live lock.
 */
template <typename Lock> int rwlock_acquire(Lock &&lock) noexcept {
  int r = lock();
#if defined(__MINGW32__)
  while (r == EINVAL) {
    (void)sched_yield();
    r = lock();
  }
#endif
  return r;
}
} // namespace detail

RELOCO_API shared_mutex::~shared_mutex() noexcept {
  RELOCO_UNSAFE("handle_ is this object's own pthread object, initialized with the object; nothing holds it any "
                "more (a destroyed lock has no guard left: guards borrow it)") {
    pthread_rwlock_destroy(&handle_);
  }
}

RELOCO_API void shared_mutex::lock() const & noexcept {
  RELOCO_UNSAFE("handle_ is this object's own pthread object, initialized with the object") {
    const int r = detail::rwlock_acquire([this]() noexcept { return pthread_rwlock_wrlock(&handle_); });
    RELOCO_ASSERT(r == 0, "pthread_rwlock_wrlock failed");
  }
}

RELOCO_API void shared_mutex::unlock() const & noexcept {
  RELOCO_UNSAFE("handle_ is this object's own pthread object, initialized with the object; the caller holds it for "
                "writing (RELOCO_RELEASE; see the findings)") {
    const int r = pthread_rwlock_unlock(&handle_);
    RELOCO_ASSERT(r == 0, "pthread_rwlock_unlock failed");
  }
}

RELOCO_API bool shared_mutex::try_lock() const & noexcept {
  RELOCO_UNSAFE("handle_ is this object's own pthread object, initialized with the object") {
    return detail::rwlock_acquire([this]() noexcept { return pthread_rwlock_trywrlock(&handle_); }) == 0;
  }
}

RELOCO_API void shared_mutex::lock_shared() const & noexcept {
  RELOCO_UNSAFE("handle_ is this object's own pthread object, initialized with the object") {
    const int r = detail::rwlock_acquire([this]() noexcept { return pthread_rwlock_rdlock(&handle_); });
    RELOCO_ASSERT(r == 0, "pthread_rwlock_rdlock failed");
  }
}

RELOCO_API void shared_mutex::unlock_shared() const & noexcept {
  RELOCO_UNSAFE("handle_ is this object's own pthread object, initialized with the object; the caller holds it for "
                "reading (RELOCO_RELEASE_SHARED; see the findings)") {
    const int r = pthread_rwlock_unlock(&handle_);
    RELOCO_ASSERT(r == 0, "pthread_rwlock_unlock failed");
  }
}

RELOCO_API bool shared_mutex::try_lock_shared() const & noexcept {
  RELOCO_UNSAFE("handle_ is this object's own pthread object, initialized with the object") {
    return detail::rwlock_acquire([this]() noexcept { return pthread_rwlock_tryrdlock(&handle_); }) == 0;
  }
}

RELOCO_API condition_variable::condition_variable() noexcept {
#if RELOCO_DETAIL_MUTEX_MONOTONIC_CLOCK
  pthread_condattr_t attr = {};
  RELOCO_UNSAFE("attr is a local attribute object, initialized before use and destroyed after; cond_ is this object's "
                "own condition variable") {
    pthread_condattr_init(&attr);
    const int r = pthread_condattr_setclock(&attr, RELOCO_DETAIL_MUTEX_COND_CLOCKID);
    RELOCO_ASSERT(r == 0, "pthread_condattr_setclock failed: timed waits would use the wrong clock");
    pthread_cond_init(&cond_, &attr);
    pthread_condattr_destroy(&attr);
  }
#else
  pthread_cond_init(&cond_, nullptr);
#endif
}

RELOCO_API condition_variable::~condition_variable() noexcept {
  RELOCO_UNSAFE("cond_ is this object's own condition variable; nothing waits on it any more (waiters borrow it)") {
    pthread_cond_destroy(&cond_);
  }
}

RELOCO_API result<void> condition_variable::wait(unique_lock<mutex> &locker) const & noexcept {
  if (!locker.owns_lock())
    return reloco::unexpected(error::not_locked);
  RELOCO_UNSAFE("locker owns its mutex (checked above), so it is locked by this thread, as pthread_cond_wait requires; "
                "cond_ is this object's own") {
    pthread_cond_wait(&cond_, locker.mutex()->native_handle());
  }
  return {};
}

RELOCO_API void condition_variable::notify_one() const & noexcept {
  RELOCO_UNSAFE("cond_ is this object's own condition variable, initialized with the object") {
    pthread_cond_signal(&cond_);
  }
}

RELOCO_API void condition_variable::notify_all() const & noexcept {
  RELOCO_UNSAFE("cond_ is this object's own condition variable, initialized with the object") {
    pthread_cond_broadcast(&cond_);
  }
}
