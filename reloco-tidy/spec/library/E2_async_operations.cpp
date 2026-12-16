// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule E2: a buffer or object handed to an operation that completes later (a reactor read, a timer callback, a
// submitted request) is borrowed until the operation completes or its cancellation is confirmed, not only until
// the call that started it returns.
//
// Rust:      completion-based I/O takes ownership of the buffer (io_uring's owned buffers); a borrowed buffer
//            must outlive the future that uses it.
// Prevents:  the operation writing into, or reading from, memory that was freed in the meantime.
// Derived:   the submitting call keeps its argument (A2, B6); the borrow ends at completion or confirmed
//            cancellation, which the operation object's lifetime tracks.

#include "rules.hpp"

#include <reloco/lifetime.hpp>
#include <reloco/span.hpp>
#include <reloco/vector.hpp>

#include <cstddef>

using rules::sink;

namespace e2 {
// A stand-in for a completion-based reactor: submit() records the buffer, complete() fills it later.
class reactor {
public:
  void submit(reloco::span<char> buf RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { (void)pending_.try_push_back(buf); }
  void complete() noexcept {
    for (std::size_t i = 0; i < pending_.size(); ++i)
      for (char &c : pending_[i])
        c = 'r';
    pending_.clear();
  }

private:
  reloco::vector<reloco::span<char>> pending_;
};
} // namespace e2

// case: bad buffer_dies_before_completion run
void bad_buffer_dies_before_completion() {
  e2::reactor r;
  {
    reloco::vector<char> buf;
    for (int i = 0; i < 64; ++i)
      (void)buf.try_push_back('.');
    r.submit(reloco::span<char>(buf)); // expect: reloco-borrow-check @dies
  }
  r.complete(); // expect: reloco-borrow-check @dies
}

// case: good buffer_outlives_completion run
void good_buffer_outlives_completion() {
  reloco::vector<char> buf;
  for (int i = 0; i < 64; ++i)
    (void)buf.try_push_back('.');
  e2::reactor r;
  r.submit(reloco::span<char>(buf));
  r.complete();
  sink(buf[0]);
}

// case: bad buffer_reallocated_while_pending run
void bad_buffer_reallocated_while_pending() {
  reloco::vector<char> buf;
  (void)buf.try_push_back('.');
  e2::reactor r;
  r.submit(reloco::span<char>(buf));
  for (int i = 0; i < 64; ++i)
    (void)buf.try_push_back('.'); // expect: reloco-borrow-check
  r.complete();
}

// case: bad local_buffer_submitted_by_helper run
namespace e2_helper {
inline void start_read(e2::reactor &r) noexcept {
  reloco::vector<char> buf;
  (void)buf.try_push_back('.');
  r.submit(reloco::span<char>(buf)); // expect: reloco-escaping-local
}
} // namespace e2_helper
void bad_local_buffer_submitted_by_helper() {
  e2::reactor r;
  e2_helper::start_read(r);
  r.complete();
}
