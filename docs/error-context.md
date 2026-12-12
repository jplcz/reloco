# Error context (`error_context.hpp`)

## Why

`reloco::error` is only a code such as `out_of_range`. By the time it reaches the top of a call stack nobody knows
*which* step failed: reading the header? Parsing a length? Exceptions solve this with stack traces, but reloco targets
kernels and embedded systems where there are no exceptions and no heap to build a message in. `error_chain` is Rust's
`anyhow::Context`: each layer adds a short note on the way up, and the result still fits in a few machine words.

## How to use it

```cpp
reloco::chained_result<Header> read_header(Stream &s) {
  return reloco::with_context(parse_header(s), "reading header");   // result<Header> -> chained_result<Header>
}

reloco::chained_result<Config> load(Stream &s) {
  auto header = read_header(s);
  if (!header) {
    return reloco::with_context(std::move(header), "loading config"); // appends a second note
  }
  ...
}
```

- `with_context<Depth>(result<T>&&, note)` turns a plain `result<T>` into a `chained_result<T, Depth>` (default depth
  4). Success passes through untouched; an error becomes a chain holding the code and one note.
- `with_context(chained_result<T, D>&&, note)` appends another note to an existing chain.
- `chain.code()` is the original `error`; `static_cast<error>(chain)` converts back for APIs that only know `error`.
  A plain `error` converts implicitly into a chain with no notes, so `return reloco::unexpected(error::out_of_range);` works
  in a function returning `chained_result`.
- `chain.size()`, `chain.note(i)` (newest first) and `chain.truncated()` let you inspect it.
- `chain.write_to(sink)` prints `error invalid_argument: loading config: reading header` (code name, then outermost note, cause last). `sink` is the output type from [fmt.hpp](reference.md).

## Shorter spellings

- `parse().context("reading header")` is the member form of `with_context(parse(), "reading header")`; it consumes
  the result.
- `RELOCO_TRY_CTX("reading header", parse())` unwraps the value or returns the error with the note added (like
  `RELOCO_TRY`, GCC/Clang only), and `RELOCO_RETURN_IF_ERROR_CTX(note, expr)` is the statement form. The enclosing
  function must return a `chained_result`; its depth may differ from the callee's, in which case only the newest
  notes that fit are kept and `truncated()` is set (`error_chain<A>` converts explicitly to `error_chain<B>`).
- `error_name(code)` (see [reference](reference.md)) gives the code's identifier, which `write_to` prints.

## Rules to know

- **Notes must be string literals.** The chain stores the pointer, not a copy, so it never allocates. Passing a
  buffer that dies before the chain is a bug (the parameter is marked `RELOCO_STATIC_STR` for reloco-tidy).
- **Error paths must not fail.** When the chain is full, the *oldest* note is dropped and `truncated()` becomes true
  (printed as a trailing `: ...`), rather than returning a second error.
- The size is `Depth` pointers plus a code; pick a small `Depth` for hot paths.
