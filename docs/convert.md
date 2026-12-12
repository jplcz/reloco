# Fallible conversions (`convert.hpp`)

## Why

A C++ conversion such as `static_cast<std::uint8_t>(300)` silently truncates.
In kernel and embedded code that kind of silent corruption is exactly what
reloco tries to prevent. reloco already had checked conversions, but each
had its own name (`checked_cast`, `boxed_slice::try_from_vector`), so generic
code could not request "convert this, or tell me it failed".

`try_from` is Rust's `TryFrom`/`TryInto` for reloco: one spelling, always
returns `result<To>`, never truncates, never throws.

## How to use it

```cpp
#include <reloco/convert.hpp>

auto a = reloco::try_from<std::uint8_t>(200); // ok, value 200
auto b = reloco::try_from<std::uint8_t>(300); // error::integer_overflow
auto c = reloco::try_into<unsigned>(-1);      // error::integer_overflow

// Any vector flavour into a boxed_slice (may fail to allocate):
auto slice = reloco::try_from<reloco::boxed_slice<int>>(std::move(vec));
```

Built in:

| From | To | Result |
|---|---|---|
| any non-`bool` integer | any non-`bool` integer | range-checked, `error::integer_overflow` if it does not fit |
| `From` implicitly and nothrow convertible to `To` | `To` | always succeeds |
| any reloco vector of `T` (rvalue) | `boxed_slice<T>` | `try_from_vector`, `error::allocation_failed` on failure |

More conversions are in `<reloco/conversions.hpp>` (a separate header, so code that only needs the mechanism does
not include every container):

| From | To | Result |
|---|---|---|
| `span<T>` / `span<const T>` | `array<T, N>` | copies; `error::invalid_argument` if the length is not N |
| any reloco vector of `T` (rvalue) | `array<T, N>` | moves the elements; `error::invalid_argument` if the length is not N |
| `array<T, N>`, `span<T>` | `vector`, `inline_vector`, `sso_vector` | copies; the container's allocation or capacity error |
| `string_view` | `string`, `inline_string`, `sso_string` | copies; the string's allocation or capacity error |
| integer | `non_zero<T>` | `error::integer_overflow`, or `error::invalid_argument` for 0 |
| `non_zero<T>` | integer | range-checked |
| integer | `wrapping<T>`, `saturating<T>`, `checked<T>` | `error::integer_overflow` if it does not fit `T` |
| `optional<T>` | `T` | `error::container_empty` if empty |
| `weak_ptr<T>`, `weak_rc<T>` | `shared_ptr<T>`, `rc<T>` | `error::pointer_expired` if the object is gone |

## Why you cannot convert to a view

`try_from<To>` works on a temporary copy of the source and returns by value. A view (`span`, `string_view`,
`value_ptr`, a raw pointer, ...) of that source would point at storage that may already be gone, so the
conversion would look fine and dangle later. `try_from` therefore refuses any `To` for which
`reloco::is_borrowing_v<To>` is true, at compile time. Make a view with the explicit view-creating functions
(`span` constructors, `subspan`, ...), which are lifetime-annotated. Specialize `reloco::is_borrowing<T>` for
your own view types.

Implicit conversions are only treated as infallible when they cannot lose information: an enum or class with
`operator int` converting to a narrower integer needs an explicit `try_from_traits`.

## Adding your own conversion

Specialize `try_from_traits<To, From>` (`From` is the decayed source type)
with a static `convert` that returns `result<To>`:

```cpp
template <> struct reloco::try_from_traits<kelvin, celsius> {
  static result<kelvin> convert(celsius &&c) noexcept {
    if (c.degrees < -273)
      return reloco::unexpected(error::out_of_range);
    return kelvin{c.degrees + 273};
  }
};
```

`reloco::try_convertible<To, From>` is a `constexpr bool` telling you whether
a conversion exists, usable in `static_assert` and `if constexpr`.

## Infallible conversions: `from`, `into` and `default_value` (`from.hpp`)

### Why

`try_from` returns a `result`, which is the right answer when a conversion can lose information. When it
cannot (an 8-bit integer always fits in 32 bits), a `result` is noise. `from<To>(x)` says "this cannot fail" and the
compiler checks the claim: it does not compile unless every value of the source is representable in the target.
It is Rust's `From`/`Into` pair.

### How to use it

```cpp
#include <reloco/from.hpp>

std::uint32_t wide = reloco::from<std::uint32_t>(std::uint8_t{200});            // fits, always
auto w = reloco::into<reloco::wrapping<std::uint16_t>>(std::uint8_t{7});        // into a numeric wrapper
// reloco::from<std::uint8_t>(300);   // does not compile: narrowing needs try_from
```

Built in: lossless integer widening (including unsigned to a strictly wider signed type), integer to and from
`wrapping`, `saturating`, `checked` and `non_zero`, and any implicit nothrow C++ conversion that cannot narrow.
Like `try_from`, the target can never be a non-owning type (`is_borrowing_v`), so a view cannot be left pointing at
a temporary.

To add your own, specialize `from_traits<To, From>` with `static To convert(From &&) noexcept`.

`default_value<T>()` is Rust's `Default::default()`: it value-initializes `T` (zero for numbers). Specialize
`default_traits<T>` with `static T make() noexcept` when the default of your type is not the all-zero state.

## Borrowing as a view: `as_span`, `as_mut_span`, `as_bytes`, `as_str` (`as_ref.hpp`)

### Why

A function that only reads a sequence should accept a `span` so it works with a `vector`, an `inline_vector`, an
`array` or a `string` alike. `as_span(v)` creates that borrow with a name, and deduces the element type. It is
Rust's `AsRef`/`AsMut`. Converting a container to a view with `try_from` is refused (see above); these named
functions are the sanctioned, visible way to borrow.

### How to use it

```cpp
#include <reloco/as_ref.hpp>

reloco::vector<int> v = ...;
auto ro = reloco::as_span(v);       // span<const int>
auto rw = reloco::as_mut_span(v);   // span<int>; needs a non-const container
auto raw = reloco::as_bytes(v);     // span<const std::byte>
auto text = reloco::as_str(name);   // string_view over a container of char
```

They accept only named objects (lvalues). `as_span(make_vector())` does not compile, because the view would dangle
when the temporary dies at the end of the statement. The parameters are also `lifetimebound`, so clang warns when
a view outlives its container.

## Reading values from text: `from_str` (`from_str.hpp`)

### Why

`string_view::try_parse<Int>()` reads integers. Generic code, such as a configuration loader or a command-line
parser, needs one spelling that also works for `bool` and for the program's own types. `from_str<T>(text)` is that
spelling (Rust's `FromStr` / `str::parse`), and `from_str_traits<T>` is where a type teaches the library how to
read itself.

### How to use it

```cpp
#include <reloco/from_str.hpp>

auto port = reloco::from_str<std::uint16_t>("8080");   // result<std::uint16_t>
auto on = reloco::from_str<bool>("true");
auto bad = reloco::from_str<std::uint8_t>("300");      // error::out_of_range

template <> struct reloco::from_str_traits<mode> {     // your own type
  static reloco::result<mode> parse(reloco::string_view text) noexcept;
};
```

Built in: plain integers (decimal, optional `+`, or `-` for signed types) and `bool` (`true` or `false`). There is
no floating-point support, because the library never uses floating point. Bad syntax gives `invalid_argument`; a
value that does not fit gives `out_of_range`. As with `from`, the target can never be a view.
