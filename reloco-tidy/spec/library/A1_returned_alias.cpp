// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule A1: a function whose result borrows an argument (or the object it is called on) lends that argument to the
// caller, and the caller may not let the argument die or change while the result is used.
//
// Rust:      fn first<'a>(v: &'a Vec<T>) -> &'a T, with lifetime elision for the obvious cases.
// Prevents:  use after free of a result that refers into a temporary or a dead local.
// Derived:   from the body: what each `return` refers into, including views and objects that carry a borrow
//            (a container built from an allocator handle). Callers are checked against what the body does.
// Hint:      RELOCO_LIFETIMEBOUND must be written where the body returns a borrow, so Clang and other tools see it.
//            A missing or misplaced hint is reported; the analyzer does not rely on it.

// checks: reloco-borrow,reloco-send-sync,reloco-static-string,reloco-uninit,reloco-unsafe,reloco-annotation

#include "rules.hpp"

#include <reloco/arena_allocator.hpp>
#include <reloco/array.hpp>
#include <reloco/cell.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/optional.hpp>
#include <reloco/string_view.hpp>
#include <reloco/vector.hpp>

#include <coroutine>
#include <exception>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using rules::sink;

// case: bad accessor_without_hint run
namespace a1_accessor {
struct RELOCO_OWNER box {
  std::vector<int> items{1, 2, 3};
  const std::vector<int> &get() const { return items; } // expect: reloco-annotation
};
inline box make_box() { return box{}; }
} // namespace a1_accessor
void bad_accessor_without_hint() {
  long t = 0;
  for (int v : a1_accessor::make_box().get()) // expect: reloco-borrow
    t += v;
  sink(t);
}

// case: good accessor_with_hint run
namespace a1_accessor_ok {
struct RELOCO_OWNER box {
  std::vector<int> items{1, 2, 3};
  const std::vector<int> &get() const RELOCO_LIFETIMEBOUND { return items; }
};
inline box make_box() { return box{}; }
} // namespace a1_accessor_ok
void good_accessor_with_hint() {
  long t = 0;
  const a1_accessor_ok::box b = a1_accessor_ok::make_box();
  for (int v : b.get())
    t += v;
  sink(t);
}

// case: bad second_parameter_returned run
namespace a1_pick {
// Elision cannot choose between two reference parameters; the body returns the second.
inline const std::string &pick(const std::string &a, const std::string &b) { // expect: reloco-annotation
  (void)a;
  return b;
}
} // namespace a1_pick
void bad_second_parameter_returned() {
  const std::string keep(40, 'x');
  const std::string &r = a1_pick::pick(keep, std::string(40, 'y')); // expect: reloco-borrow @dies
  sink(r.at(0)); // expect: reloco-borrow @dies
}

// case: bad hint_on_wrong_parameter run
namespace a1_wrong {
// The hint names `a`, the body returns `b`: the hint disagrees with the body.
inline const std::string &pick(const std::string &a RELOCO_LIFETIMEBOUND, const std::string &b) { // expect: reloco-annotation
  (void)a;
  return b;
}
} // namespace a1_wrong
void bad_hint_on_wrong_parameter() {
  const std::string keep(40, 'x');
  const std::string &r = a1_wrong::pick(keep, std::string(40, 'y')); // expect: reloco-borrow @dies
  sink(r.at(0)); // expect: reloco-borrow @dies
}

// case: good both_parameters_hinted run
namespace a1_both {
// Over-constraining is allowed, as in Rust: the caller keeps both alive.
inline const std::string &longer(const std::string &a RELOCO_LIFETIMEBOUND, const std::string &b RELOCO_LIFETIMEBOUND) {
  return a.size() >= b.size() ? a : b;
}
} // namespace a1_both
void good_both_parameters_hinted() {
  const std::string x(40, 'x');
  const std::string y(20, 'y');
  sink(a1_both::longer(x, y).at(0));
}

// case: good returns_a_copy run
namespace a1_copy {
inline std::string first_word(const std::string &a, const std::string &b) { return a.size() > b.size() ? a : b; }
} // namespace a1_copy
void good_returns_a_copy() {
  const std::string w = a1_copy::first_word(std::string(40, 'x'), std::string(4, 'y'));
  sink(w.at(0));
}

// case: bad carrier_factory_without_hint run
namespace a1_factory {
// The returned container allocates from `a`: it borrows the arena as surely as a reference would.
inline reloco::vector<int> make_vec(reloco::arena_allocator &a) noexcept { // expect: reloco-annotation
  RULES_UNSAFE("the vector allocates from a, which the caller keeps alive as long as the vector") {
    return reloco::vector<int>(a.ref());
  }
}
} // namespace a1_factory
void bad_carrier_factory_without_hint() {
  std::optional<reloco::vector<int>> keep;
  {
    reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
    keep.emplace(a1_factory::make_vec(arena)); // expect: reloco-borrow @dies
    for (int i = 0; i < 8; ++i)
      (void)keep.value().try_push_back(i);
  }
  sink(keep.value()[0]); // expect: reloco-borrow @dies
}

// case: good carrier_factory_with_hint run
namespace a1_factory_ok {
inline reloco::vector<int> make_vec(reloco::arena_allocator &a RELOCO_LIFETIMEBOUND) noexcept {
  RULES_UNSAFE("the vector allocates from a, which the caller keeps alive as long as the vector") {
    return reloco::vector<int>(a.ref());
  }
}
} // namespace a1_factory_ok
void good_carrier_factory_with_hint() {
  reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
  std::optional<reloco::vector<int>> keep;
  keep.emplace(a1_factory_ok::make_vec(arena));
  for (int i = 0; i < 8; ++i)
    (void)keep.value().try_push_back(i);
  sink(keep.value()[0]);
}

// case: bad c_str_of_temporary run
void bad_c_str_of_temporary() {
  // std::string::c_str is the library's accessor; its borrow of the temporary ends with the full expression.
  const char *p = std::string(40, 'x').c_str(); // expect: reloco-borrow @dies
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink(p[0]);
  } // expect: reloco-borrow @dies
}

// case: good c_str_of_local run
void good_c_str_of_local() {
  const std::string s(40, 'x');
  const char *p = s.c_str();
  RULES_UNSAFE("p points to s's characters, alive and not empty") { sink(p[0]); }
}

// case: good trait_result_borrows_only_the_object run
namespace a1_trait {
// A handle to a row of a model, as a cursor that names its model: it borrows the model, not other cursors.
class RELOCO_POINTER cursor {
public:
  cursor() noexcept = default;
  explicit cursor(int row, const int &model RELOCO_LIFETIMEBOUND) noexcept : row_(row), model_(model) {}
  [[nodiscard]] int row() const noexcept { return row_; }

private:
  int row_ = 0;
  reloco::optional<const int &> model_{};
};
// A trait: elision ties the result to the object only (`fn up(&self, at: &Cursor) -> Cursor<'_>`).
struct model_t {
  model_t() = default;
  model_t(const model_t &) = delete;
  model_t &operator=(const model_t &) = delete;
  virtual ~model_t() = default;
  [[nodiscard]] virtual cursor up(const cursor &at) const noexcept = 0;
};
struct rows final : model_t {
  int id = 7;
  [[nodiscard]] cursor up(const cursor &at) const noexcept RELOCO_LIFETIMEBOUND override {
    return cursor(at.row() > 0 ? at.row() - 1 : 0, id);
  }
};
} // namespace a1_trait
void good_trait_result_borrows_only_the_object() {
  const a1_trait::rows r;
  const a1_trait::model_t &m = r;
  a1_trait::cursor at = m.up(a1_trait::cursor(3, r.id));
  for (int i = 0; i < 3; ++i) {
    const a1_trait::cursor next = m.up(at);
    at = next; // `next` borrows the model, not `at`
  }
  sink(at.row());
}

// case: bad override_returns_what_its_trait_does_not_mark run
namespace a1_trait {
struct picker_t {
  picker_t() = default;
  picker_t(const picker_t &) = delete;
  picker_t &operator=(const picker_t &) = delete;
  virtual ~picker_t() = default;
  [[nodiscard]] virtual const std::string &pick(const std::string &s) const noexcept = 0;
};
struct echo final : picker_t {
  [[nodiscard]] const std::string &pick(const std::string &s RELOCO_LIFETIMEBOUND) const noexcept override { // expect: reloco-annotation
    return s;
  }
};
} // namespace a1_trait
void bad_override_returns_what_its_trait_does_not_mark() {
  const a1_trait::echo e;
  const a1_trait::picker_t &p = e;
  const std::string &r = p.pick(std::string(40, 'x')); // through the trait, which says it borrows only p
  sink(r.size());
}

// case: bad view_result_into_its_own_buffer run
namespace a1_view {
// A view over a name that also spells it into a buffer of its own: a result from that buffer borrows the view, as
// `&self.buf[..n]` borrows `self`, not only what the view borrows.
class RELOCO_POINTER spelled {
public:
  explicit spelled(reloco::string_view name RELOCO_LIFETIMEBOUND) noexcept : name_(name) {}
  [[nodiscard]] reloco::string_view upper() noexcept { // expect: reloco-annotation
    length_ = name_.size() < buf_.size() ? name_.size() : buf_.size();
    for (std::size_t i = 0; i < length_; ++i) {
      const char c = name_[i];
      buf_[i] = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
    }
    return buf_.as_span().first(length_);
  }

private:
  reloco::string_view name_;
  reloco::array<char, 16> buf_{};
  std::size_t length_ = 0;
};
} // namespace a1_view
void bad_view_result_into_its_own_buffer() {
  const reloco::string_view name = "abc";
  reloco::string_view r;
  {
    a1_view::spelled s(name);
    r = s.upper(); // expect: reloco-borrow @dies
  }
  sink(r[0]);
}

// case: good view_hands_on_its_reference_member run
namespace a1_view {
struct host {
  int n = 0;
};
// A view hands on the reference it holds: the result borrows the host, not the view (Rust's `&*self.host` of a
// `&'a mut Host` field has `'a`), so it outlives the view.
class RELOCO_POINTER handle {
public:
  explicit handle(host &h RELOCO_LIFETIMEBOUND) noexcept : host_(h) {}
  [[nodiscard]] reloco::optional<host &> get() noexcept { return host_; }

private:
  host &host_;
};
} // namespace a1_view
void good_view_hands_on_its_reference_member() {
  a1_view::host h;
  reloco::optional<a1_view::host &> got;
  {
    a1_view::handle v(h);
    got = v.get();
  }
  got->n = 1;
  sink(h.n);
}

// case: good result_filled_through_an_out_parameter run
// A result set up by a C-style init call (`ring_init(&r.ctx, page)`, which keeps `page` in what its first parameter
// points at) refers to what that call stored: the lifetimebound on `page` is the borrow the body makes.
namespace a1_init {
struct ring_ctx {
  int *page;
};
RELOCO_UNSAFE("c points at a ring_ctx; page outlives it")
inline void ring_init(ring_ctx *c, int *page) {
  RULES_UNSAFE("c points at a ring_ctx; page outlives it") { c->page = page; }
}
class RELOCO_POINTER ring {
public:
  static ring mount(int &page RELOCO_LIFETIMEBOUND) noexcept {
    ring r;
    RELOCO_UNSAFE("r.ctx_ is a local ring_ctx; page is borrowed by the result") { ring_init(&r.ctx_, &page); }
    return r;
  }
  [[nodiscard]] int read() const noexcept {
    RELOCO_UNSAFE("ctx_.page is the page mount was given, which the ring borrows") { return *ctx_.page; }
  }

private:
  ring_ctx ctx_{};
};
} // namespace a1_init
void good_result_filled_through_an_out_parameter() {
  int page = 7;
  const a1_init::ring r = a1_init::ring::mount(page);
  sink(r.read());
}

// case: good view_copied_out_of_a_temporary_optional run
// `v.lent().unwrap()` copies the `&'a str` out of a temporary `Option<&'a str>`: it borrows what the view does, not
// the option, which may go.
namespace a1_optional {
struct value {
  reloco::string_view text;
  [[nodiscard]] reloco::optional<reloco::string_view> lent() const noexcept RELOCO_LIFETIMEBOUND { return text; }
};
inline reloco::string_view lent_text(const value &v) noexcept { return *v.lent(); }
} // namespace a1_optional
void good_view_copied_out_of_a_temporary_optional() {
  const a1_optional::value v{reloco::string_view("hello")};
  sink(static_cast<int>(a1_optional::lent_text(v).size()));
}

// case: good override_projection_compares_its_argument run
// `fn data(&self, at: &Index) -> Result<Ref<'_, str>>` implemented with `Ref::filter_map(g, |rows| ...)`: the
// closure reads `at` (compares where it points, takes its row number) but returns only a part of the rows, so the
// result borrows only the object, as the trait's elided signature says.
namespace a1_model {
struct model_base;
struct index {
  std::size_t row = 0;
  reloco::optional<const model_base &> owner{};
  [[nodiscard]] reloco::optional<const model_base &> model() const noexcept { return owner; }
};
struct model_base {
  virtual ~model_base() = default;
  [[nodiscard]] virtual reloco::result<reloco::cell_ref<reloco::string_view>> data(const index &at) const noexcept
      RELOCO_LIFETIMEBOUND = 0;
};
struct list_model final : model_base {
  [[nodiscard]] reloco::result<reloco::cell_ref<reloco::string_view>> data(const index &at) const noexcept
      RELOCO_LIFETIMEBOUND override {
    return rows_.borrow().try_map([&](const auto &rows) noexcept -> reloco::result<reloco::string_view> {
      if (at.model().as_ptr() != this || at.row >= rows.size()) {
        return reloco::string_view();
      }
      return reloco::string_view(rows[at.row]);
    });
  }
  reloco::ref_cell<reloco::vector<reloco::string_view>> rows_{};
};

// case: bad override_projection_returns_part_of_its_argument
// The closure returns a view of `at` itself: the result refers to `at`, which the trait's signature does not say.
struct named_index {
  reloco::string_view name{};
};
struct named_base {
  virtual ~named_base() = default;
  [[nodiscard]] virtual reloco::result<reloco::cell_ref<reloco::string_view>> name(const named_index &at) const noexcept
      RELOCO_LIFETIMEBOUND = 0;
};
struct named_model final : named_base {
  [[nodiscard]] reloco::result<reloco::cell_ref<reloco::string_view>>
  name(const named_index &at) const noexcept RELOCO_LIFETIMEBOUND override { // expect: reloco-annotation
    return rows_.borrow().try_map([&](const auto &) noexcept -> reloco::result<reloco::string_view> { return at.name; });
  }
  reloco::ref_cell<reloco::vector<reloco::string_view>> rows_{};
};
} // namespace a1_model
void good_override_projection_compares_its_argument() {
  const a1_model::list_model m;
  const a1_model::index at{0, m};
  const auto r = m.data(at);
  sink(r ? 1 : 0);
}
void bad_override_projection_returns_part_of_its_argument() {
  const a1_model::named_model m;
  const a1_model::named_index at{"x"};
  const auto r = m.name(at);
  sink(r ? 1 : 0);
}

// case: good stored_through_an_accessor_of_the_result run
namespace a1_through_accessor {
struct RELOCO_POINTER view {
  reloco::string_view text;
  void set(reloco::string_view t RELOCO_LIFETIME_CAPTURE_BY_THIS) { text = t; }
};
// The borrow reaches the result through `->`, through a reference to it, or in one branch of a choice.
inline reloco::optional<view> arrow(const std::string &s RELOCO_LIFETIMEBOUND) {
  reloco::optional<view> out{view()};
  out->set(reloco::string_view(s));
  return out;
}
inline view reference(const std::string &s RELOCO_LIFETIMEBOUND) {
  view out;
  view &r = out;
  r.set(reloco::string_view(s));
  return out;
}
struct RELOCO_POINTER pair {
  reloco::string_view a;
  reloco::string_view b;
};
inline pair choice(const std::string &s RELOCO_LIFETIMEBOUND, bool first) {
  pair out;
  (first ? out.a : out.b) = reloco::string_view(s);
  return out;
}
} // namespace a1_through_accessor
void good_stored_through_an_accessor_of_the_result() {
  const std::string keep(40, 'x');
  const auto v = a1_through_accessor::arrow(keep);
  sink(static_cast<int>(v->text.size() + a1_through_accessor::reference(keep).text.size() +
                        a1_through_accessor::choice(keep, true).a.size()));
}

// case: bad stored_through_an_accessor_without_hint run
namespace a1_through_accessor_bad {
struct RELOCO_POINTER view {
  reloco::string_view text;
  void set(reloco::string_view t RELOCO_LIFETIME_CAPTURE_BY_THIS) { text = t; }
};
inline reloco::optional<view> arrow(const std::string &s) { // expect: reloco-annotation
  reloco::optional<view> out{view()};
  out->set(reloco::string_view(s));
  return out;
}
} // namespace a1_through_accessor_bad
void bad_stored_through_an_accessor_without_hint() {
  const auto v = a1_through_accessor_bad::arrow(std::string(40, 'x')); // expect: reloco-borrow @dies
  sink(static_cast<int>(v->text[0]));                                  // expect: reloco-borrow @dies
}

// case: good promise_makes_the_handle_of_its_frame run
// get_return_object refers to the promise, which lives on in the coroutine's frame after the compiler has handed the
// result to the caller. It takes no hint: clang would see the address of a local in every such coroutine.
namespace a1_owned {
struct owned {
  struct promise_type {
    owned get_return_object() noexcept {
      return owned{std::coroutine_handle<promise_type>::from_promise(*this)};
    }
    std::suspend_never initial_suspend() noexcept { return {}; }
    std::suspend_always final_suspend() noexcept { return {}; }
    void return_void() noexcept {}
    void unhandled_exception() noexcept { std::terminate(); }
  };
  explicit owned(std::coroutine_handle<promise_type> h) noexcept : handle(h) {}
  owned(const owned &) = delete;
  owned &operator=(const owned &) = delete;
  owned(owned &&o) noexcept : handle(std::exchange(o.handle, {})) {}
  owned &operator=(owned &&) = delete;
  ~owned() { destroy(); }
  [[nodiscard]] bool finished() const noexcept { return handle.done(); }
  void destroy() noexcept {
    if (handle) {
      RELOCO_UNSAFE("handle is the frame this owns, suspended at its end") { handle.destroy(); }
      handle = {};
    }
  }
  std::coroutine_handle<promise_type> handle;
};
inline owned count(int &n RELOCO_LIFETIMEBOUND) {
  ++n;
  co_return;
}
} // namespace a1_owned
void good_promise_makes_the_handle_of_its_frame() {
  int n = 0;
  { const a1_owned::owned o = a1_owned::count(n); }
  sink(n);
}

// case: good recursion_reached_through_many_calls run
// Rules that call each other in a long circle, with a second cursor lent to each: the way back is long, and at each
// call only the argument asked about matters. What they return is a copy of what a cursor carries, not the cursor.
// (The caller comes first: what is known of the rules is then worked out from here.)
namespace a1_circle {
struct RELOCO_POINTER cursor {
  reloco::string_view text;
  [[nodiscard]] reloco::string_view rest() const noexcept { return text; }
};
reloco::string_view parse(cursor &c, cursor &t) noexcept;
} // namespace a1_circle
void good_recursion_reached_through_many_calls() {
  const std::string text(40, 'x');
  reloco::string_view rest;
  {
    a1_circle::cursor c{reloco::string_view(text)};
    a1_circle::cursor t{reloco::string_view(text)};
    rest = a1_circle::parse(c, t);
  }
  sink(static_cast<int>(rest.size()));
}
namespace a1_circle {
reloco::string_view r1(cursor &c, cursor &t, int n) noexcept;
inline reloco::string_view parse(cursor &c, cursor &t) noexcept { return r1(c, t, 3); }
inline reloco::string_view r8(cursor &c, cursor &t, int n) noexcept {
  if (n == 0) {
    return t.rest();
  }
  return n == 1 ? c.rest() : r1(c, t, n - 1);
}
inline reloco::string_view r7(cursor &c, cursor &t, int n) noexcept { return r8(c, t, n); }
inline reloco::string_view r6(cursor &c, cursor &t, int n) noexcept { return r7(c, t, n); }
inline reloco::string_view r5(cursor &c, cursor &t, int n) noexcept { return r6(c, t, n); }
inline reloco::string_view r4(cursor &c, cursor &t, int n) noexcept { return r5(c, t, n); }
inline reloco::string_view r3(cursor &c, cursor &t, int n) noexcept { return r4(c, t, n); }
inline reloco::string_view r2(cursor &c, cursor &t, int n) noexcept { return r3(c, t, n); }
inline reloco::string_view r1(cursor &c, cursor &t, int n) noexcept { return r2(c, t, n); }
} // namespace a1_circle

// case: good rule_given_as_a_function_pointer run
// Nothing shows what an indirect call returns, and the pointer's type cannot say it: a generic function that passes
// the result on is not asked for a hint, which would be wrong for each rule that returns a copy.
namespace a1_indirect {
struct RELOCO_POINTER stream {
  reloco::string_view text;
  std::size_t at = 0;
};
template <typename Rule> reloco::string_view attempt(stream &s, Rule &&rule) {
  const stream saved = s;
  reloco::string_view result = rule(s);
  if (result.empty()) {
    s = saved;
  }
  return result;
}
inline reloco::string_view word(stream &s) {
  ++s.at;
  return s.text;
}
} // namespace a1_indirect
void good_rule_given_as_a_function_pointer() {
  const std::string text(40, 'x');
  a1_indirect::stream s{reloco::string_view(text)};
  sink(static_cast<int>(a1_indirect::attempt(s, a1_indirect::word).size()));
}

// case: bad view_of_a_view_of_its_own_buffer
class bad_line {
public:
  [[nodiscard]] reloco::string_view at_once() const noexcept { // expect: reloco-annotation
    return buf_.as_span().first(length_);
  }
  [[nodiscard]] reloco::string_view by_name() const noexcept { // expect: reloco-annotation
    const reloco::string_view text = buf_.as_span().first(length_);
    return text;
  }

private:
  reloco::array<char, 16> buf_{};
  std::size_t length_ = 0;
};

// case: good view_of_a_view_it_borrows
class RELOCO_POINTER good_line {
public:
  explicit good_line(reloco::span<const char> text RELOCO_LIFETIMEBOUND) noexcept : text_(text) {}
  [[nodiscard]] reloco::string_view start() const noexcept { return text_.first(1); }

private:
  reloco::span<const char> text_;
};
