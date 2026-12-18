// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C8: a constructor or destructor does not reach a pure virtual function of its own object, directly or
// through a member it calls: the derived part does not exist yet (or any more), so the call dispatches to the class
// being built, where a pure virtual has no body to run. (A call to a virtual with a body runs that class's version,
// which is defined behaviour.)
//
// Rust:      no inheritance; a trait object exists only after its value is complete.
// Prevents:  calling a pure virtual function (undefined behaviour: the program dies through the runtime's handler).
// Derived:   calls on `this` reachable from constructor and destructor bodies.
//
// The bad cases end in "pure virtual method called", not a sanitizer report, so they are not run.

#include "rules.hpp"

using rules::sink;

// case: bad pure_virtual_from_constructor
namespace c8 {
struct task {
  task() { start(); }
  virtual ~task() = default;
  void start() { sink(run()); } // expect: reloco-uninit
  virtual long run() = 0;
};
struct job : task {
  long run() override { return 1; }
};
} // namespace c8
void bad_pure_virtual_from_constructor() { c8::job j; }

// case: bad virtual_from_destructor
namespace c8_dtor {
struct task {
  virtual ~task() { sink(done()); } // expect: reloco-uninit
  virtual long done() = 0;
};
} // namespace c8_dtor

// case: good non_virtual_from_constructor
namespace c8_ok {
struct task {
  task() { init(); }
  virtual ~task() = default;
  void init() { sink(1); }
  virtual long run() = 0;
};
} // namespace c8_ok
