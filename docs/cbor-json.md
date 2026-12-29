# CBOR and JSON

| Header | What |
|---|---|
| `data_event.hpp` | The event model the readers return, and the output sinks the writers use |
| `cbor.hpp` | Streaming CBOR (RFC 8949): `cbor_writer`, `cbor_reader` |
| `msgpack.hpp` | Streaming MessagePack: `msgpack_writer`, `msgpack_reader` |
| `json_stream.hpp` | Streaming JSON text (RFC 8259): `json_writer`, `json_reader` |
| `json.hpp` | `json`: a whole document as a value, in the style of nlohmann::json |
| `json_serialize.hpp` | Converting your own types to and from all of the above (included by `json.hpp`) |

There are two levels:

- **Streaming:** writers send bytes to a sink as you call them; readers
  return one event at a time from a buffer. Neither allocates.
- **The `json` value:** parse or decode a document into memory, look things
  up, change it, and write it back out as JSON text or CBOR. It allocates
  through an `allocator_ref`, and every allocation can fail.

Neither level recurses, so nesting in the data costs no stack. (Converting
your own types, below, follows the nesting of the types, which is fixed at
compile time.) The readers and writers
keep one bit per open container (four bytes per level for the CBOR
reader), up to `data_max_depth` (64) levels.

## Writing

The two writers take the same calls, so the same code can produce either
format. Every call returns the writer, so calls chain, or use `<<`:

```cpp
reloco::array<std::byte, 256> storage{};
reloco::buffer_sink sink(storage.as_span());

reloco::json_writer w(sink);              // or reloco::cbor_writer w(sink);
w.begin_object().key("pid").value(42).key("args").begin_array();
w << "init" << "--single";
w.end_array().end_object();
if (auto r = w.finish(); !r)
  return r;                               // the first error, or an unclosed container
use(sink.written());                      // {"pid":42,"args":["init","--single"]}
```

The first error sticks: later calls do nothing, and `finish()` reports it.
The errors are:

- `error::capacity_exceeded`: the sink is full, or nesting is deeper than
  `data_max_depth`.
- `error::invalid_state`: a call in the wrong place, such as a value where
  a key belongs, ending the wrong container, a second top-level JSON
  value, or finishing early.
- `error::invalid_argument`: a string that is not valid UTF-8, or malformed
  number text.

Sinks:

- `buffer_sink` fills a fixed buffer.
- `string_sink` appends to a `reloco::string`.
- Any callable `result<void>(span<const std::byte>)` works, through
  `data_sink` (a `function_ref`).

### CBOR specifics

- **Preferred serialization:** integers and lengths use their shortest
  form. Floats use the shortest of half, single and double that holds the
  value exactly: 1.5 is `f9 3e00`, 100000.0 is `fa 47c35000`, 1.1 needs
  all 8 bytes.
- **Containers:** `begin_array(n)` and `begin_object(n)` write definite
  lengths; you must then write exactly `n` items, or `n` key/value pairs.
  `begin_array()` and `begin_object()` write indefinite lengths, closed
  with a break.
- **Other items:** `tag(n)` tags the next item; there are also `bytes`,
  `undefined` and `simple`.
- **Sequences:** several top-level items make a CBOR sequence (RFC 8742).

### MessagePack specifics

- `begin_array(count)` and `begin_object(count)` need the number of items, and exactly that many must follow.
- `extension(type, bytes)` writes bytes with a meaning, and `timestamp(t)` a time. The reader gives an extension as the
  event `tag`, whose `as_int64()` is the type, and then `bytes`; `msgpack_timestamp` reads a time from them.
- `write_msgpack`, `read_msgpack`, `json::write(w)` and `json::read_from(r)` do what those of CBOR do.

### JSON specifics

- **Layout:** commas and colons are added for you. With an indent,
  `json_writer w(sink, 2)` puts one item per line, as `dump(2)` does in
  nlohmann::json.
- **Keys:** inside an object, a string where a key belongs is the key, so a
  CBOR map's events can be replayed into a JSON writer.
- **Escaping:** strings escape `"`, `\` and control characters.
- **CBOR-only items** follow RFC 8949 section 6.1:
  - byte strings become unpadded base64url strings;
  - undefined becomes `null`;
  - tags are dropped;
  - another simple value is `error::unsupported_operation`.

## Reading

```cpp
reloco::json_reader r(R"({"iface":"eth0","mtu":1500,"up":true})");
for (auto e = r.next(); e && e->kind != reloco::data_kind::end; e = r.next()) {
  switch (e->kind) {
  case reloco::data_kind::text:            // keys and string values
    break;
  case reloco::data_kind::unsigned_integer: // e->as_uint64()
    break;
  default:
    break;
  }
}
```

A `cbor_reader` over bytes returns the same events, including end events
for definite-length containers. `skip()` reads through the end of the
innermost open container. A reader error is final.

**Strings.** A string event's `raw` points into the input. When
`e.encoded` is set (JSON escapes, or CBOR indefinite-length chunks), copy
the string out with the reader's `decode_string(e, out)`; its decoded
length is `e.value`.

**JSON is strict RFC 8259.** These are all `error::bad_message`:

- comments, trailing commas, leading zeros, single quotes, `NaN`;
- invalid UTF-8, a bad escape, or a lone surrogate;
- anything but whitespace after the value.

**JSON numbers.** Integers that fit 64 bits are `integer` (negative) or
`unsigned_integer` events. Any other number is a `number_text` event
carrying its text.

**CBOR.** Well-formedness is checked as reading goes:

- truncation and reserved encodings;
- invalid UTF-8 in text strings;
- a break where none may be;
- counts the rest of the input cannot hold.

Reading stops after one top-level item; `consumed()` says where, for
reading a CBOR sequence. Negative integers below `INT64_MIN` are
`error::out_of_range`.

## The `json` value

```cpp
auto doc = reloco::json::parse(text);            // or json::from_cbor(bytes)
if (!doc)
  return doc.error();
const reloco::json &cfg = *doc;

auto mtu = cfg["mtu"].get<std::uint32_t>();      // result<std::uint32_t>
auto addr = cfg["addrs"][0].get<reloco::string_view>();
bool up = cfg.value("up", false);                // with a fallback

reloco::json reply = reloco::json::object();
if (!reply.try_set("ok", true) || !reply.try_set("iface", "eth0"))
  return reloco::error::allocation_failed;
auto list = reply.try_set("addrs", reloco::json::array());
if (!list || !list->try_push_back("10.0.0.1"))
  return reloco::error::allocation_failed;

auto text_out = reply.dump();                    // result<reloco::string>
auto cbor_out = reply.to_cbor();                 // result<reloco::vector<std::byte>>
```

How it differs from nlohmann::json:

| nlohmann::json | reloco::json |
|---|---|
| `j["k"] = v` inserts | `j.try_set("k", v)` returns `result<json &>` |
| `j.push_back(v)` | `j.try_push_back(v)` |
| `j.at("k")` throws | `j.try_at("k")`: `error::not_found`, or `error::invalid_argument` if not an object |
| `j["k"]` on a const value is undefined behaviour when missing | returns a `json_cref` view; reading a missing one is `error::not_found` |
| `j.get<int>()` throws | `result<int>`: `error::invalid_argument` for the wrong type, `error::out_of_range` if it does not fit |
| copyable | move-only; `try_clone()` |
| `std::map`-ordered objects | insertion order; a lookup finds the last entry with that key |
| `j.dump()` returns `std::string` | `result<reloco::string>`, or `dump(span<char>)` |
| recursive | iterative: no stack growth with depth |

**Types.** null, boolean, `number_integer` (`int64_t`), `number_unsigned`
(`uint64_t`), `number_float`, `text` (a string: `is_string()`), binary (CBOR byte
strings), array and object.

- Parsing gives non-negative integers `number_unsigned` and negative ones
  `number_integer`. `get<T>` converts between them with a range check, and
  equality treats `json(1) == json(1U)`.
- Integers wider than 64 bits in JSON text are read as floats, as in
  nlohmann::json.

**Lookups** walk the entries, so they take linear time. This is a document
model for configuration, messages and boot data, not an index.

**Changing.** `try_set` on a null value makes it an object, and
`try_push_back` on a null value makes it an array. `erase(key)`,
`erase(index)` and `clear()` remove entries. Moving a child over its own
parent works: `j = std::move(*j.try_at("list"))`.

**Iterating.** `for (json &v : j)` visits an array's or object's values.
`for (auto e : j.items())` gives `e.key()` and `e.value()`.

**Equality.**

- Objects compare entry by entry, in order.
- Integers compare by value across signedness.
- Floats follow IEEE 754: `-0 == 0`, and NaN is unequal to everything.

**CBOR conversion.**

- Maps need text keys; others are `error::unsupported_operation`.
- Tags are an error unless `json_cbor_tags::ignore` is passed.
- Undefined reads as null.
- Floats are kept as `double` bits, so they are written back exactly at
  their shortest width.

**Memory and stack.**

- **Allocation:** one block per value's entry list, one per entry (holding
  its key), and one per string or binary value. Failure is
  `error::allocation_failed`, and nothing leaks.
- **One allocator per document:** a value stored with `try_set`,
  `try_push_back` or `try_append` takes the document's allocator. If it
  owns memory from another allocator, it is copied into the document's.
  Assigning to an entry keeps the entry's allocator unless the new value
  brings memory of its own.
- **No hidden default:** null, booleans and numbers (`json(nullptr)`,
  `json(5)`) need no memory and carry no allocator, so they never touch
  `default_allocator()`. Only `json()`, and the factories when you leave
  out their allocator argument, use it. `dump(alloc)` and `to_cbor(alloc)`
  put their output in a chosen allocator.
- **Depth:** destroying, cloning, comparing and writing walk the tree with
  parent links, so a value nested hundreds of thousands of levels deep
  costs no stack. The readers and writers still stop at `data_max_depth`.
- **Stack use** (GCC, -O2): `json::from_cbor` about 0.85 KiB, of which
  256 bytes are the reader's count stack; `json::parse` about 0.55 KiB;
  everything else under 0.4 KiB.

## Your own types

`json_serialize.hpp` converts structs, enums and containers to and from a
`json` value, JSON text or CBOR, in the style of nlohmann::json's
`to_json`/`from_json`. Describe a type once:

```cpp
enum class level { debug, info, warn };
RELOCO_JSON_ENUM(level, debug, info, warn)     // written as "debug", ...

struct addr {
  reloco::inline_string<40> ip;
  std::uint8_t prefix = 0;
};
RELOCO_JSON_FIELDS(addr, ip, prefix)

struct iface {
  reloco::string name;
  std::uint32_t mtu = 1500;
  reloco::optional<bool> up;                   // null, or absent, when empty
  level log = level::info;
  reloco::vector<addr> addrs;
};
RELOCO_JSON_FIELDS_WITH_DEFAULTS(iface, name, mtu, up, log, addrs)
```

### Describing a type

| Macro | Where | A missing key |
|---|---|---|
| `RELOCO_JSON_FIELDS(T, a, b...)` | namespace of `T`; public members | `error::not_found` |
| `RELOCO_JSON_FIELDS_WITH_DEFAULTS(T, ...)` | namespace of `T` | keeps the member's value |
| `RELOCO_JSON_FIELDS_INTRUSIVE(T, ...)` | inside `T`; any members | `error::not_found` |
| `RELOCO_JSON_FIELDS_INTRUSIVE_WITH_DEFAULTS(T, ...)` | inside `T` | keeps the member's value |
| `RELOCO_JSON_ENUM(E, a, b...)` | namespace of `E` | - |

- **Fields** are written in the listed order, under the member's name, up
  to 64 per type.
- **`optional` members** become empty when their key is missing, under
  every macro.
- **Unknown keys** are skipped.
- **Enums** are written as the listed names. An enum value with no listed
  name is `error::invalid_argument`. Enums without the macro are written as
  their underlying integer.

For full control, write the nlohmann-style hooks next to the type, where
argument-dependent lookup finds them:

```cpp
reloco::result<void> to_json(reloco::json &out, const point &p) noexcept;
reloco::result<void> from_json(const reloco::json &j, point &p) noexcept;
```

`from_json` may take a third parameter, `reloco::allocator_ref`, to
receive the read's allocator (see [Allocators](#allocators)).

For a type whose namespace you cannot add to, specialize
`reloco::json_adapter<T>` with the same functions as `static` members
(like nlohmann's `adl_serializer`). An adapter wins over hooks, and hooks
win over macros.

### Built-in types

| Type | JSON | CBOR |
|---|---|---|
| `bool`, integers (not `char`) | number, range-checked when read | integer |
| `fixed_point<Rep, F>` | number, exact both ways | float |
| `float`, `double` | number (needs `RELOCO_ENABLE_FLOAT`) | float |
| strings: `reloco::string`, `inline_string<N>`, ... | string | text string |
| `string_view` | string; reading views the source | text string |
| `optional<T>` | `null` when empty | null |
| sequences: `vector<T>`, `inline_vector<T, N>`, ... | array | array |
| `array<T, N>` | array of exactly N | array |
| `span<const T>` | array (written only) | array |
| maps with string keys: `flat_map`, `btree_map`, ... | object | map |
| `std::byte` sequences and arrays | base64url string | byte string |
| `json` | as is | as is |

A string is anything with `view()`, `try_append`, `try_resize` and
`clear()`. A sequence is anything with `try_push_back`, `clear()`, `size()`
and iteration. A map is anything with `key_type`, `mapped_type`,
`try_insert(key, value)` and `clear()` whose key is a string.

### Converting

```cpp
// Through a json value.
auto j = reloco::json::try_from(eth0);         // result<json>
auto back = j->get<iface>();                    // result<iface>
iface into;
auto ok = j->get_to(into);                      // fills `into` in place
doc.try_set("eth0", eth0);                      // any convertible type
list.try_push_back(level::warn);

// Straight between the type and text or bytes, without a json value.
reloco::string text;
auto w = reloco::write_json(eth0, text);        // or write_json(v, span<char>)
auto n = reloco::write_cbor(eth0, buf.as_span()); // result<std::size_t>
auto r = reloco::read_json(R"({"name":"eth0"})", into);
auto c = reloco::read_cbor(bytes, into);

// Inside a larger document, with a writer or reader you drive yourself.
w.key("iface");
reloco::write_data(w, eth0);
reloco::read_data(reader, into);
```

Reading fills the value in place: members start from their current
(normally default) values, and containers are cleared first.

`read_json` takes one document (only whitespace may follow), and
`read_cbor` one item (trailing bytes are `error::bad_message`).
`read_data` reads the reader's next value and leaves it just after.

### Allocators

**Writing** to a `json` value (`try_from(v, alloc)`, `try_set`,
`try_push_back`) allocates everything from that value's allocator.

**Reading** takes an allocator, and everything the read allocates in
*your* value comes from it. It need
not be the document's allocator: a document can be parsed into a fast
work buffer while the result goes to the heap.

```cpp
// work: e.g. an arena; heap: where results live
auto doc = reloco::json::parse(text, work);                // the document
auto cfg = doc->get<config>(heap);                         // the result
auto ok  = doc->get_to(existing, heap);
auto tmp = doc->get<config>();                             // the document's allocator (work)
auto r   = reloco::read_json(text, existing, heap);        // no document
auto d   = reloco::read_json(text, existing);              // default_allocator()
```

Without an allocator argument, `get<T>()` and `get_to(v)` use the
document's allocator, and `read_json`, `read_cbor` and `read_data` use
`default_allocator()`. A result taken from a document in a short-lived
arena then lives in that arena too; name another allocator if it must
outlive the document.

- Strings and containers being refilled move to the allocator first
  (their old contents are replaced anyway).
- New elements, map keys and values, and the value of an emptied
  `optional` are made with it, by `T::try_allocate(alloc)`, the protocol
  reloco's strings and containers follow.
- A `json` member is read with it.
- A struct created during the read uses its `try_allocate(alloc)` when it
  has one, else its default constructor.
- A `from_json` hook may take it as a third parameter.

Streaming a type that has only `to_json`/`from_json` hooks goes through a
temporary `json`. When reading, the temporary uses the read's allocator;
when writing, the `work` argument of `write_data`, `write_json` and
`write_cbor` (also `default_allocator()` unless given).

### Where it failed

Pass a `data_path` to `read_json`, `read_cbor`, `read_data`, `get<T>` or
`get_to` to find out where a failure happened, as a JSON Pointer
(RFC 6901):

```cpp
reloco::data_path where;
if (auto r = reloco::read_json(text, eth0, where); !r)
  log("%.*s: %s", int(where.view().size()), where.view().data(),
      reloco::error_name(r.error()));          // "/addrs/1/prefix: out_of_range"
```

The path is built only on failure, in a fixed 128-byte buffer. If it does
not fit, the outermost segments are dropped and `truncated()` is set.

| Error | Meaning |
|---|---|
| `invalid_argument` | Wrong JSON type, unknown enum name, or the wrong length for an `array<T, N>` |
| `out_of_range` | An integer too large for the member, or a negative one for an unsigned member |
| `not_found` | A required key is missing |
| the container's own | e.g. `capacity_exceeded` (`inline_vector`) or `out_of_bounds` (`inline_string`) when full |
| `allocation_failed` | An allocation failed |
| `unsupported_operation` | An escaped string read into a `string_view`, or a non-text CBOR map key |

### Without allocation

The streaming functions allocate nothing themselves. With fixed-capacity
members (`inline_string`, `inline_vector`, `array`), a whole configuration
reads straight from a buffer into a struct, which suits a kernel or a boot
loader:

```cpp
struct boot_config {
  reloco::inline_string<32> root;
  reloco::inline_vector<reloco::inline_string<16>, 4> consoles;
  reloco::array<std::byte, 4> cookie{};        // "3q2-7w" in JSON
  std::uint64_t mem = 0;
};
RELOCO_JSON_FIELDS(boot_config, root, consoles, cookie, mem)

boot_config cfg;
auto r = reloco::read_json(cmdline_json, cfg); // allocates nothing
```

### Fixed point

`fixed_point<Rep, F>` (`fixed_point.hpp`) is the way to read and write
fractional numbers without floating point. Its conversions use integer
arithmetic only, so they work without `RELOCO_ENABLE_FLOAT` and on targets
with no FPU.

```cpp
struct sensor {
  reloco::fixed_point<std::int32_t, 16> gain;    // Q16.16
  reloco::fixed_point<std::uint32_t, 11> load;   // Q21.11
};
RELOCO_JSON_FIELDS(sensor, gain, load)

sensor s;
auto r = reloco::read_json(R"({"gain":0.1,"load":1.5})", s); // gain.raw() == 6554
```

- **Reading** JSON text is correctly rounded to the nearest value, half
  away from zero, however many digits it has. Integers are exact.
  Exponents work (`2.5e-3`). A value outside the type's range is
  `error::out_of_range`.
- **Writing** JSON gives the shortest decimal that reads back to the same
  value, always with a fraction (`0.1`, not `0.100006103515625`; `1.0`,
  not `1`).
- **CBOR** carries a fixed-point value as a float. It is exact when the
  value has at most 53 significant bits (every `Rep` up to 32 bits), and
  otherwise rounded to nearest. CBOR floats read into `fixed_point` are
  rounded like text.
- **A `json` value** holds a fixed-point value as float bits, the way it
  keeps CBOR floats, and `dump()` writes them even without
  `RELOCO_ENABLE_FLOAT` (see [Floating point](#floating-point)). It writes
  the shortest decimal for the *double*, so q16's 0.1 dumps as
  `0.100006103515625` while `write_json` writes `0.1`; both read back to
  the same value. Without `RELOCO_ENABLE_FLOAT`, `json::parse` still
  rejects non-integer numbers, so read fixed-point fields from text with
  `read_json`, not through a `json` value.
- `Rep` must be a native integer of at most 64 bits.

### Limits and costs

- **Depth:** containers nested deeper than `data_max_depth` (64) levels are
  `error::capacity_exceeded`.
- **Stack** (GCC, -O2): about 0.4 KiB per struct level when reading, plus
  the reader (`cbor_reader` keeps 256 bytes of counts). Escaped keys share
  one 64-byte buffer for the whole read, and a key longer than that never
  matches a field.
- **Speed:** a key is matched by comparing it with each field name in turn,
  which suits the handful of fields a struct has.
- **Floats** read from JSON text go through a 64-byte buffer for `strtod`;
  longer number text is `error::capacity_exceeded`.

## TOML

`<reloco/toml.hpp>` reads TOML 1.1 configuration files into the same types, and writes them:

```cpp
struct settings {
  reloco::string name;
  std::uint16_t port = 80;
};
RELOCO_JSON_FIELDS_WITH_DEFAULTS(settings, name, port)

settings s;
auto ok = reloco::read_toml("name = 'web'\nport = 8080\n", s);
auto j = reloco::parse_toml(text);                                  // or a json value

reloco::toml_location where;                                        // or with the place of an error
auto doc = reloco::toml_document::parse(text, alloc, where);        // where.line, where.column
```

Dates and times are strings, as written. A key defined twice is `error::already_exists`; any other mistake in the text is
`error::bad_message`. Fractions need `RELOCO_ENABLE_FLOAT`, or a `fixed_point` field.

`write_toml(s, out)` writes a type or a `json` object as TOML 1.0: simple values first, then `[tables]` and `[[arrays of
tables]]`. TOML has no null: such members are left out, and one in an array is `error::unsupported_operation`. Comments of
a file that was read are not kept.

## YAML

`<reloco/yaml.hpp>` reads YAML 1.2 files into the same types:

```cpp
settings s;
auto ok = reloco::read_yaml("name: web\nport: 8080\n", s);
auto j = reloco::parse_yaml(text);                                  // or a json value

for (reloco::string_view rest = text; !rest.empty();) {             // several documents in one file
  auto doc = reloco::yaml_document::parse(rest, alloc, where);      // where.line, where.column of an error
  if (!doc) return ...;
  use(doc->to_json(alloc));
  rest = doc->rest();
}
```

Mappings, sequences, all kinds of strings, anchors and aliases are there. `yes`, `no` and dates are strings, as YAML 1.2
says. Rare parts are `error::unsupported_operation`: keys that are not plain or quoted strings, `<<` merge keys, pairs in
a `[sequence]`, and tags other than those such as `!!str`. A small file whose aliases would make it huge is
`error::capacity_exceeded`.

## Floating point

Floating point is off by default, so code built without an FPU
(`-mgeneral-regs-only`, `-msoft-float`) can use all of this. For
fractional values in your own types, use `fixed_point` (see
[Fixed point](#fixed-point)). Without floating point:

- CBOR floats still work: readers widen half and single floats to `double`
  bits with integer arithmetic, the `json` value stores the bits, and
  `cbor_writer::float_bits` narrows them back.
- A JSON number that is not a 64-bit integer is
  `error::unsupported_operation` in `json::parse`. The stream reader still
  returns its text.
- Writing a float as JSON (`json_writer::float_bits`, or dumping a value
  that holds one) uses integer arithmetic (`fixed_int<128, false>`): the
  shortest digits that read back to the same `double`, in plain decimal
  (`0.0009765625`, never `9.765625e-4`). That works for 2^-70 <= |x| <=
  2^64 and zero, a range that holds every `fixed_point` value; other
  magnitudes are `error::unsupported_operation`. NaN and infinities are
  `null`, as with floating point. It costs about 200 to 370 bytes of
  stack, depending on the target.

Define `RELOCO_ENABLE_FLOAT` to turn it on. It must be the same in every
translation unit of the program, and it adds:

- `float` and `double` members in your own types;
- `json(double)`, `get<double>()`, `cbor_writer::floating`,
  `json_writer::floating` and `value(double)`;
- parsing JSON numbers with `strtod`;
- writing floats with `snprintf`, in the fewest digits (15 to 17) that
  read back to the same `double`. Floats always have a `.` or an exponent
  (`2.0`, `1e+300`), and NaN and infinities are written as `null`.

Both conversions use the C library, so they follow its locale: keep the C
locale's `.` decimal point. They are inline in the headers, never compiled
into the shared library, so each program chooses for itself.
