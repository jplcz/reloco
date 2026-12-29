# Compression and checksums

| Header | What |
|---|---|
| `inflate.hpp` | DEFLATE decompression (RFC 1951), zlib (RFC 1950) and gzip (RFC 1952) containers |
| `deflate.hpp` | DEFLATE compression into the same containers |
| `lz4.hpp` | LZ4 block compression and decompression, LZ4 frame and legacy formats |
| `xz.hpp` | Decompression of .xz and .lzma files |
| `brotli.hpp` | Decompression of Brotli (RFC 7932) |
| `heatshrink.hpp` | The format of the heatshrink library, for devices with little memory |
| `adler32.hpp` | Adler-32, the zlib checksum |
| `xxhash.hpp` | `xxh32`, the LZ4 frame checksum (and `xxh64`) |
| `crc.hpp` | `crc32` (gzip) and other CRC presets |
| `base64.hpp`, `hex.hpp` | Text encodings of binary data |

All of them work between buffers the caller provides and never allocate.
Large working memory is a parameter, so it never lands on the stack.

## Inflate

```cpp
static reloco::inflate_workspace work; // about 3.3 KiB: static, a member, or allocated

auto size = reloco::gzip_uncompressed_size(image); // what a single-member gzip declares
// ... get an output buffer of *size bytes ...
auto r = reloco::gzip_decompress(image, buffer, work);
if (!r)
  return r.error();
use(buffer.first(r->produced));
```

- `inflate(in, out, work)` takes a raw DEFLATE stream.
- `zlib_decompress` checks the Adler-32. A preset dictionary is
  `error::unsupported_operation`.
- `gzip_decompress` decodes one member and checks the header CRC (when
  present), the CRC-32 and the length. Call it again on
  `in.subspan(r->consumed)` for concatenated members.
- The result's `consumed` counts the input bytes that belonged to the
  stream; `produced` counts the bytes written.
- Errors: corrupt or truncated input and checksum mismatches are
  `error::bad_message`; a too-small output is `error::capacity_exceeded`.

The whole output must fit in `out`. Back-references are copied straight
from it, which is what lets the decoder work without a 32 KiB window of its
own. The Huffman tables live in the workspace. The decoder itself uses
about 0.5 KiB of stack at its deepest. Codes up to 9 bits, which covers
nearly every symbol in practice, decode with one table lookup. It runs at
roughly 230 MB/s on x86-64 at `-O2`.

The tests check it against zlib at every level and strategy, with raw,
zlib and gzip framing, and on corrupted streams (the same verdict and
output as zlib).

## Deflate

```cpp
static reloco::deflate_workspace work; // about 164 KiB: static, a member, or allocated

// ... get an output buffer of reloco::deflate_bound(data.size()) bytes ...
auto size = reloco::gzip_compress(data, buffer, work, reloco::deflate_level::balanced);
```

- `deflate`, `zlib_compress` and `gzip_compress` write one whole stream. A buffer that turns out too small is
  `error::capacity_exceeded`; `deflate_bound` is always enough.
- `deflate_message` writes one message of a longer exchange, such as WebSocket's, without an end of the stream;
  `inflate_message` reads it.
- The levels are `fastest`, `balanced` (sizes within about 0.1% of zlib's level 6 in our tests) and `smallest`.
- `basic_deflate_workspace<Bits>` looks back 2^`Bits` bytes, from 9 to 15 (the default). 12 takes 24 KiB, 10 takes
  11 KiB, and compresses less.

The tests and a fuzzer read everything back with `inflate.hpp` and with zlib.

## XZ and Brotli

```cpp
static reloco::lzma_workspace work;                     // about 28 KiB
auto r = reloco::xz_decompress(file, buffer, work);     // xz_uncompressed_size(file) says how much buffer it needs

static reloco::array<std::uint16_t, 32 * 1024> room;    // for the codes
auto b = reloco::brotli_decompress(body, buffer, room); // the format does not say how large it gets
```

- Both only decompress, and the whole output must fit in the buffer.
- `xz_decompress` checks CRC-32, CRC-64 and SHA-256, and knows the filters for machine code. `lzma_decompress` reads the
  old format, without a checksum.
- Brotli brings 120 KiB of words along, which every decoder has to know. It has no checksum.

The tests compare them with `xz` and `brotli` for every level, filter and window, and a fuzzer with liblzma and
libbrotli.

## LZ4

```cpp
static reloco::lz4_compress_state state; // 16 KiB hash table

reloco::vector<std::byte> packed; // sized with lz4_compress_frame_bound(data.size())
auto n = reloco::lz4_compress_frame(data, packed_span, state);
auto back = reloco::lz4_decompress_frame(packed_span.first(*n), restored);
```

- **Blocks.** `lz4_decompress_block` checks every bound, so untrusted input
  is safe. `lz4_compress_block` is the greedy "fast" compressor, compatible
  with any LZ4 decoder and as compact as `LZ4_compress_default`. Size the
  output with `lz4_compress_bound`.
- **Frames.** `lz4_decompress_frame` reads one frame:
  - linked or independent blocks;
  - block and content checksums (XXH32);
  - the content size;
  - all four block sizes.

  A skippable frame is consumed, with nothing produced. The legacy format
  (`lz4 -l`, which Linux uses for compressed kernels and initramfs) is
  decoded too. It has no end mark, so decoding stops at the end of the
  input or at the first word that cannot be a block size, such as the
  uncompressed size Linux appends; that word is left unconsumed.
  Dictionaries are `error::unsupported_operation`.
  `lz4_compress_frame` writes independent blocks. By default it includes a
  content checksum and the content size (`lz4_frame_options`), and it
  stores a block uncompressed when compressing would not make it smaller.

Decoding runs at roughly 2 GB/s, and compressing at roughly 340 MB/s. The
tests compare blocks and frames with liblz4 in both directions.

## Interop tests

`tests/test_codecs.cpp` and `tests/test_deflate.cpp` use published vectors and streams made with zlib
and liblz4. When CMake finds the libraries, the
`jplcz_reloco_codec_interop_tests` target compares against them live.

## Shared builds

The codec bodies are `RELOCO_API` functions in `base64.ipp`,
`deflate.ipp`, `inflate.ipp` and `lz4.ipp`. Header-only builds inline them. A
`RELOCO_SHARED` build emits them once, through `reloco_compile.hpp`.
