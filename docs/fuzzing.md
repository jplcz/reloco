<!--
SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>

SPDX-License-Identifier: BSD-2-Clause
-->

# Fuzzing

reloco parses untrusted bytes (compressed images, JSON and CBOR documents, base64, binary records) and its
containers promise that a failed operation changes nothing. `fuzz/` holds [libFuzzer](https://llvm.org/docs/LibFuzzer.html)
harnesses that check both claims on inputs a fuzzer generates, under AddressSanitizer and UndefinedBehaviorSanitizer.

## Harnesses

| Harness | Covers | Checks beyond "no crash" |
|---|---|---|
| `fuzz_inflate` | `inflate`, `zlib_decompress`, `gzip_decompress`, `gzip_uncompressed_size` | A successful decode needs exactly `produced` bytes of output; **differential against zlib** (same result, same bytes); zlib-compressed payloads (every level, strategy, window and container) decode back exactly |
| `fuzz_lz4` | LZ4 blocks, frames, legacy streams, compression | Exact output sizing; **differential against liblz4** for blocks; reloco's blocks and frames decode with liblz4 and liblz4's blocks with reloco |
| `fuzz_data_stream` | `json_reader`, `cbor_reader`, `json_writer`, `cbor_writer` | Decoded strings never exceed the input; reader errors are final; `skip()` leaves the container; the events read, written back and read again are the same |
| `fuzz_json_value`, `fuzz_json_value_float` | `json::parse`, `json::from_cbor`, `dump`, `to_cbor`, `try_clone` (without and with `RELOCO_ENABLE_FLOAT`) | Allocation failures injected at any point; nothing leaks; each conversion fails only in the ways it may; values read back equal |
| `fuzz_text_codecs` | base64, hex, UTF-8/UTF-16 transcoding | Strict base64 has one encoding per byte string; too-small buffers fail cleanly and stay untouched; valid text round-trips |
| `fuzz_byte_cursor` | `byte_reader`, LEB128 in `byte_writer` | Failed reads never move the cursor; successful ones move it by exactly what they read |
| `fuzz_maps` | `map`, `tree_map`, `btree_map` (B = 2 and default), `flat_map`, `sso_flat_map`, `flat_hash_map` | Compared with `std::map` after every operation, with injected allocation failures; no element leaked or destroyed twice |
| `fuzz_sequences` | `vector`, `sso_vector`, `inline_vector`, `vec_deque`, `sso_vec_deque`, `inline_vec_deque` | Compared with `std::deque` after every operation, with injected allocation failures; no element leaked or destroyed twice |

Each harness starts with control bytes that pick a mode, an output size or a container; the comment at the top of
each file describes its input layout. The zlib and liblz4 comparisons are compiled in when CMake finds the
libraries (`zlib1g-dev`, `liblz4-dev`).

## Running

```sh
CXX=clang++ scripts/run-fuzzers.sh                       # every harness, 60 s each, in parallel
CXX=clang++ scripts/run-fuzzers.sh build-fuzz 600 fuzz_lz4  # one harness for 10 minutes
```

The script configures `build-fuzz/` with `JPLCZ_RELOCO_BUILD_FUZZERS=ON`, builds the harnesses, and fuzzes each one
from a copy of its seed corpus in `build-fuzz/fuzz-work/<harness>/`. It exits non-zero and lists the crash files if
any harness fails. `JPLCZ_RELOCO_FUZZ_JOBS` limits how many run at once.

By hand:

```sh
cmake -B build-fuzz -G Ninja -DCMAKE_CXX_COMPILER=clang++ -DJPLCZ_RELOCO_BUILD_FUZZERS=ON
cmake --build build-fuzz --target jplcz_reloco_fuzzers
build-fuzz/fuzz/fuzz_data_stream -dict=fuzz/dict/json.dict corpus-dir/ fuzz/corpus/fuzz_data_stream/
```

### Without libFuzzer

With GCC, or with `-DJPLCZ_RELOCO_FUZZ_ENGINE=standalone`, each harness is linked with `fuzz/standalone_main.cpp`
instead. It fuzzes nothing; it runs the files and directories given on the command line, which is enough to replay
the corpus or reproduce a crash in a debugger:

```sh
build-fuzz/fuzz/fuzz_inflate path/to/crash-file
```

## Corpus and regressions

Either way, every harness is registered with CTest as `Fuzz.<harness>.corpus`, which replays
`fuzz/corpus/<harness>/`. **When a fuzzer finds a crash, fix it and copy the crash file into that directory** under a
descriptive name (`regress_<what>`): from then on, every CI run and every `ctest` checks it. The files named
`regress_*` there come from bugs and harness mistakes found while writing the harnesses.

## CI

`.github/workflows/fuzz.yml` builds the harnesses with Clang and fuzzes each one for a few minutes on every push and
pull request that touches `include/` or `fuzz/`, and longer on a weekly schedule. A failing run uploads the crash
files as an artifact.

## Writing a harness

- Define `extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)` and register it with
  `add_jplcz_reloco_fuzzer(<name> <source>)` in `fuzz/CMakeLists.txt`, add a seed directory under `fuzz/corpus/`,
  and list it in `scripts/run-fuzzers.sh`.
- Check invariants with `RELOCO_FUZZ_CHECK` (`fuzz/fuzz_common.hpp`), not `assert`: it stays on in release builds.
- Check what a function promises, not only that it does not crash: exact output sizes, errors limited to the
  documented ones, round trips, agreement with a reference implementation, and that a failed operation changes
  nothing. Accepting "any error" hides bugs: the allocator bug below was missed until each operation's allowed
  errors were narrowed.
- For containers, use `fuzz/fuzz_alloc.hpp`: `failing_allocator_tag` fails the next allocation on request and counts
  outstanding blocks, and `reloco_fuzz::tracked` counts live elements.

## What the harnesses found

Fixed while writing them, each with a unit test and a corpus file:

- `json_reader`/`cbor_reader`: an error was not final. After `{"a" "b"`, the next `next()` resumed after the key.
- Containers that grow by resizing their buffer (`vector` and `vec_deque` of relocatable elements, `string`,
  `sso_string`, `ring_buffer`, and `bucket_allocator` over its upstream) required the allocator's optional
  `reallocate`: on an allocator without it they could not grow past their first capacity.
- `sso_vector` and the containers built on it (`sso_flat_map`, `sso_flat_set`, ...): moving elements between the
  inline buffer and the heap destroyed them twice when they were not trivially relocatable.
- `vec_deque::clear()` did not compile for elements with a destructor.
- `json_reader` read `-0` as a negative `integer` event; it is now `unsigned_integer` 0.
- `lz4_decompress_block` accepted blocks whose last match is followed by fewer than five literals, which the
  format forbids and liblz4 rejects.
