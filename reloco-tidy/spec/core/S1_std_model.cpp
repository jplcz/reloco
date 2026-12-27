// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule S1: the standard library follows the same rules as user code, from stated facts instead of derived ones:
// its headers cannot carry reloco's tags, and their bodies differ between implementations.
//
//  * Owners (vector, string, map, optional, unique_ptr, function, ...) own their elements. What they hand out by
//    reference, pointer, iterator or view borrows the owner; their non-const members other than accessors mutate
//    it; elements they are given are copied in, carrying what the elements borrow.
//  * Co-owners (shared_ptr, weak_ptr): a copy is another owner, not a borrow (Rc::clone).
//  * Views (string_view, span, reference_wrapper) borrow what they are built from; what they hand out borrows
//    that memory, not the view (&'a str is Copy).
//
// Rust:      Vec, String, BTreeMap, Option, Box, Rc / Weak, &str, &[T].
// Prevents:  iterator and reference invalidation, views of dead strings, dangling get() results.
// Stated:    reloco-tidy's StdModel; the rest of namespace std is derived from its bodies.
//
// std: c++23 (span streams)

#include "rules.hpp"

#include <algorithm>
#include <atomic>
#include <array>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <spanstream>
#include <sstream>
#include <string>
#include <string_view>
#include <syncstream>
#include <utility>
#include <vector>

using rules::sink;

// case: bad element_reference_then_push_back run
void bad_element_reference_then_push_back() {
  std::vector<long> v{1};
  const long &r = v.at(0);
  for (long i = 0; i < 64; ++i)
    v.push_back(i); // expect: reloco-borrow
  sink(r);
}

// case: bad iterator_then_push_back run
void bad_iterator_then_push_back() {
  std::vector<long> v{1, 2};
  auto it = v.begin();
  for (long i = 0; i < 64; ++i)
    v.push_back(i); // expect: reloco-borrow
  RULES_UNSAFE("it points into v, still alive and unchanged since: the borrow check shows it is not") { sink(*it); }
}

// case: good copy_of_element_survives_push_back run
void good_copy_of_element_survives_push_back() {
  std::vector<long> v{1};
  const long first = v.at(0);
  for (long i = 0; i < 64; ++i)
    v.push_back(i);
  sink(first + static_cast<long>(v.size()));
}

// case: good read_while_element_borrowed run
void good_read_while_element_borrowed() {
  std::vector<long> v{1, 2};
  const long &r = v.at(1);
  sink(static_cast<long>(v.size()) + r);
}

// case: bad view_of_temporary_string run
void bad_view_of_temporary_string() {
  const std::string_view sv = std::string(64, 'x'); // expect: reloco-borrow
  sink(sv.at(0));
}

// case: bad view_outlives_string run
void bad_view_outlives_string() {
  std::string_view sv;
  {
    const std::string s(64, 'y');
    sv = s; // expect: reloco-borrow @dies
  }
  sink(sv.at(0)); // expect: reloco-borrow @dies
}

// case: good view_copied_out_of_short_lived_view run
void good_view_copied_out_of_short_lived_view() {
  const std::string s(64, 'z');
  std::string_view kept;
  {
    const std::string_view whole = s;
    kept = whole.substr(1); // borrows `s`, not `whole`
  }
  sink(kept.at(0));
}

// case: bad string_mutated_while_viewed run
void bad_string_mutated_while_viewed() {
  std::string s(16, 'a');
  const std::string_view sv = s;
  s.append(256, 'b'); // expect: reloco-borrow
  sink(sv.at(0));
}

// case: bad span_outlives_vector run
void bad_span_outlives_vector() {
  std::span<const long> sp;
  {
    const std::vector<long> v{1, 2, 3};
    sp = std::span<const long>(v); // expect: reloco-borrow @dies
  }
  RULES_UNSAFE("sp views three longs: the borrow check shows the vector is gone") {
    sink(sp[0]); // expect: reloco-borrow @dies
  }
}

// case: bad vector_of_views_outlives_string run
void bad_vector_of_views_outlives_string() {
  std::vector<std::string_view> views;
  {
    const std::string s(64, 'q');
    views.push_back(s); // expect: reloco-borrow @dies
  }
  sink(views.at(0).at(0)); // expect: reloco-borrow @dies
}

// case: good vector_of_views_within_string_scope run
void good_vector_of_views_within_string_scope() {
  const std::string s(64, 'q');
  std::vector<std::string_view> views;
  views.push_back(s);
  views.push_back(s.substr(0, 0).empty() ? std::string_view(s) : std::string_view());
  sink(views.at(0).at(0));
}

// case: bad unique_get_then_reset run
void bad_unique_get_then_reset() {
  auto p = std::make_unique<long>(4);
  const long *raw = p.get();
  p.reset(); // expect: reloco-borrow
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") { sink(*raw); }
}

// case: bad map_value_reference_then_erase run
void bad_map_value_reference_then_erase() {
  std::map<int, long> m{{1, 10}};
  const long &r = m.at(1);
  m.erase(1); // expect: reloco-borrow
  sink(r);
}

// case: bad optional_value_then_reset
// Static only: the value lives inside the optional, so the stale read stays in bounds.
void bad_optional_value_then_reset() {
  std::optional<long> o(3);
  const long &r = o.value();
  o.reset(); // expect: reloco-borrow
  sink(r);
}

// case: good shared_copy_outlives_reset_of_original run
void good_shared_copy_outlives_reset_of_original() {
  auto a = std::make_shared<long>(5);
  const std::shared_ptr<long> b = a; // another owner
  a.reset();
  RULES_UNSAFE("b owns a long: make_shared made it") { sink(*b); }
}

// case: good weak_observer_outlives_reset run
void good_weak_observer_outlives_reset() {
  auto a = std::make_shared<long>(6);
  const std::weak_ptr<long> w = a;
  a.reset();
  sink(w.expired() ? 1 : 0);
}

// case: bad shared_get_then_reset run
void bad_shared_get_then_reset() {
  auto a = std::make_shared<long>(7);
  const long *raw = a.get();
  a.reset(); // expect: reloco-borrow
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") { sink(*raw); }
}

// case: good container_built_from_range_does_not_borrow_it run
void good_container_built_from_range_does_not_borrow_it() {
  std::vector<long> src{1, 2, 3};
  const std::vector<long> copy(src.begin(), src.end());
  src.clear();
  sink(copy.at(0));
}

// case: bad function_outlives_captured_local run
void bad_function_outlives_captured_local() {
  std::function<long()> f;
  {
    long n = 8;
    f = [&n] { return n; }; // expect: reloco-borrow @dies
  }
  sink(f()); // expect: reloco-borrow @dies
}

// case: bad reference_wrapper_outlives_target run
void bad_reference_wrapper_outlives_target() {
  std::vector<std::reference_wrapper<const long>> refs;
  {
    const long n = 9;
    refs.push_back(std::cref(n)); // expect: reloco-borrow @dies
  }
  sink(refs.at(0).get()); // expect: reloco-borrow @dies
}

// case: bad max_of_temporary
// Static only: the temporary's stack slot is not reused before the read.
void bad_max_of_temporary(long a) {
  const long &m = std::max(a, 1L); // expect: reloco-borrow
  sink(m);
}

// case: bad map_subscript_inserts_while_borrowed
// Static only: std::map does not move its nodes; Rust's entry() takes the map mutably all the same.
void bad_map_subscript_inserts_while_borrowed() {
  std::map<int, long> m{{1, 10}};
  const long &r = m.at(1);
  m[2] = 20; // expect: reloco-borrow
  sink(r);
}

// case: bad pair_of_view_outlives_string run
void bad_pair_of_view_outlives_string() {
  std::pair<int, std::string_view> p{0, {}};
  {
    const std::string s(64, 'p');
    p = std::make_pair(1, std::string_view(s)); // expect: reloco-borrow @dies
  }
  sink(p.second.at(0)); // expect: reloco-borrow @dies
}

// case: bad lock_outlives_mutex
// Static only: destroying a locked mutex is undefined, not a memory error ASan sees.
void bad_lock_outlives_mutex() {
  std::unique_lock<std::mutex> held;
  {
    std::mutex m;
    held = std::unique_lock<std::mutex>(m); // expect: reloco-borrow @dies
  }
  sink(held.owns_lock() ? 1 : 0); // expect: reloco-borrow @dies
}

// case: good owner_of_bytes_does_not_borrow_source_range run
void good_owner_of_bytes_does_not_borrow_source_range() {
  std::vector<unsigned char> out;
  {
    const std::vector<unsigned char> block{1, 2, 3};
    RULES_UNSAFE("both iterators come from block, begin before end") { out.assign(block.begin(), block.end()); }
  }
  sink(out.at(0));
}

// Arguments forwarded by make_unique or emplace do what the constructor they reach does to them.
namespace s1 {
struct counted {
  int n = 0;
  int get() const { return n; }
};
struct [[gsl::Pointer]] watcher {
  explicit watcher(const counted &c [[clang::lifetimebound]]) : c_(&c) {}
  int read() const {
    RULES_UNSAFE("a watcher borrows the counted it was built from") { return c_->get(); }
  }

private:
  const counted *c_;
};
struct bumper {
  explicit bumper(counted &c) : n(++c.n) {}
  int n;
};
} // namespace s1

// case: good forwarded_to_shared_constructor run
void good_forwarded_to_shared_constructor() {
  s1::counted c;
  const s1::watcher a(c);
  const auto b = std::make_unique<s1::watcher>(c);
  std::optional<s1::watcher> o;
  o.emplace(c);
  RULES_UNSAFE("b owns a watcher: make_unique made it") { sink(a.read() + b->read() + o.value().read()); }
}

// case: bad forwarded_to_writing_constructor
void bad_forwarded_to_writing_constructor() {
  s1::counted c;
  const s1::watcher a(c);
  const auto b = std::make_unique<s1::bumper>(c); // expect: reloco-borrow
  RULES_UNSAFE("b owns a bumper: make_unique made it") { sink(a.read() + b->n); }
}

// case: bad emplaced_view_keeps_its_argument
// `o.emplace(c)` builds a watcher of `c` in place: the optional keeps the borrow of `c` the constructor takes, so
// writing `c` while it lives is Rust's E0506 (`o.insert(Watcher::new(&c))`).
void bad_emplaced_view_keeps_its_argument() {
  s1::counted c;
  std::optional<s1::watcher> o;
  o.emplace(c);
  c.n = 2; // expect: reloco-borrow
  sink(o.value().read());
}

// case: bad emplaced_back_view_keeps_its_argument
void bad_emplaced_back_view_keeps_its_argument() {
  s1::counted c;
  std::vector<s1::watcher> v;
  v.emplace_back(c);
  c.n = 3; // expect: reloco-borrow
  sink(v.at(0).read());
}

// case: bad made_unique_view_outlives_its_string run
// `make_unique<string_view>(s)` builds the view in place from `s`, through the string's conversion to a view: the
// box keeps that borrow (Rust: `Box::new(s.as_str())` is a `Box<&str>`).
void bad_made_unique_view_outlives_its_string() {
  std::unique_ptr<std::string_view> p;
  {
    const std::string s(40, 'x');
    p = std::make_unique<std::string_view>(s); // expect: reloco-borrow
  }
  RULES_UNSAFE("p owns a view: make_unique made it") { sink(static_cast<long>(p->at(0))); }
}

// case: bad emplaced_view_converted_from_a_string run
void bad_emplaced_view_converted_from_a_string() {
  std::vector<std::string_view> v;
  {
    const std::string s(40, 'x');
    v.emplace_back(s); // expect: reloco-borrow
  }
  sink(static_cast<long>(v.at(0).at(0)));
}

// case: bad initializer_list_elements_carry_their_borrows run
// `{sv}` as an initializer_list is Rust's slice literal `&[sv]`: what the vector copies out of it carries what `sv`
// borrows.
void bad_initializer_list_elements_carry_their_borrows() {
  std::vector<std::string_view> v;
  {
    const std::string s(40, 'x');
    const std::string_view sv(s); // expect: reloco-borrow
    v = std::vector<std::string_view>{sv};
  }
  sink(static_cast<long>(v.at(0).at(0)));
}

// A range pipeline copies a view it is given (a string_view), and borrows a container it is given by reference:
// `sv | views::split(',')` carries what sv borrows, `v | views::filter(p)` borrows v (Rust: an iterator adaptor
// over `s.split(',')` or `v.iter()`).
namespace s1 {
inline auto fields_of_a_literal() {
  return std::string_view("a,b,c,d") | std::views::split(',') | std::views::drop(1) | std::views::take(2) |
         std::views::transform([](auto field) { return std::string_view(field); });
}
} // namespace s1

// case: good pipeline_over_a_literal_copies_the_view run
void good_pipeline_over_a_literal_copies_the_view() {
  long n = 0;
  for (const auto field : s1::fields_of_a_literal())
    n += std::ranges::distance(field);
  sink(n);
}

// case: bad pipeline_over_a_local_escapes run
void bad_pipeline_over_a_local_escapes() {
  const auto evens_of_a_local = [] {
    std::vector<int> v{1, 2, 3, 4};
    return v | std::views::filter([](int x) { return x % 2 == 0; }) | // expect: reloco-borrow
           std::views::transform([](int x) { return x * 10; }) | std::views::take(2);
  };
  long n = 0;
  for (const int x : evens_of_a_local())
    n += x;
  sink(n);
}

// case: bad adopted_pointer_carries_its_borrows run
// An owner adopting a raw pointer (`reset(p)`) owns what it points to, and with it what that borrows.
void bad_adopted_pointer_carries_its_borrows() {
  std::unique_ptr<std::string_view> p;
  {
    const std::string s(40, 'x');
    RULES_UNSAFE("a new view, adopted at once") { p.reset(new std::string_view(s)); } // expect: reloco-borrow
  }
  RULES_UNSAFE("p owns the view it adopted") { sink(static_cast<long>(p->at(0))); }
}

// An algorithm that writes to an output iterator returns that iterator: what it read from stays where it was.

// case: good copy_result_is_the_output_iterator run
void good_copy_result_is_the_output_iterator() {
  std::string out;
  auto it = std::back_inserter(out);
  {
    const std::string text = "abc";
    it = std::copy(text.begin(), text.end(), it);
  }
  it = 'd'; // back_insert_iterator's assignment appends
  sink(static_cast<int>(out.size()));
}

// case: bad find_result_is_the_input_iterator
// find returns an iterator into the range it searched.
void bad_find_result_is_the_input_iterator() {
  std::string::const_iterator at{};
  {
    const std::string text = "xyz";
    at = std::find(text.begin(), text.end(), 'x'); // expect: reloco-borrow
  }
  sink(at == std::string::const_iterator{});
}

// case: good directory_iterator_keeps_no_borrow_of_its_path
// Rust's `fs::read_dir(path)` returns a ReadDir that owns its stream: the path (here a temporary converted from a
// string) is not borrowed, and an entry's path copied out is owned.
void good_directory_iterator_keeps_no_borrow_of_its_path() {
  const std::string dir = ".";
  int n = 0;
  for (const auto &entry : std::filesystem::directory_iterator(dir)) {
    static_cast<void>(entry);
    ++n;
  }
  std::filesystem::path first;
  RULES_UNSAFE("the directory is not empty: the iterator is not the end one") {
    first = std::filesystem::directory_iterator(dir)->path();
  }
  sink(n + static_cast<int>(first.empty()));
}

// case: good file_stream_keeps_no_borrow_of_its_path run
// Rust's `File::open(path)` copies the path into the open call and owns the handle it gets: a stream opened from a
// temporary string keeps nothing of it.
void good_file_stream_keeps_no_borrow_of_its_path() {
  const std::string_view name = "/dev/null";
  std::ifstream in(std::string(name), std::ios::binary);
  std::ofstream out{std::string(name)};
  std::fstream both(std::string(name), std::ios::in | std::ios::out);
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  out << text;
  sink(static_cast<int>(text.size()) + static_cast<int>(both.good()));
}

// case: bad stream_iterator_outlives_its_stream
// An istreambuf_iterator reads through the stream's buffer: it borrows the stream, as Rust's `Bytes<&mut File>`.
void bad_stream_iterator_outlives_its_stream() {
  std::istreambuf_iterator<char> it;
  {
    std::ifstream in("/dev/null");
    it = std::istreambuf_iterator<char>(in); // expect: reloco-borrow
  }
  sink(static_cast<int>(it == std::istreambuf_iterator<char>()));
}

// case: bad span_buffer_outlives_its_memory
// A span buffer reads and writes memory it does not own (Rust's `Cursor<&mut [u8]>`): it borrows that memory.
void bad_span_buffer_outlives_its_memory() {
  std::spanbuf buffer;
  {
    std::array<char, 16> bytes{'x'};
    buffer = std::spanbuf(std::span<char>(bytes)); // expect: reloco-borrow
  }
  sink(buffer.sgetc());
}

// case: bad span_stream_given_memory_that_dies
// `span(s)` hands the stream new memory to read: the stream borrows it from then on.
void bad_span_stream_given_memory_that_dies() {
  std::ispanstream in(std::span<const char>{});
  {
    std::string text = "12";
    in.span(std::span<char>(text)); // expect: reloco-borrow
  }
  int x = 0;
  in >> x;
  sink(x);
}

// case: good stream_reads_into_a_short_lived_variable run
// Extraction writes the variable and keeps nothing of it.
void good_stream_reads_into_a_short_lived_variable() {
  std::istringstream in("1 2");
  int sum = 0;
  for (int i = 0; i < 2; ++i) {
    int x = 0;
    in >> x;
    sum += x;
  }
  sink(sum);
}

// case: bad stream_iterator_emplaced_from_a_derived_stream
// `emplace(os)` builds an ostream_iterator from an ostringstream through its base: the iterator borrows the stream.
void bad_stream_iterator_emplaced_from_a_derived_stream() {
  std::optional<std::ostream_iterator<int>> out;
  {
    std::ostringstream os;
    out.emplace(os); // expect: reloco-borrow
  }
  *out.value() = 1;
}

// case: bad synchronized_stream_outlives_its_stream
// A synchronized stream hands its text to the wrapped one, at the latest when destroyed: it borrows that stream.
void bad_synchronized_stream_outlives_its_stream() {
  std::optional<std::osyncstream> out;
  {
    std::ostringstream os;
    out.emplace(os); // expect: reloco-borrow
  }
  out.value() << 1;
}

// case: bad inserter_writes_while_vector_is_borrowed run
// An inserter borrows its vector mutably from its creation (Rust's `Extend` through `&mut Vec`): a reference into
// the vector taken while it lives conflicts, and the inserts reallocate what that reference refers to.
void bad_inserter_writes_while_vector_is_borrowed() {
  std::vector<int> v{1};
  std::back_insert_iterator<std::vector<int>> it(v);
  const int &first = v.at(0); // expect: reloco-borrow
  for (int i = 0; i < 64; ++i)
    *it = i; // expect: reloco-borrow
  sink(first);
}

// case: good inserter_done_before_vector_is_borrowed run
void good_inserter_done_before_vector_is_borrowed() {
  std::vector<int> v{1};
  const std::array<int, 3> more{1, 2, 3};
  std::copy(more.begin(), more.end(), std::back_inserter(v));
  const int &first = v.at(0);
  sink(first);
}

// case: bad directory_entry_outlives_its_iterator
// The entry lives in the iterator's stream: a reference to it dangles once a temporary iterator is gone.
void bad_directory_entry_outlives_its_iterator() {
  const std::filesystem::path dir = ".";
  RULES_UNSAFE("the directory is not empty: the iterator is not the end one") {
    const std::filesystem::path &p = std::filesystem::directory_iterator(dir)->path(); // expect: reloco-borrow
    sink(static_cast<int>(p.empty()));
  }
}

// case: good atomic_assigned_while_shared run
// Assigning a value to an atomic is a store through a shared reference (Rust's `AtomicBool::store(&self)`).
void good_atomic_assigned_while_shared() {
  std::atomic<bool> stop{false};
  const std::atomic<bool> &seen = stop;
  stop = true;
  sink(static_cast<int>(seen.load()));
}
