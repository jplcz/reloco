<!--
SPDX-FileCopyrightText: 2027 Jarosław Pelczar

SPDX-License-Identifier: BSD-2-Clause
-->

# Unit tests: `test.hpp`

A small framework for tests, for programs on a computer and for targets without an operating system. It needs no
exceptions and no RTTI, takes its memory from you, and knows `result`, `optional` and the errors of reloco.

| Header | |
|---|---|
| `reloco/test.hpp` | tests and checks; each file with tests includes it |
| `reloco/test_short_names.hpp` | `CHECK_EQ` for `RELOCO_CHECK_EQ` and so on, for files in which nothing else has these names |
| `reloco/test_cases.hpp` | [one body for several tests](#one-body-for-several-tests): rows, types, fixtures |
| `reloco/test_faults.hpp` | [tests of what goes wrong](#every-failure-once) |
| `reloco/test_negative.hpp` | [what has to be refused](#what-has-to-be-refused): tables, damaged inputs; [tests of tests](#tests-of-tests) |
| `reloco/test_random.hpp` | [random inputs](#random-inputs), and steps in a random order |
| `reloco/test_files.hpp` | [a folder of files](#a-folder-of-files) and the answers to them |
| `reloco/test_runner.hpp` | `test::run(options)`, for a target without a command line |
| `reloco/test_main.hpp` | `RELOCO_TEST_MAIN()`, for a program with one |
| `reloco/test_process.hpp` | [what has to stop the program](#what-has-to-stop-the-program), and a process for each test |
| `reloco/test_compile.hpp` | [what must not compile](#what-must-not-compile) |
| `reloco/test_junit.hpp` | the report of `--junit` |

## A first test

```cpp
// test_ring.cpp
#include <reloco/test.hpp>
#include <reloco/vector.hpp>

RELOCO_TEST(vector, keeps_its_elements) {
  reloco::vector<int> v(t.allocator());
  RELOCO_REQUIRE_OK(v.try_push_back(7));
  RELOCO_CHECK_EQ(v.size(), 1);
  RELOCO_CHECK_EQ(v[0], 8, "after one of", 1);
}
```

```cpp
// main.cpp
#include <reloco/test_main.hpp>

RELOCO_TEST_MAIN();
```

```cmake
add_executable(my_tests test_ring.cpp main.cpp)
target_link_libraries(my_tests PRIVATE jplcz_reloco::reloco)
enable_testing()
reloco_discover_tests(my_tests)   # each test becomes a CTest
```

It says what was compared, where, and what was there. Whatever stands behind the two values is printed, too:

```
FAILED vector.keeps_its_elements
  test_ring.cpp:9: v[0] == 8
    left:  7
    right: 8
    note: after one of 1
reloco-test: 0 passed, 1 failed, 0 skipped
```

`suite` and `name` are names as for variables; tests of one suite can be chosen together, with `--only "vector.*"`. `t` is the `const reloco::test::context &` of the test that runs. A
function that helps several tests takes it, under this name, and uses the same macros:

```cpp
void fill(const reloco::test::context &t, reloco::vector<int> &v, int count) noexcept {
  for (int i = 0; i < count; ++i) {
    RELOCO_REQUIRE_OK(v.try_push_back(i));
  }
}
```

Threads may share `t`, if they end before the test does, as those of `reloco::scope` do.

## Checks and requirements

A *check* goes on after a failure. A *requirement* ends the function.

| Check | Requirement | Holds if |
|---|---|---|
| `RELOCO_CHECK(x)` | `RELOCO_REQUIRE(x)` | `x` is true; a `result` or `optional` has a value |
| `RELOCO_CHECK_EQ(a, b)`, `_NE`, `_LT`, `_LE`, `_GT`, `_GE` | `RELOCO_REQUIRE_EQ(a, b)`, ... | `a == b`, ... |
| `RELOCO_CHECK_OK(r)` | `RELOCO_REQUIRE_OK(r)` | `r` has a value; otherwise its error is printed |
| `RELOCO_CHECK_ERROR(r, error::timed_out)` | `RELOCO_REQUIRE_ERROR(r, error::timed_out)` | `r` failed with this error, and not with another one |
| `RELOCO_CHECK_RANGE_EQ(a, b)` | | both have the same elements; says the first that differs |
| | `RELOCO_REQUIRE_VALUE(auto v, try_make())` | there is a value, which becomes `v` |
| | `RELOCO_FAIL("why")` | never |

- **Numbers are compared by their value**, whatever their types: `-1` is not `4294967295U`, and `size() == 3` needs no
  `3U`.
- **Texts are compared as texts**, also literals and `const char *`. If they have several lines, the difference is
  printed as a patch.
- **Ranges** without an `==` of their own are compared by their elements.
- Each argument is calculated once. A check gives a `bool`, for `if (!RELOCO_CHECK(...)) { ... }`.
- Commas in an argument do no harm: `RELOCO_CHECK_EQ(std::pair(1, 2), p)`. Only those in braces need parentheses, as
  in all macros: `RELOCO_CHECK_EQ((point{1, 2}), p)`.

**A requirement ends the function with `return`**, since there are no exceptions. So the function has to return nothing,
and who called it goes on. `if (t.failed()) { return; }` ends the caller as well.

**In a lambda or a helper** the macros need `t`, so capture or pass it. A requirement ends only the lambda:

```cpp
RELOCO_TEST(numbers, are_small) {
  const auto is_small = [&t](int n) noexcept {
    RELOCO_REQUIRE_GE(n, 0);                              // ends the lambda, not the test
    RELOCO_CHECK_LT(n, 10, "n", n);
  };
  const auto half = [&t](int n) noexcept {                // returns a value, so it has no requirements
    if (!RELOCO_CHECK_EQ(n % 2, 0)) {
      return 0;
    }
    return n / 2;
  };
  is_small(half(4));
  if (t.failed()) {
    return;
  }
  is_small(half(6));
}
```

A failure shows the line in the lambda. If that does not say which call it was, give a value to print, as above.

A test that returns a `result<void>` can use the macros for errors, and an error that it returns is a failure:

```cpp
RELOCO_TEST_RESULT(toml, reads_a_table) {
  RELOCO_ASSIGN_OR_RETURN(const auto doc, reloco::toml::parse(text, t.allocator()));
  RELOCO_CHECK_EQ(doc.size(), 3);
  return {};
}
```

`t.skip("needs a network"); return;` ends a test that cannot run here.

## One body for several tests

These are in `reloco/test_cases.hpp`.

### A table

```cpp
struct number_case {
  reloco::string_view name;
  reloco::string_view text;
  int value;
};
constexpr reloco::array<number_case, 3> numbers{{{"zero", "0", 0}, {"negative", "-7", -7}, {"a plus", "+7", 7}}};

RELOCO_TEST_EACH(parse, a_number, numbers) {
  RELOCO_REQUIRE_VALUE(const int read, row.text.try_parse<int>());
  RELOCO_CHECK_EQ(read, row.value);
}
```

**Each row is a test of its own**, `parse.a_number/1` and so on, which runs also if another one fails, and can be chosen
alone. CTest shows each. A failure says which row it was, with its `name` if the rows have one, and otherwise the row
itself, if it can be printed:

```
FAILED parse.a_number/3
  row 3 is "a plus"
```

`--only parse.a_number` runs all rows, `--only parse.a_number/3` one of them, and `--list --verbose` says what each is.
The table is an array in front of the test, in the same file. One without rows is a failure, as it would test nothing.

### Types

```cpp
RELOCO_TEST_TYPES(vector, begins_empty, int, char, reloco::string_view) {
  reloco::vector<T> v(t.allocator());
  RELOCO_CHECK(v.empty());
}
```

`T` is the type, and there is a test for each: `vector.begins_empty/1`, with `T is int` in a failure. The body is a
template.

### The same preparation: fixtures

```cpp
struct three_numbers {
  explicit three_numbers(const reloco::test::context &t RELOCO_LIFETIMEBOUND) noexcept : v(t.allocator()) {
    for (int i = 1; i <= 3; ++i) {
      RELOCO_REQUIRE_OK(v.try_push_back(i));
    }
  }
  reloco::vector<int> v;
};

RELOCO_TEST_WITH(three_numbers, vector, clears) {
  f.v.clear();
  RELOCO_CHECK_EQ(f.v.size(), 0);
}
RELOCO_TEST_WITH(three_numbers, vector, has_three) { RELOCO_CHECK_EQ(f.v[2], 3); }
```

**Each test gets a new one**, `f`, and its destructor cleans up. Nothing is shared between tests, so their order does not
matter. It is made in one of these ways:

- `static reloco::result<F> make(const reloco::test::context &t) noexcept`, if it can fail. It may also give a
  `result<unique_ptr<F>>`.
- A constructor with `t`, as above, or one without arguments. `RELOCO_LIFETIMEBOUND` says that the fixture keeps the
  allocator of `t`; only `reloco-tidy` needs it.

If that fails, the test does, and its body does not run. It may also call `t.skip("no such device")`. The fixture lies in
memory of its own and not on the stack.

### With every fault

All three exist for [every failure once](#every-failure-once): `RELOCO_TEST_EVERY_FAULT_EACH`, `_TYPES` and `_WITH`.
Nothing fails while the fixture is made, which is new in each round. So a fixture is a good place for what was there
before the faults began.

## Memory

`t.allocator()` takes memory from the allocator of the runner and counts it. What is not freed when the test ends is a
failure:

```
FAILED cache.forgets_old_entries
  not freed: 2 blocks with 96 bytes
```

What grows always moves to a new block here, also if the allocator below could make it larger in place. So whoever keeps
a pointer into the old one is found, by AddressSanitizer for example.

`t.memory()` has the numbers while the test runs: `t.memory().blocks`, `.live`, `.peak`, `.allocations`.

## Every failure once

Most code for errors never runs: memory is not short in a test, and the disk works. `RELOCO_TEST_EVERY_FAULT` repeats a
test, and each time another step fails:

```cpp
#include <reloco/test_faults.hpp>

RELOCO_TEST_EVERY_FAULT(names, are_kept) {
  reloco::vector<int> ids(t.allocator());
  RELOCO_FAULT_EXPECT(ids.try_push_back(1));
  reloco::vector<int> sizes(t.allocator());
  const bool added = sizes.try_push_back(10).has_value();
  if (!added) {
    ids.clear();                                    // without this line, fault 2 finds the mistake
  }
  RELOCO_CHECK_EQ(ids.size(), sizes.size());
}
```

1. The first round has no fault. It has to succeed, and counts the steps that can fail: here two blocks of memory.
2. Then there are two rounds for each step: one in which **only this one** fails, as when memory is short for a moment,
   and one in which **all from it on** do, as when a disk is gone. Some mistakes show only in one of them.
3. After each round the same has to hold: what the test checks, no failed assertion, and no memory that is not freed.

It ends with the first round that fails, says which step it was, and how to repeat only this round:

```
FAILED names.are_kept
  with fault 2 of 2 (--fault 2): memory, error::allocation_failed
  test_names.cpp:11: ids.size() == sizes.size()
    left:  1
    right: 0
```

`--fault 2-` is the round with all from step 2 on. The test has to do the same each time; a round that does not come to
its step is a failure.

### What can fail

- **Memory:** each block of `t.allocator()`.
- **A device of the test:** it asks the plan before it does anything, and returns the error.

  ```cpp
  class my_disk {
  public:
    explicit my_disk(const reloco::test::fault_plan &faults RELOCO_LIFETIMEBOUND) noexcept : faults_(faults) {}

    reloco::result<void> write(int value) noexcept {
      RELOCO_RETURN_IF_ERROR(faults_.step("write of my_disk"));         // or step("wait", error::timed_out)
      value_ = value;
      return {};
    }
    int value() const noexcept { return value_; }

  private:
    const reloco::test::fault_plan &faults_;
    int value_{0};
  };
  ```

  In the test, `my_disk disk(t.faults());`.
- **A place in the code that is tested,** where a call of the system could fail. Without `RELOCO_ENABLE_FAULT_INJECTION`
  this is nothing at all:

  ```cpp
  #include <reloco/fault_injection.hpp>

  struct send_point {};

  reloco::result<void> send(reloco::string_view) noexcept {
    RELOCO_FAULT_FAIL(send_point, reloco::error::connection_reset);
    return {};
  }
  ```

  All files of a program need the same setting, so let CMake give it: `reloco_discover_tests(my_tests FAULTS)`. These
  points ask the plan of their thread. A thread that the test starts says so first:
  `const auto armed = t.faults().on_this_thread();`.

- **A call of the system in reloco:** opening, reading, writing and closing files, sockets, memory maps, threads,
  processes, the reactor. Each has such a place already, in front of the call. With `RELOCO_ENABLE_FAULT_INJECTION`
  they fail in turn in a test with every fault, as the others do, and you need not write anything for it.
  [fault_points.hpp](../include/reloco/fault_points.hpp) has their names.

  In a test that has to do with something else, a pause keeps them out: `const auto calm = t.faults().pause();`. Memory
  from `default_allocator()` never fails; give the code `t.allocator()`. What io_uring or Windows does on its own after
  it was asked has no such place yet.

  `RELOCO_FAULT_FAIL_AS(send_point, reloco::result<int>, error)` is for functions of your own that return an
  `optional<result<int>>` or something else made from a `result`.

### What the test says about it

| | |
|---|---|
| `RELOCO_FAULT_EXPECT(r)` | goes on with a value. An error ends the function; that is right if a fault has happened, and **a failure if none has** |
| `RELOCO_FAULT_VALUE(auto v, try_make())` | the same, and takes the value |
| `RELOCO_TEST_EVERY_FAULT_RESULT(suite, name)` | for a test that returns a `result<void>`: the same rule for the error that it returns |
| `RELOCO_FAULT_MUST_SHOW()` | at the end of such a test: a failure if there was a fault, as nobody has passed it on |
| `t.faults().happened()` | whether one was there, for `RELOCO_CHECK(saved \|\| t.faults().happened())` |
| `const auto calm = t.faults().pause();` | nothing fails or is counted until the end of the block: for the part that looks at the result |

A test of a store usually looks like this: something is there, then a change with faults, then a pause, and a look with a
new reader. Either all of the change is there or nothing:

```cpp
RELOCO_TEST_EVERY_FAULT(store, is_old_or_new) {
  my_disk disk(t.faults());
  const bool saved = disk.write(7).has_value();
  const auto calm = t.faults().pause();
  RELOCO_CHECK_EQ(disk.value(), saved ? 7 : 0);
}
```

`tests/framework/test_faults.cpp` does this with `database.hpp`.

**Many steps** need many rounds. Above `--rounds` (4000) so many are chosen by chance, with `--seed`, and it says so.

## One chosen failure

`RELOCO_INJECT` lets a `RELOCO_FAULT_FAIL` fail in any test, until the end of the block and on this thread:

```cpp
RELOCO_TEST(client, sends_again) {
  RELOCO_INJECT(send_point, once());
  RELOCO_CHECK_ERROR(send("a"), reloco::error::connection_reset);
  RELOCO_CHECK_OK(send("a"));
}
```

| | |
|---|---|
| `nth(3)`, `once()`, `always()` | these calls |
| `chance(1, 20)` | one of 20, with the seed of the run |
| `when(condition)` | those at which a named lambda is true |
| `RELOCO_INJECT(send_point, once(), reloco::error::timed_out)` | with this error and not the one of the point |
| `optional_fault(once())` | see below |

**A fault that never happens is a failure.** Otherwise the code changes, nothing comes to the point any more, and the test
goes on to pass and tests nothing. `optional_fault` is for the few tests where that is right.

The points of reloco itself have names in `reloco::fault`. They fail before the call, so nothing has happened; only a
close that fails has closed:

```cpp
#include <reloco/c_file.hpp>
#include <reloco/fault_points.hpp>

RELOCO_TEST(log, says_that_the_disk_is_full) {
  RELOCO_REQUIRE_VALUE(auto file, reloco::owned_c_file::temporary());
  RELOCO_INJECT(reloco::fault::file_write, nth(2));
  RELOCO_CHECK_OK(file.borrow().write(reloco::string_view("one").as_bytes()));
  RELOCO_CHECK_ERROR(file.borrow().write(reloco::string_view("two").as_bytes()), reloco::error::no_space);
}
```

### Which ones no test has tried

`--faults` prints each fault point of the program after the tests: how often they came there, and how often they let it
fail. Those that never failed are at the end, also those that no test has reached:

```
my_tests --faults "*"

fault points that failed in a test:
  client.cpp:27: send_point, reached 8, failed 4
fault points that never failed:
  client.cpp:55: receive_point, never reached
```

It takes the same patterns as `--only`, for the names as they stand in the code. `--need-faults "send_*,receive_*"`
prints the same, and **it is a failure if one of them never failed**. So CI notices a new call of the system whose
failure nobody has tested:

```cmake
add_test(NAME faults COMMAND my_tests --need-faults "my::*")
```

A pattern that fits no point is a mistake (2). Neither of them goes with `--each-alone`, as the counts are in the other
processes then. A point in a template is there once the template is used. Without a command line,
`reloco::test::write_fault_points(out, "*")` does it after `run`.

The hooks of [fault_injection.hpp](fault-injection.md), which change a value for a race, work in these tests as well,
without this rule.

## What has to be refused

These are in `reloco/test_negative.hpp`, and those over a folder in `reloco/test_files.hpp`.

### A table of wrong inputs

Each row has an input, the error that it has to give, and, if you want, the place:

```cpp
#include <reloco/test_negative.hpp>
#include <reloco/toml.hpp>

using reloco::error;
using reloco::test::at;
using reloco::test::rejected;

constexpr reloco::array<rejected, 3> broken{{
    {"a = ", error::bad_message, at(1, 5)},
    {"a = 1\na = 2", error::already_exists, at(2, 1)},
    {"[a", error::bad_message},                             // wherever it is
}};

RELOCO_TEST_REJECTS(toml, refuses, broken) {
  reloco::toml_location where;
  const auto doc = reloco::toml_document::parse(row.text, t.allocator(), where);
  return {doc, at(where.line, where.column)};
}
```

The body returns any `result`, alone (`return doc;`) or with a place. **Another error is a failure as well**: a parser that
refuses everything for the wrong reason would pass otherwise. Each row is a test of its own, as with `RELOCO_TEST_EACH`.
A table may have rows of your own type, with a member `why` and perhaps a `where`.

```
FAILED toml.refuses/2
  row 2 is "a = 1\na = 2"
  test_toml.cpp:14: this row fails with what the table says
    left:  no error
    right: error::already_exists
```

### Damage to a good input

From one good input come many bad ones. The body says what it does with each:

```cpp
constexpr reloco::string_view good = "title = 'x'\n[a.b]\nc = [1, -2]\n";

RELOCO_TEST_DAMAGED(toml, survives, good, cut | flip_bits | edges) {
  const auto doc = reloco::toml_document::parse(input, t.allocator());
  if (doc) {
    RELOCO_CHECK_OK(doc->to_json(t.allocator()));           // what was accepted has to work
  }
  return doc;
}
```

| | |
|---|---|
| `cut` | it ends after each of its bytes, also before the first |
| `flip_bits` | each bit is turned |
| `edges` | 1, 2, 4 and 8 bytes at each place become 0, 1, all bits, the largest number with a sign and the smallest, in both byte orders |
| `swap_parts` | two parts beside each other change places |
| `all` | all of these |
| `must_notice` | in addition: **each change has to be refused**, as in a format with a checksum |

The first round has the good input, which has to be accepted. After that a damaged one may be refused or not, but no
assertion may fail, no memory be lost, and all checks hold. The input lies in a block of exactly its size, so
AddressSanitizer finds who reads behind it. `good` is a text, and `input` a `string_view` then, or an array of bytes, and
`input` a `span<const std::byte>`.

It ends with the first round that fails, and says what was done:

```
FAILED toml.survives
  round 44 of 1052 (--round 44): bit 5 of byte 1 is turned
  test_toml.cpp:27: doc->to_json(t.allocator()) failed: error::bad_message
```

`--round 44` repeats it. More than `--rounds` (4000) of them are chosen by chance, with `--seed`, and it says so; so take
a small input. This is no fuzzer, which learns from what the code does, but it needs no tool and is the same each time.

### A folder of files

For the messages of a parser. The body gets each file, and writes what it has to say about it:

```cpp
#include <reloco/test_files.hpp>

RELOCO_TEST_FILES(toml, says_what_is_wrong, "broken_toml") {
  const auto doc = reloco::toml_document::parse(input, t.allocator());
  answer.text(doc ? reloco::string_view("accepted") : reloco::string_view(reloco::error_name(doc.error())));
}
```

The folder is beside the source file, or the path is absolute. Its `expected.txt` has all answers:

```
==== no_value.toml
bad_message
==== twice.toml
already_exists
```

`my_tests --update` writes it, and **you look at what has changed** before you commit it. Without that, a difference is a
failure with a patch, and so is a file that is new or gone. On Windows the names come from `expected.txt`, so a new file
needs its `====` line there first. A `\r` before the end of a line counts neither
there nor in an answer. If the tests count bytes, keep git from changing the ends of lines
(`broken_toml/* -text` in `.gitattributes`).

## Random inputs

Nobody thinks of all inputs. `reloco/test_random.hpp` runs a test with many random ones, and what you check is what
should hold for all of them: the output is in order, reading gives what was written, two ways give the same.

```cpp
#include <reloco/span.hpp>
#include <reloco/test.hpp>
#include <reloco/test_random.hpp>
#include <reloco/vector.hpp>

/** Gives the largest number. It has a mistake: it takes 0 for the largest if all are below. */
int largest(reloco::span<const int> numbers) noexcept {
  int most = 0;
  for (const int n : numbers) {
    most = n > most ? n : most;
  }
  return most;
}

RELOCO_TEST_RANDOM(largest, is_one_of_them, 1000) {        // with 1000 inputs
  reloco::vector<int> v(t.allocator());
  while (any.more()) {                                     // about eight numbers
    RELOCO_REQUIRE_OK(v.try_push_back(any.in(-100, 100)));
  }
  RELOCO_SHOW(v);
  if (!any.assume(!v.empty())) {
    return;                                                // this input is of no use
  }
  const int found = largest(reloco::span<const int>(v));
  bool is_there = false;
  for (const int n : v) {
    is_there = is_there || n == found;
  }
  RELOCO_CHECK(is_there);
}
```

`any` gives the input: `any.in(low, high)`, `any.up_to(most)`, `any.boolean()`, `any.chance(1, 20)`, `any.pick(items)`,
`any.fill(bytes)`, and `any.more()` for lists. Numbers are often small or at the ends of their range, where most
mistakes are.

After a failure, the runner looks for a smaller input that fails too, and prints only the smallest:

```
FAILED largest.is_one_of_them
  a random input (--seed 7960286522194355700)
  numbers.cpp:29: is_there is false
  with this input:
    v = [-1]
  only this input: --choices 1,2
```

- **`RELOCO_SHOW(value)`** prints the value for this input, and with `--verbose` for all. Otherwise it does nothing.
- **Each input is a round of its own**, with a new `t`: memory that is not freed is found with the input that lost it.
- **`--choices`** runs the test with this one input, for a debugger. To keep it as a test, write the values into an
  ordinary one: the numbers of `--choices` mean something else as soon as the test asks for something else.
- **The same inputs each time**, so a CI system does not fail by chance. `--seed 7` gives other ones, and with
  `--repeat 100` each time is different. `--seed` with the number of a failure begins with the input that led to it.
- The test has to do the same with the same input. If a failure does not come again, this is said.
- After a failed assertion or a crash nothing is made smaller, as the program ends. `--seed N --rounds 1 --verbose`,
  with the printed number, shows the input.
- `RELOCO_CHECK_STOPS` cannot be in it, as each input would need a process.

### Steps in a random order

For an object with a state, the order of the calls matters. `RELOCO_TEST_STEPS` makes a
[fixture](#the-same-preparation-fixtures) and calls its steps in a random order. The fixture often has the object and a
simple model of it, does the same with both, and compares them in `check`, which is called after each step:

```cpp
#include <reloco/array.hpp>
#include <reloco/test.hpp>
#include <reloco/test_faults.hpp>
#include <reloco/test_random.hpp>
#include <reloco/vector.hpp>

/** A vector, and the same numbers in an array that is always large enough. */
struct vector_and_model {
  explicit vector_and_model(const reloco::test::context &t RELOCO_LIFETIMEBOUND) noexcept : real(t.allocator()) {}

  void push(const reloco::test::context &t, reloco::property::source &any) noexcept {
    const int value = any.in(-9, 9);
    if (count == model.size()) {
      return;
    }
    RELOCO_FAULT_EXPECT(real.try_push_back(value));        // after a fault this returns, and nothing may have changed
    model[count++] = value;
  }
  void pop(const reloco::test::context &) noexcept {       // a step that needs no `any`
    if (count != 0) {
      real.pop_back();
      --count;
    }
  }
  void check(const reloco::test::context &t) const noexcept { RELOCO_CHECK_RANGE_EQ(real, model.as_span().first(count)); }

  reloco::vector<int> real;
  reloco::array<int, 64> model{};
  std::size_t count{0};
};

RELOCO_TEST_STEPS(vector_and_model, vector, is_like_a_model, with_faults(1000), &vector_and_model::push,
                  &vector_and_model::pop);
```

The steps of the smallest failure are printed:

```
FAILED vector.is_like_a_model
  a random input (--seed 0)
  with fault 1: memory, error::allocation_failed
  ...
  with this input:
    step 1: push
    step 2: pop
```

`with_faults(1000)` works in `RELOCO_TEST_RANDOM`, too. With three inputs out of four, a
[step that can fail](#what-can-fail) does, alone or with all behind it; which one is a part of the input, and is made
smaller with it. So a fault comes in the middle of a long story, which `RELOCO_TEST_EVERY_FAULT` has only if you write
one. Put the simplest steps first: a smaller input prefers them.

### With a fuzzer

The same test takes the bytes of a fuzzer, which looks for inputs that reach new code:

```cpp
#include <reloco/allocator.hpp>
#include <reloco/span.hpp>
#include <reloco/test_runner.hpp>

#include <cstdio>
#include <cstdlib>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const auto put = [](reloco::string_view s) noexcept { std::fwrite(s.data(), 1, s.size(), stderr); };
  reloco::test::run_options options(put, reloco::default_allocator());
  options.only = "vector.is_like_a_model";
  if (!reloco::test::fuzz(options, reloco::span<const std::uint8_t>(data, size).as_bytes())) {
    std::abort();
  }
  return 0;
}
```

Build it with the files of the tests, without `RELOCO_TEST_MAIN()`, and with `-fsanitize=fuzzer,address`. What fails is
printed as above, and its `--choices` work in the program of the tests.

## What has to stop the program

A `RELOCO_ASSERT` that fails does not return. `reloco/test_process.hpp` checks that it does fail:

```cpp
#include <reloco/test_process.hpp>

RELOCO_TEST(vector, has_an_end) {
  const reloco::vector<int> v(t.allocator());
  RELOCO_CHECK_STOPS("RELOCO ASSERT", v[3]);
}
```

The program **starts itself again**. The new process runs only this test, as far as this line, and does the expression
there. Then it has to end, and the text has to be in what it has printed since. `""` is for an end without words, such as
`std::abort()`. Otherwise:

```
FAILED numbers.are_small
  numbers.cpp:37: small(10) stopped, but did not say "too small" but:
      [RELOCO ASSERT] Failure: n < 10
      At: numbers.cpp:21
      Message: too large
```

- Nothing that the expression changes is seen in the test, as it happens in the other process.
- The test has to do the same each time: what stands before the check runs in the other process again. If that one never
  comes to the check, it is a failure.
- It works with rows, with every fault and with threads, and on Windows. Call it on the thread of the test.
- A process that takes too long is ended: after 300 seconds, or as `--limit` says.
- The program needs `RELOCO_TEST_MAIN()` or `run_program`. Where there are no processes, as in a kernel, the check prints
  `not checked in vector.has_an_end`, and the test goes on.

Each check takes the time of a process, some milliseconds, so do not put it into a loop over thousands.

## What must not compile

A `= delete`, a `static_assert` or a missing overload is also a promise. Write what is forbidden into a file of its own:

```cpp
// no_compile.cpp
#include <reloco/test_compile.hpp>
#include <reloco/unique_ptr.hpp>

void copies(const reloco::unique_ptr<int> &a) {
#if RELOCO_CASE(copies_a_unique_ptr)        // error: deleted | delete
  auto b = a;
#endif
#if RELOCO_CASE(makes_it_from_a_number)     // error: no matching | no viable | cannot convert | conversion from
  reloco::unique_ptr<int> c = 7;
#endif
}
```

```cmake
reloco_test_must_not_compile(FILE no_compile.cpp LIBRARIES jplcz_reloco::reloco)
```

That makes three tests. `no_compile` compiles the file without any case, which has to work: if the whole file were wrong,
each case would be refused for that. `no_compile.copies_a_unique_ptr` compiles it with this case. It passes if the
compiler refuses it **and the text is in one of its messages**, so a slip of the pen does not count. Compilers use
different words; of several texts with ` | ` between them, one is enough.

`OPTIONS` gives more options to the compiler, `TEST_PREFIX` goes before the names. Nothing is linked or written.

**With `TIDY`, `reloco-tidy` has to report the case**, and the code has to compile. So you can test that your
annotations do what you want:

```cpp
// no_tidy.cpp
#include <reloco/span.hpp>
#include <reloco/test_compile.hpp>
#include <reloco/vector.hpp>

int first(reloco::vector<int> &v) noexcept {
  const reloco::span<const int> all(v);
#if RELOCO_CASE(grows_what_is_borrowed)     // error: while it is borrowed
  (void)v.try_push_back(1);
#endif
  return all[0];
}
```

```cmake
include(<reloco>/reloco-tidy/RelocoTidy.cmake)      # says where reloco-tidy is
reloco_test_must_not_compile(FILE no_tidy.cpp TIDY LIBRARIES jplcz_reloco::reloco)
```

## Tests of tests

**A check that has to fail.** For functions that check something themselves:

```cpp
RELOCO_TEST_MUST_FAIL(helpers, want_positive_numbers, "only positive ones") {
  const auto is_positive = [&t](int n) noexcept { RELOCO_CHECK_GT(n, 0, "only positive ones"); };
  is_positive(-1);
}
```

It passes only if a check fails **and this text is in what it prints**. What it prints is not shown then.

**Does a test see the mistake that it was written for?** Put a place for the mistake into the code. Without
`RELOCO_ENABLE_FAULT_INJECTION` it is just `false`:

```cpp
#include <reloco/fault_injection.hpp>

struct forgets_the_last {};

int sum(reloco::span<const int> numbers) noexcept {
  int all = 0;
  for (const int n : RELOCO_PLANTED(forgets_the_last) ? numbers.first(numbers.size() - 1) : numbers) {
    all += n;
  }
  return all;
}

RELOCO_TEST_NOTICES(sum, of_numbers, forgets_the_last) {    // or several, with commas between them
  constexpr reloco::array<int, 3> numbers{{1, 2, 3}};
  RELOCO_CHECK_EQ(sum(numbers), 6);
}
```

The test runs once as it is, and then once with each mistake, where it has to fail:

```
FAILED sum.of_numbers
  it does not notice forgets_the_last
```

It also fails if it never comes to the place. The mistake is there for the thread of the test only.

## How values are printed

Numbers, `bool`, characters, texts in quotes, `error` by its name, enums as numbers, pointers, pairs, and optionals,
results and ranges of these. Anything else is named by its size. Its bytes are never printed, as those between its
members have no value. For a type of your own:

```cpp
template <> struct reloco::test::show<point> {
  static void write(const output &out, const point &p) noexcept {
    out.text("x ");
    out.number(std::int64_t{p.x});
  }
};
```

Put it next to the type, so that each file prints it in the same way.

A library with a better way to print defines `RELOCO_TEST_PRINTER` as a type with
`template <typename T> static void print(const reloco::test::output &, const T &) noexcept`. The checks are templates of
it, so files with and without that library may be in one program. Derive it from `reloco::test::basic_printer`, and give
that what the printer does not know. What is inside of a range or an optional comes back to your printer:

```cpp
struct my_printer : reloco::test::basic_printer<my_printer> {
  template <typename T> static void print(const reloco::test::output &out, const T &value) noexcept {
    if constexpr (std::is_same_v<T, point>) {
      out.text("a point");
    } else {
      basic_printer<my_printer>::print(out, value);
    }
  }
};
#undef RELOCO_TEST_PRINTER
#define RELOCO_TEST_PRINTER my_printer
```

`reloco::test::run_program(line, options)` is the program of `RELOCO_TEST_MAIN()` with your own `run_options`: with
another output, to colour it for example, or with other defaults.

## Running them

```
my_tests                                        all
my_tests --list                                 only the names
my_tests --only "vector.*,list.*" --except "*.slow_*"
my_tests --only parse.a_number/3                one row of a table
my_tests --part 2/8                             the second of eight parts, to run them at the same time
my_tests --repeat 100 --shuffle --seed 42
my_tests --only store.is_old_or_new --fault 7   one round of a test with every fault; 7- for all from it on
my_tests --only toml.survives --round 44        one round of a test with damaged inputs or planted mistakes
my_tests --only sort.gives_an_order --seed 42   other random inputs, or those from a failure on
my_tests --only sort.gives_an_order --choices 1,0,1,199   one input of a random test, as a failure prints it
my_tests --update                               write the expected answers of the tests over folders again
my_tests --verbose                              the name of each, before it runs
my_tests --each-alone --limit 60                each in a process of its own, for a minute at most
my_tests --junit report.xml                     a report that CI systems read
my_tests --faults "my::*"                       then, which fault points failed in a test, and which never did
my_tests --need-faults "my::*"                  the same, and a failure if one never did
```

It returns 0 if all is well, 1 after a failure, and **2 if nothing ran**: a name that is spelled wrong does not look
like success. Two tests with the same name are a mistake, too.

If a `RELOCO_ASSERT` fails in a test, the program says in which one before it ends. For a crash of another kind,
`--verbose` shows the last one that began, and its round. With
`reloco_discover_tests` each test is a process, so the others still run.

`--each-alone` does this without CTest: a crash or an endless loop ends one test, and the others still run.

```
FAILED alone.crashes
  the signal 6 ended it
FAILED alone.never_ends
  it was ended after 60 seconds (--limit)
```

**Tests in a static library are lost**, because the linker leaves out objects that nobody asks for. Give the files to the
program, or use an object library.

## Without an operating system

```cpp
#include <reloco/test_runner.hpp>

extern "C" void kernel_main() {
  const auto put = [](reloco::string_view s) noexcept { uart.write(s); };
  reloco::test::run_options options(put, heap);
  power_off(reloco::test::run(options).exit_code());
}
```

The last line always has the same form, `reloco-test: 12 passed, 0 failed, 1 skipped`, so a script can read it. The
constructors of static objects have to run before, as they put the tests into the list. The list itself needs no
memory. A heap can be a block of memory:

```cpp
alignas(std::max_align_t) static std::byte memory[256 * 1024];
reloco::tlsf_allocator heap{reloco::tlsf_allocator_context()};
(void)heap.context()->add_pool(memory);
reloco::test::run_options options(put, heap.ref());
```

A kernel (`RELOCO_KERNEL`) has its own handler for a failed assertion, and for exceptions of the CPU. There,
`test::write_running_test(output)` writes `FAILED suite.name` and the round, so you see which test it was. The handler
has to end the run then.

What differs from a program on a computer:

- There are no options on a command line. Set them in `run_options`: `options.only = "list.*"`.
- `RELOCO_CHECK_STOPS` needs a process. It says `not checked in ...`, and the test goes on.
- The counters are as wide as an address, so a CPU without 64-bit atomics needs no library for them.
- The time in a report is 0, unless you have set `RELOCO_INSTANT_CLOCK_TAG` (`instant.hpp`).

## Beside another framework

Nothing here has to replace anything. A program of these tests can stand beside one with GoogleTest, in the same build.
`property.hpp`, on which the [random tests](#random-inputs) are built, works in those of another framework, too.
