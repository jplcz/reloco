// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file thread_pthread.ipp @brief Out-of-line bodies for the
 * RELOCO_THREAD_BACKEND_PTHREAD `thread` class (see thread.hpp). Included
 * from thread.hpp itself, guarded on RELOCO_SHARED_PROVIDE_DEFINITIONS
 * (see reloco/detail/compat.hpp). Never included directly. */

namespace detail {

// Applies box->name to the calling (i.e. the just-spawned) thread itself,
// best-effort: silently does nothing on a platform providing neither
// naming call below. Must run from inside the spawned thread -- macOS's
// pthread_setname_np only ever names the *calling* thread, so naming from
// the parent right after pthread_create is not a portable option here.
inline void apply_thread_name(const thread_entry_box *box) noexcept {
  RELOCO_UNSAFE("Passes a NUL-terminated copy of the name, within the platform's length limit, to the C API.") {
    if (box->name.empty())
      return;
#if defined(__APPLE__) || defined(__MACH__)
    pthread_setname_np(box->name.unsafe_c_str());
#elif defined(__FreeBSD__)
    pthread_set_name_np(pthread_self(), box->name.unsafe_c_str());
#elif defined(__linux__)
    pthread_setname_np(pthread_self(), box->name.unsafe_c_str());
#endif
  }
}

// pthread_create's required `void *(*)(void *)` signature: unboxes and
// invokes the entry callable, then frees the box itself -- the spawned
// thread is responsible for its own cleanup since nothing else observes
// this pointer again.
RELOCO_BEGIN_ALLOW_USE_AFTER_DESTROY

inline void *thread_trampoline(void *arg) noexcept {
  RELOCO_UNSAFE(
      "Takes back the start record the spawning thread allocated and passed through the C API, and frees it once.") {
    auto *box = static_cast<thread_entry_box *>(arg);
    allocator_ref alloc = box->alloc;
    apply_thread_name(box);
    box->entry();
    box->~thread_entry_box();
    alloc.deallocate(box, sizeof(thread_entry_box));
    return nullptr;
  }
}

RELOCO_END_ALLOW_USE_AFTER_DESTROY

} // namespace detail

RELOCO_API result<thread> thread::try_spawn(function<void()> &&entry, allocator_ref alloc) noexcept {
  RELOCO_FAULT_FAIL(fault::thread_start, error::resource_exhausted);
  RELOCO_UNSAFE(
      "Allocates the start record and hands it to the new thread, which frees it; a failed spawn frees it here.") {
    auto block = alloc.allocate(sizeof(detail::thread_entry_box), alignof(detail::thread_entry_box));
    if (!block)
      return reloco::unexpected(block.error());
    auto *box = new (block->ptr) detail::thread_entry_box{std::move(entry), alloc, inline_string<15>()};

    pthread_t handle;
    int rc = pthread_create(&handle, nullptr, &detail::thread_trampoline, box);
    if (rc != 0) {
      box->~thread_entry_box();
      alloc.deallocate(block->ptr, block->size);
      return reloco::unexpected(error::resource_exhausted);
    }

    thread t;
    t.handle_ = handle;
    t.joinable_ = true;
    return t;
  }
}

RELOCO_API result<thread> thread::try_spawn_named(function<void()> &&entry, allocator_ref alloc,
                                                  optional<std::size_t> stack_size, inline_string<15> name) noexcept {
  RELOCO_FAULT_FAIL(fault::thread_start, error::resource_exhausted);
  RELOCO_UNSAFE(
      "Allocates the start record and hands it to the new thread, which frees it; a failed spawn frees it here.") {
    auto block = alloc.allocate(sizeof(detail::thread_entry_box), alignof(detail::thread_entry_box));
    if (!block)
      return reloco::unexpected(block.error());
    auto *box = new (block->ptr) detail::thread_entry_box{std::move(entry), alloc, name};

    pthread_attr_t attr;
    pthread_attr_t *attr_ptr = nullptr;
    if (stack_size.has_value()) {
      pthread_attr_init(&attr);
      if (pthread_attr_setstacksize(&attr, *stack_size) != 0) {
        pthread_attr_destroy(&attr);
        box->~thread_entry_box();
        alloc.deallocate(block->ptr, block->size);
        return reloco::unexpected(error::invalid_argument);
      }
      attr_ptr = &attr;
    }

    pthread_t handle;
    int rc = pthread_create(&handle, attr_ptr, &detail::thread_trampoline, box);
    if (attr_ptr != nullptr)
      pthread_attr_destroy(&attr);
    if (rc != 0) {
      box->~thread_entry_box();
      alloc.deallocate(block->ptr, block->size);
      return reloco::unexpected(error::resource_exhausted);
    }

    thread t;
    t.handle_ = handle;
    t.joinable_ = true;
    return t;
  }
}

RELOCO_API void thread::join() & noexcept {
  RELOCO_ASSERT(joinable_, "thread: join() called on a non-joinable thread");
  RELOCO_UNSAFE(
      "joinable_ (asserted above) means handle_ is a thread this object started and has not joined, joined once here") {
    pthread_join(handle_, nullptr);
  }
  joinable_ = false;
}

RELOCO_API void thread::detach() & noexcept {
  RELOCO_ASSERT(joinable_, "thread: detach() called on a non-joinable thread");
  pthread_detach(handle_);
  joinable_ = false;
}

// The CPUs this process may run on (Linux affinity mask), else the CPUs online.
RELOCO_API result<non_zero<std::size_t>> available_parallelism() noexcept {
#if defined(__linux__) && defined(CPU_COUNT)
  RELOCO_UNSAFE("set is a local mask CPU_ZERO clears and sched_getaffinity fills, given its own size") {
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof(set), &set) == 0)
      if (const int n = CPU_COUNT(&set); n > 0)
        return non_zero<std::size_t>::try_create(static_cast<std::size_t>(n));
  }
#endif
#if defined(_SC_NPROCESSORS_ONLN)
  if (const long n = sysconf(_SC_NPROCESSORS_ONLN); n > 0)
    return non_zero<std::size_t>::try_create(static_cast<std::size_t>(n));
#endif
#if defined(__MINGW32__)
  // winpthreads has no sysconf.
  if (const int n = pthread_num_processors_np(); n > 0)
    return non_zero<std::size_t>::try_create(static_cast<std::size_t>(n));
#endif
  return reloco::unexpected(error::unsupported_operation);
}
