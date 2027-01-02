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
| `reloco/test_runner.hpp` | `test::run(options)`, for a target without a command line |
| `reloco/test_main.hpp` | `RELOCO_TEST_MAIN()`, for a program with one |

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

A test that returns a `result<void>` can use the macros for errors, and an error that it returns is a failure:

```cpp
RELOCO_TEST_RESULT(toml, reads_a_table) {
  RELOCO_ASSIGN_OR_RETURN(const auto doc, reloco::toml::parse(text, t.allocator()));
  RELOCO_CHECK_EQ(doc.size(), 3);
  return {};
}
```

`t.skip("needs a network"); return;` ends a test that cannot run here.

## Memory

`t.allocator()` takes memory from the allocator of the runner and counts it. What is not freed when the test ends is a
failure:

```
FAILED cache.forgets_old_entries
  not freed: 2 blocks with 96 bytes
```

`t.memory()` has the numbers while the test runs: `t.memory().blocks`, `.live`, `.peak`, `.allocations`.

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
it, so files with and without that library may be in one program.

## Running them

```
my_tests                                        all
my_tests --list                                 only the names
my_tests --only "vector.*,list.*" --except "*.slow_*"
my_tests --part 2/8                             the second of eight parts, to run them at the same time
my_tests --repeat 100 --shuffle --seed 42
my_tests --verbose                              the name of each, before it runs
```

It returns 0 if all is well, 1 after a failure, and **2 if nothing ran**: a name that is spelled wrong does not look
like success. Two tests with the same name are a mistake, too.

If a `RELOCO_ASSERT` fails in a test, the program says in which one before it ends. For a crash of another kind,
`--verbose` shows the last one that began. With `reloco_discover_tests` each test is a process, so the others still run.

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
memory.

## Beside another framework

Nothing here has to replace anything. A program of these tests can stand beside one with GoogleTest, in the same build.
For random inputs, `property.hpp` works in these tests, and so does `fault_injection.hpp` for races.
