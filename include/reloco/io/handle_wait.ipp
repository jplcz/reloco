// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "handle_wait.hpp"

namespace reloco::io::detail::windows {

RELOCO_API result<void> registered_wait::start(HANDLE h, void (*on_signal)(void *) noexcept, void *context) noexcept {
  stop();
  on_signal_ = on_signal;
  context_ = context;
  RELOCO_UNSAFE("this object does not move, and stop(), which its destructor calls, waits for the callback; without a "
                "timeout, so the pool calls it once, when h is signaled") {
    wait_ = ::CreateThreadpoolWait(&registered_wait::thunk, this, nullptr);
    if (wait_ == nullptr) {
      return reloco::unexpected(from_code(::GetLastError()));
    }
    ::SetThreadpoolWait(wait_, h, nullptr);
  }
  return {};
}

RELOCO_API void registered_wait::stop() noexcept {
  if (wait_ != nullptr) {
    RELOCO_UNSAFE("wait_ was made by start() and is closed once, here, after its last callback. FALSE: a callback that "
                  "is queued still runs, as the wait has taken the handle's signal") {
      ::SetThreadpoolWait(wait_, nullptr, nullptr);
      ::WaitForThreadpoolWaitCallbacks(wait_, FALSE);
      ::CloseThreadpoolWait(wait_);
    }
    wait_ = nullptr;
  }
}

RELOCO_API void CALLBACK registered_wait::thunk(PTP_CALLBACK_INSTANCE, void *self, PTP_WAIT, TP_WAIT_RESULT) noexcept {
  RELOCO_UNSAFE("self is the registered_wait start() gave the system, alive until stop() has waited for this call") {
    const registered_wait &w = *static_cast<registered_wait *>(self);
    w.on_signal_(w.context_);
  }
}

} // namespace reloco::io::detail::windows
