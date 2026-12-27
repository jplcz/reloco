// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule D3: a function whose body the analyzer cannot see has the signature its declaration states, as an extern
// function's does in Rust. Its clang hints say what its result refers to (lifetimebound) and what the object keeps
// (lifetime_capture_by(this)); RELOCO_FREES(i) says it frees what parameter i points to. The C library's
// releases (fclose, closedir, freeaddrinfo, ...) are known without a declaration. With no hint, Rust's elision holds:
// a method keeps none of its arguments and its result borrows only the object, a constructed object borrows what its
// constructor is given, and a free function's result borrows every argument (Rust rejects that signature when several
// could be meant). A library that keeps more without saying so takes a facts entry (rule F1).
//
// Where the body is visible, the facts come from it, and reloco-annotation checks the declaration against it:
// RELOCO_FREES must be true, and is required where a declaration stands apart from the definition (a header
// declares what a source file defines), since that declaration is all other callers see.
//
// Rust:      extern "C" { fn blob_free(b: *mut Blob); } and Drop impls that call it; signatures, not bodies.
// Prevents:  a pointer handed out by a class that frees it through a library call outliving that class.
// Declared:  [[clang::annotate("reloco_frees", i)]] (RELOCO_FREES(i)), checked by reloco-annotation.

// checks: reloco-borrow,reloco-annotation

#include "rules.hpp"

#include <cstdio>
#include <memory>

// No case runs: the functions declared without a body below are the point, so the file does not link.

using rules::sink;

#define D3_FREES(...) [[clang::annotate("reloco_frees", __VA_ARGS__)]]

namespace d3 {
struct blob {
  int value = 3;
};

// Defined elsewhere: the declaration is all any caller sees.
blob *blob_new();
D3_FREES(0) void blob_free(blob *b);

// Frees its blob through the declared function: it owns it.
class [[gsl::Owner]] blob_box {
public:
  blob_box() : b_(blob_new()) {}
  blob_box(const blob_box &) = delete;
  blob_box &operator=(const blob_box &) = delete;
  ~blob_box() { blob_free(b_); }
  blob *get() const [[clang::lifetimebound]] { return b_; }

private:
  blob *b_;
};

// Closes its stream: fclose frees the FILE, so the class owns it.
class [[gsl::Owner]] file {
public:
  file() : f_(std::tmpfile()) {}
  file(const file &) = delete;
  file &operator=(const file &) = delete;
  ~file() {
    if (f_ != nullptr)
      std::fclose(f_);
  }
  std::FILE *get() const [[clang::lifetimebound]] { return f_; }

private:
  std::FILE *f_;
};

// Defined elsewhere, with hints: its signature says the result refers to `b`, and to nothing else.
const int *value_of(const blob &b [[clang::lifetimebound]], const int &fallback);
} // namespace d3

// case: bad blob_outlives_box_that_frees_it
void bad_blob_outlives_box_that_frees_it() {
  const d3::blob *raw = nullptr;
  {
    const d3::blob_box box;
    raw = box.get(); // expect: reloco-borrow
  }
  sink(raw->value);
}

// case: bad stream_outlives_file_that_closes_it
void bad_stream_outlives_file_that_closes_it() {
  std::FILE *raw = nullptr;
  {
    const d3::file f;
    raw = f.get(); // expect: reloco-borrow
  }
  sink(raw == nullptr ? 0 : 1);
}

// case: good stream_within_file_scope
void good_stream_within_file_scope() {
  const d3::file f;
  sink(f.get() == nullptr ? 0 : 1);
}

// case: good hinted_signature_borrows_only_what_it_names
void good_hinted_signature_borrows_only_what_it_names() {
  const d3::blob b;
  const int *v = d3::value_of(b, 0); // the temporary fallback is not borrowed: the hints say so
  sink(*v);
}

// case: bad hinted_signature_borrows_what_it_names
void bad_hinted_signature_borrows_what_it_names() {
  const int *v = d3::value_of(d3::blob{}, 0); // expect: reloco-borrow
  sink(*v);
}

// case: bad free_apart_from_its_declaration_not_declared
namespace d3 {
void drop_blob(blob *b); // expect: reloco-annotation
void drop_blob(blob *b) { delete b; }
} // namespace d3

// case: bad declared_free_that_frees_nothing
namespace d3 {
D3_FREES(0) inline void forget_blob(blob *b) { sink(b->value); } // expect: reloco-annotation
} // namespace d3

// case: bad free_index_past_the_parameters
namespace d3 {
D3_FREES(1) void free_blob_at(blob *b); // expect: reloco-annotation
} // namespace d3

// case: good free_declared_where_callers_see_it
namespace d3 {
D3_FREES(0) void destroy_blob(blob *b);
void destroy_blob(blob *b) { delete b; }
} // namespace d3

namespace d3 {
// Frees and makes blobs through function pointers (an allocator handle's vtable): the analyzer cannot see the
// callees, so the declarations say what they do. `release` frees its argument; `fresh` is not lifetimebound, so the
// blob it returns borrows nothing from the handle.
struct releaser {
  blob *(*make)();
  void (*drop)(blob *);
  blob *fresh() const { return make(); }
  D3_FREES(0) void release(blob *b) const { drop(b); }
};

// Frees its blob through the handle: it owns it.
class [[gsl::Owner]] handled_box {
public:
  explicit handled_box(releaser r) : r_(r), b_(r.fresh()) {}
  handled_box(const handled_box &) = delete;
  handled_box &operator=(const handled_box &) = delete;
  ~handled_box() { r_.release(b_); }
  blob *get() const [[clang::lifetimebound]] { return b_; }

private:
  releaser r_;
  blob *b_;
};
} // namespace d3

// case: bad blob_outlives_box_that_frees_it_through_a_handle
void bad_blob_outlives_box_that_frees_it_through_a_handle() {
  const d3::blob *raw = nullptr;
  {
    const d3::handled_box box(d3::releaser{&d3::blob_new, &d3::blob_free});
    raw = box.get(); // expect: reloco-borrow
  }
  sink(raw->value);
}

// case: good fresh_blob_outlives_the_handle_that_made_it
void good_fresh_blob_outlives_the_handle_that_made_it() {
  d3::blob *b = nullptr;
  {
    const d3::releaser r{&d3::blob_new, &d3::blob_free};
    b = r.fresh();
  }
  d3::blob_free(b);
}

namespace d3 {
// Defined elsewhere, without hints, as Rust's elided signatures.
class recorder {
public:
  recorder();
  void feed(const blob &b);          // fn feed(&mut self, b: &Blob)
  const int *last(const blob &like); // fn last(&mut self, like: &Blob) -> &i32: borrows self
  void keep(const blob &b [[clang::lifetime_capture_by(this)]]);

private:
  const blob *kept_;
};
class wrapper {
public:
  explicit wrapper(const blob &b); // fn new(b: &Blob) -> Wrapper<'_>
  int read() const;

private:
  const blob *b_;
};
const int *either(const blob &a, const blob &b); // Rust wants a named lifetime here
} // namespace d3

// case: good elided_method_keeps_no_argument
void good_elided_method_keeps_no_argument() {
  d3::recorder r;
  for (int i = 0; i < 2; ++i) {
    d3::blob b;
    r.feed(b);
    b.value = i;
  }
  r.feed(d3::blob{});
}

// case: good elided_method_result_borrows_no_argument
void good_elided_method_result_borrows_no_argument() {
  d3::recorder r;
  const int *v = r.last(d3::blob{});
  sink(*v);
}

// case: bad elided_method_result_borrows_the_object
void bad_elided_method_result_borrows_the_object() {
  const int *v = nullptr;
  {
    d3::recorder r;
    v = r.last(d3::blob{}); // expect: reloco-borrow
  }
  sink(*v);
}

// case: bad declared_capture_keeps_the_argument
void bad_declared_capture_keeps_the_argument() {
  d3::recorder r;
  {
    const d3::blob b;
    r.keep(b); // expect: reloco-borrow
  }
  r.feed(d3::blob{});
}

// case: bad elided_constructor_borrows_its_argument
void bad_elided_constructor_borrows_its_argument() {
  const d3::wrapper w(d3::blob{}); // expect: reloco-borrow
  sink(w.read());
}

// case: bad elided_free_function_borrows_every_argument
void bad_elided_free_function_borrows_every_argument() {
  const d3::blob a;
  const int *v = d3::either(a, d3::blob{}); // expect: reloco-borrow
  sink(*v);
}

namespace d3 {
// A node that unlinks itself as it goes, and a class whose declaration takes one: Rust's
// `fn new(at: Pin<&Node>) -> Watcher`, with no lifetime.
class [[clang::annotate("reloco_pin_link")]] node {
public:
  node();
  node(const node &) = delete;
  node &operator=(const node &) = delete;
  ~node();

private:
  node *next_;
};
class watcher {
public:
  explicit watcher(const node &at);
  ~watcher();
  bool linked() const;

private:
  const node *at_;
};
} // namespace d3

// case: good elided_constructor_links_a_pinned_node
void good_elided_constructor_links_a_pinned_node() {
  auto n = std::make_unique<d3::node>();
  const d3::watcher w(*n);
  n.reset();
  sink(w.linked());
}
