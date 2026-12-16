// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// checks: reloco-self-reset-callable
#include <reloco/inplace_function.hpp>

#include <functional>
#include <utility>

using fn = reloco::inplace_function<void(), 32>;

void use(int) noexcept;

void bad_assign_null() noexcept {
  fn cb;
  cb = [&cb, v = 1]() noexcept {
    cb = nullptr;  // expect: reloco-self-reset-callable
    use(v);
  };
}
void bad_reset_default_capture() noexcept {
  fn cb;
  cb = [&]() noexcept { cb.reset(); };  // expect: reloco-self-reset-callable
}
void bad_reassign() noexcept {
  fn cb;
  cb = [&cb]() noexcept { cb = []() noexcept {}; };  // expect: reloco-self-reset-callable
}
void bad_move_out() noexcept {
  fn cb;
  cb = [&cb]() noexcept { fn other(std::move(cb)); };  // expect: reloco-self-reset-callable
}
void bad_swap() noexcept {
  fn cb;
  fn spare;
  cb = [&cb, &spare]() noexcept { cb.swap(spare); };  // expect: reloco-self-reset-callable
}
void bad_pointer_alias() noexcept {
  fn cb;
  cb = [self = &cb]() noexcept { *self = nullptr; };  // expect: reloco-self-reset-callable
}
void bad_pointer_alias_arrow() noexcept {
  fn cb;
  cb = [self = &cb]() noexcept { self->reset(); };  // expect: reloco-self-reset-callable
}
void bad_reference_alias() noexcept {
  fn cb;
  cb = [&self = cb]() noexcept { self.reset(); };  // expect: reloco-self-reset-callable
}
void bad_std_function_initializer() {
  std::function<void()> f = [&f]() { f = nullptr; };  // expect: reloco-self-reset-callable
}

struct owner {
  fn done_;
  fn init_;
  owner() noexcept : init_([this]() noexcept { init_.reset(); }) {}  // expect: reloco-self-reset-callable
  void arm() noexcept {
    done_ = [this]() noexcept { done_ = nullptr; };  // expect: reloco-self-reset-callable
  }
  void ok_other_member() noexcept {
    done_ = [this]() noexcept { init_.reset(); };
  }
};

void ok_other_wrapper() noexcept {
  fn cb;
  fn next;
  cb = [&next]() noexcept { next = nullptr; };
}
void ok_recursive_call() noexcept {
  fn cb;
  int depth = 0;
  cb = [&cb, &depth]() noexcept {
    if (++depth < 3)
      cb();
  };
}
void ok_stored_elsewhere() noexcept {
  fn cb;
  fn holder;
  holder = [&cb]() noexcept { cb = nullptr; };
}
void ok_caller_clears() noexcept {
  fn cb;
  cb = []() noexcept {};
  cb();
  cb = nullptr;
}

template <typename T> void template_self_reset(T v) {
  std::function<void()> cb;
  cb = [&cb, v] { cb = nullptr; (void)v; }; // expect: reloco-self-reset-callable
  cb();
}
void instantiate_self_reset() { template_self_reset(1); template_self_reset(2L); }
