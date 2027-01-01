<!--
SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>

SPDX-License-Identifier: BSD-2-Clause
-->

# Fuzzing

reloco parses untrusted bytes (compressed images, JSON, CBOR and TOML documents, network messages, base64, binary records) and its
containers promise that a failed operation changes nothing. `fuzz/` holds [libFuzzer](https://llvm.org/docs/LibFuzzer.html)
harnesses that check both claims on inputs a fuzzer generates, under AddressSanitizer and UndefinedBehaviorSanitizer.

## Harnesses

| Harness | Covers | Checks beyond "no crash" |
|---|---|---|
| `fuzz_inflate` | `inflate`, `zlib_decompress`, `gzip_decompress`, `gzip_uncompressed_size` | A successful decode needs exactly `produced` bytes of output; **differential against zlib** (same result, same bytes); zlib-compressed payloads (every level, strategy, window and container) decode back exactly |
| `fuzz_deflate` | `deflate`, `zlib_compress`, `gzip_compress` | `deflate_bound` is enough; `inflate.hpp` **and zlib** read the same bytes back; less room is `capacity_exceeded` |
| `fuzz_lz4` | LZ4 blocks, frames, legacy streams, compression | Exact output sizing; **differential against liblz4** for blocks; reloco's blocks and frames decode with liblz4 and liblz4's blocks with reloco |
| `fuzz_data_stream` | `json_reader`, `cbor_reader`, `msgpack_reader`, and the writers | Decoded strings never exceed the input; reader errors are final; `skip()` leaves the container; the events read, written back and read again are the same |
| `fuzz_json_value`, `fuzz_json_value_float` | `json::parse`, `json::from_cbor`, `dump`, `to_cbor`, `try_clone` (without and with `RELOCO_ENABLE_FLOAT`) | Allocation failures injected at any point; nothing leaks; each conversion fails only in the ways it may; values read back equal |
| `fuzz_toml` | `toml_document`, `parse_toml`, `read_toml` | Only documented errors, at a place inside the text; no key twice; written back as TOML the document reads the same; allocation failures injected |
| `fuzz_net_address` | `ipv4_address`, `ipv6_address`, `socket_address` | Text round-trips; **differential against `inet_pton` and `inet_ntop`** |
| `fuzz_url` | `url_view`, `resolve_url`, percent escapes, `civil_time` | The parts put together are the URL; what resolves is a URL, and is stable when resolved again; escapes and dates round-trip |
| `fuzz_path` | `path_view`, `path_buf` | Against a model that splits at `/`: components from both ends, parents, names, extensions, prefixes, joining, normalizing |
| `fuzz_framing` | the formats of `io/buffered.hpp` (lines, delimiters, length prefixes), `append_frame` | However the stream is cut, the messages and the final error are those of a model that sees it whole |
| `fuzz_http` | `http.hpp`: heads, body framing, `body_decoder`, `head_writer`, `chunk_header` | However the stream is cut, the messages and the final error are the same; a parsed head is written and parsed back; a body sent in chunks is read back |
| `fuzz_cobs` | `cobs.hpp` | What is encoded has no zeros and is decoded to the same; however a noisy line is cut, the packets are the same, and a good one after the noise is found |
| `fuzz_flash_store` | `flash_store.hpp` | Against a `std::map`, with the power going at any step; no unit is programmed twice between erases; opens and works with anything in the memory |
| `fuzz_error_codes` | `reed_solomon.hpp`, `bch.hpp`, `secded.hpp`, `erasure_code.hpp` | Damage within the limits is undone; beyond them the result is an error with the data as it was, or a codeword; lost blocks come back |
| `fuzz_serial_link` | `serial_link.hpp` | Two ends over a line that loses, damages and invents bytes: packets come once and in order, and all of them once the line is good |
| `fuzz_dns` | `net/dns.hpp` | Any message is read within its bounds and in finite time; queries are accepted as the questions of their answers; any settings text gives usable settings |
| `fuzz_mqtt` | `mqtt.hpp` | However the stream is cut, the events and the final error are the same; answers and packets of ours are well formed; `topic_matches` against a model |
| `fuzz_coap` | `coap.hpp` | What reads as a message is written again from its parts and reads the same |
| `fuzz_fieldbus` | `modbus.hpp`, `isotp.hpp`, `uds.hpp` | A device answers everything and touches only what it allowed; frames in pieces read as whole ones; an ISO-TP message arrives whatever the flow control; an answer of UDS is one to its request |
| `fuzz_protobuf` | `protobuf.hpp` | What was read is written in `proto_size` bytes and reads as the same again; only documented errors |
| `fuzz_zstd` | `zstd.hpp` | At once and in steps, with and without a dictionary, the same bytes or an error both times; nothing outside of the output |
| `fuzz_zstd_compress` | `zstd_compress.hpp` | What is written is read back, with a dictionary too, and never more than `zstd_bound`; a smaller output is an error or enough |
| `fuzz_x509` | `der.hpp`, `x509.hpp` | What a certificate gives lies in its bytes; names and keys read again on their own; an ECDSA signature has one form in DER |
| `fuzz_big_uint` | `big_uint.hpp` | A quotient times the divisor, plus the rest, is the number again; text and bytes read again; `montgomery` gives what long division does |
| `fuzz_cose` | `cbor_item.hpp`, `cose.hpp`, `cwt.hpp` | What they give lies in the input; an item has the size that `cbor.hpp` finds; claims come back after writing; a message is opened, and a changed one is not |
| `fuzz_suit` | `suit.hpp` | Any signed manifest comes to an end within a bounded number of commands; nothing is done for a device before it was asked who it is; what an unsigned one gives is refused |
| `fuzz_time_zone` | `time_zone.hpp` | Any bytes as a rule or a TZif file: offsets hold until the next change, each moment is found again from what clocks show, and schedules of `cron.hpp` go on |
| `fuzz_decimal` | `decimal.hpp` | Any numbers: texts are read back, sums and products are undone, quotients are off by less than a unit and to the right side, and shares make up the whole |
| `fuzz_cron` | `cron.hpp` | The next time matches the schedule, and none before it does; timers with a clock that is set at random |
| `fuzz_image_files` | `ihex.hpp`, `srecord.hpp`, `uf2.hpp` | A file gives the same however it is cut; what is written is read as the same bytes at the same places |
| `fuzz_interval_map` | `interval_map.hpp`, `prefix_table.hpp` | Both hold what a table of all keys holds, in as few entries as can be |
| `fuzz_text_diff` | `text_diff.hpp` | a patch makes one text of the other in both directions, with no more changes than needed |
| `fuzz_lsm_store` | `lsm_store.hpp` | the same as `std::map`, also after a loss of power at any step; damage is found and breaks nothing |
| `fuzz_crdt` | `crdt.hpp`, `crdt_text.hpp` | three devices that heard of each other have the same map and text; a damaged message changes nothing if it is refused |
| `fuzz_text_map` | `text_map.hpp` | the same keys, values and ranges as `std::map`, whatever is added and removed |
| `fuzz_text_search` | `text_search.hpp`, `suffix_array.hpp` | all find the same as a search that tries every place |
| `fuzz_http3` | `http3.hpp`, `qpack.hpp` | whatever comes on any stream, events have the right order and belong to open requests or allowed pushes, and headers are the same after a round trip |
| `fuzz_quic` | `quic.hpp` | a client and a server over a bad network, and a third one who has all keys: what is read is what was written, all arrives in the end, and a server does not send too much to a stranger |
| `fuzz_quic_packet` | `quic_packet.hpp` | what a head refers to is inside the datagram; numbers are the same after a round trip |
| `fuzz_tpm2` | `tpm2.hpp` | a TPM that answers anything: commands have their right size, and no secret comes from an answer without its proof |
| `fuzz_lwm2m` | `lwm2m.hpp` | an answer fits and is a CoAP message; only a bootstrap server reaches the Security object; values are set only if all of the message could be |
| `fuzz_compressed_set` | `compressed_set.hpp` | Sets of others are read whole or refused; two sets that change and are joined hold what a bit for each number says |
| `fuzz_mdns` | `net/mdns.hpp` | A responder, a browser and a query get any messages: what they send can be read, and they do not send without end |
| `fuzz_merkle_tree` | `merkle_tree.hpp` | With changes in the image or the tree, each read gives the original or `security_violation` |
| `fuzz_database` | `database.hpp` | After a loss of power the state is that after some transaction, not older than the last durable one; damaged pages with correct CRCs give only errors or wrong values |
| `fuzz_flash_log` | `flash_log.hpp` | After a loss of power at any step the newest records are there, in order; no unit is programmed twice between erases |
| `fuzz_flash_files` | `flash_files.hpp` | After a loss of power at any step the files are those of a model, but that the last operation may or may not have happened; removing a file always works |
| `fuzz_heatshrink` | `heatshrink.hpp` | What was compressed comes back; anything can be unpacked without harm, the same in any pieces |
| `fuzz_patterns` | `glob.hpp`, `regex.hpp` | A glob matches what a plain table says; any expression compiles or is refused, and `find`, `contains` and `matches` agree |
| `fuzz_dtls` | `io/dtls.hpp` | The table of connections stays within its limits whatever clients send, and nothing keeps the reactor running once all waits are cancelled |
| `fuzz_noise` | `noise.hpp` | Two that are left alone agree; a changed, cut or replaced message is refused, at the latest one message later |
| `fuzz_http_parts` | `http_multipart.hpp`, `http_cookies.hpp`, `http_auth.hpp`, `net/proxy.hpp` | Forms and proxies read the same whole and in pieces; written cookies read the same; an answer to any login challenge is right |
| `fuzz_jwt` | `jwt.hpp`, `jwk.hpp` | Claims written again read the same; a token is taken with its key and with no other |
| `fuzz_vehicle` | `lin.hpp`, `doip.hpp` | Responses that a LIN node takes have the right checksum; what either end of a DoIP connection sends is one message |
| `fuzz_nmea` | `nmea.hpp` | Sentences written again are the same; positions are on the globe |
| `fuzz_text_tables` | `csv.hpp`, `ini.hpp` | Rows written again with quotes read the same; `ini_find` agrees with going through all entries |
| `fuzz_identifiers` | `uuid.hpp`, `trace_context.hpp`, `net/ip_network.hpp`, `packed_header.hpp`, `bit_stream.hpp` | What was parsed is the same when it is written and parsed again; networks contain their parts and do not overlap the next |
| `fuzz_json_pointer` | `json_pointer.hpp` | A patch that fails changes nothing; what it made is JSON; a merge patch made twice is the same as once |
| `fuzz_semver` | `semver.hpp` | What was parsed is the text again; versions have one order; requirements agree with it |
| `fuzz_sse` | `sse.hpp` | The events are the same in any pieces, and after writing and reading them again |
| `fuzz_dfu` | `dfu.hpp` | Whatever the host asks for, the target gets a download in order and without gaps, and `finish` once |
| `fuzz_canbus` | `j1939.hpp`, `canopen.hpp` | Any frames do no harm; what is sent arrives, and if a frame is lost, both ends come to an end |
| `fuzz_password` | `password.hpp` | A stored password from anywhere is refused, or takes no more work than the limits allow |
| `fuzz_delta` | `delta.hpp` | A patch never writes more than the size that it names; the patch between two versions gives the second one, in any pieces, also from the middle on |
| `fuzz_sntp` | `sntp.hpp` | Only documented errors; the time is off by at most half of the way there and back; the clock goes on from it exactly |
| `fuzz_http2` | `http2.hpp`, `hpack.hpp` | whatever comes ends in events or one error that stays, headers are whole, and no stream that may go on is forgotten |
| `fuzz_raft` | `raft.hpp` | whatever other members send, a node keeps what was agreed on, votes once in a term, and only asks its log for what is there |
| `fuzz_sftp` | `sftp.hpp` | whatever a server sends, each request reads its answer or an error from it, and nothing outside of it |
| `fuzz_ssh_client` | `ssh_client.hpp` | whatever a server sends ends in events or one error that stays; nobody gets the login before the server's key was looked at |
| `fuzz_dbus` | `dbus.hpp` | what is read can be written again, and that is read as the same; a client takes the bytes in any pieces |
| `fuzz_snmp` | `snmp.hpp` | whoever has no password sets nothing; an answer fits into its room and is a sequence of its size |
| `fuzz_ptp` | `ptp.hpp` | what is read is written the same way; a port sends only a few messages at a time and then waits; the servo stays within its limits |
| `fuzz_cddl` | `cddl.hpp` | both ways to ask have the same answer; `any` allows all that is CBOR; where something is wrong there is something |
| `fuzz_xml` | `xml.hpp`, `xml_document.hpp` | reader and tree take the same documents; what the writer writes of the pieces is read as the same |
| `fuzz_ble` | `ble.hpp`, `ble_gatt.hpp`, `ble_host.hpp` | a host keeps to the controller's room and has one command at a time, whatever it is told; the application is asked only for connections that it knows, and for protected values only if the connection is encrypted |
| `fuzz_ble_pairing` | `ble_security.hpp` | Two devices pair with somebody between them: they have the same key or none, and it always ends |
| `fuzz_json_schema` | `json_schema.hpp` | both ways to ask have the same answer; where something is wrong there is something in the document |
| `fuzz_unicode` | `unicode_*.hpp` | nothing of a text is lost, and what the headers promise of its parts holds |
| `fuzz_webauthn` | `webauthn.hpp` | What a credential gives lies in the attestation object; nobody is logged in without a key |
| `fuzz_pki` | `pem.hpp`, `x509_request.hpp`, `x509_revocation.hpp`, `ocsp.hpp` | What a message gives lies in its bytes, and its lists end; PEM that was read is written and read as the same |
| `fuzz_ssh` | `ssh.hpp` | Whatever a client sends, before the keys and after them, ends in events or an error that stays; nobody is in without being allowed |
| `fuzz_lms` | `lms.hpp` | Any key and signature end in an answer, the same for a message in pieces |
| `fuzz_cms` | `cms.hpp`, `der::writer` | What a message gives lies in its bytes; a value read as DER is written as the same bytes |
| `fuzz_yaml` | `yaml_document`, `parse_yaml` | Parsing ends; all documents of a text take it up; what comes out is JSON, which as YAML reads the same |
| `fuzz_unpack` | `xz.hpp`, `brotli.hpp` | Nothing is written outside of the output; with liblzma and libbrotli, both come to the same |
| `fuzz_archives` | `tar.hpp`, `cpio.hpp`, `zip.hpp` | Reading ends and stays in the archive; what is written is read back the same |
| `fuzz_bpf` | `bpf.hpp` | Any program is refused or ends, writes only what it may, and gives the same twice |
| `fuzz_lorawan` | `lorawan.hpp` | A device and a network that says anything: no counter or nonce is used twice, also after a loss of power, and it sends only where and as long as it may |
| `fuzz_flatbuffers` | `flatbuffers.hpp` | Nothing outside a message is read, whatever it has; what was written is read back |
| `fuzz_nearest` | `nearest.hpp` | What is found is there, was not removed and comes in order; the index is sound after each vector, and a damaged one is refused or does no harm |
| `fuzz_wasm_wasi` | `wasm_wasi.hpp` | Whatever a program asks for, it gets an answer that WASI has, or waits; nothing outside its memory and its files is used |
| `fuzz_wasm` | `wasm.hpp` | Any module is refused or runs within its memory, words and steps; in pieces, or moved between two instances, it does the same as at once; a forged state is refused or as good as any other |
| `fuzz_jpeg` | `jpeg.hpp` | A file gives a picture of the size that it declares, or an error, whatever is in the workspace; what is written is read back |
| `fuzz_audio` | `audio.hpp`, `wav.hpp`, `flac.hpp` | A file gives sound or an error; formats and ADPCM come back as they were; the size of the parts makes no difference to a resampler |
| `fuzz_pictures` | `png.hpp`, `qoi.hpp`, `pixel_convert.hpp`, `indexed_picture.hpp`, `yuv.hpp` | A file gives a picture of the size that it declares, or an error; all formats agree; what is written is read back; a palette search with memory finds the same as one without |
| `fuzz_smtp` | `mail.hpp`, `smtp.hpp` | Whatever a server says, each command is one line; a message arrives as it was; no text adds a line to a message |
| `fuzz_stun` | `net/stun.hpp` | What is parsed can be read without leaving it; what is written is read back, and only its own password signs it |
| `fuzz_websocket` | `websocket.hpp`: `message_reader` (also with compression), `parse_frame_header`, `frame_prefix`, `apply_mask`, close data | However the stream is cut, the messages and the final error are the same; text is UTF-8 and nothing exceeds the storage; a fragmented message is read back |
| `fuzz_text_codecs` | base64, hex, UTF-8/UTF-16 transcoding | Strict base64 has one encoding per byte string; too-small buffers fail cleanly and stay untouched; valid text round-trips |
| `fuzz_byte_cursor` | `byte_reader`, LEB128 in `byte_writer` | Failed reads never move the cursor; successful ones move it by exactly what they read |
| `fuzz_maps` | `map`, `tree_map`, `btree_map` (B = 2 and default), `flat_map`, `sso_flat_map`, `inline_flat_map`, `flat_hash_map` | Compared with `std::map` after every operation, with injected allocation failures; no element leaked or destroyed twice |
| `fuzz_sequences` | `vector`, `sso_vector`, `inline_vector`, `outline_vector`, `vec_deque`, `sso_vec_deque`, `inline_vec_deque`, `outline_vec_deque` | Compared with `std::deque` after every operation, with injected allocation failures; no element leaked or destroyed twice |
| `fuzz_json_serialize`, `fuzz_json_serialize_float` | `read_json`/`read_cbor` into `RELOCO_JSON_FIELDS` structs (heap containers, fixed-capacity members, `fixed_point`, enums, `optional`, maps, a `json` member; floats in the second), `write_json`, `write_cbor`, `json::get_to` | Allocation failures injected; a failed read leaves a writable value and a valid `data_path`; values survive CBOR exactly, JSON text is a fixed point (except where documented lossy: non-finite floats); the `json::parse` + `get_to` path gives what the streaming path gives |
| `fuzz_checksums` | every `crc` preset (bitwise and table), `adler32`, `xxh32`/`xxh64`, `siphash13`/`siphash24` | Hashing in fuzzer-chosen pieces, byte by byte and with `write_u32` gives the one-shot value; `resume` continues a prefix; **differential against zlib** (`crc32`, `adler32`), **libxxhash** and the SipHash paper's reference algorithm |
| `fuzz_allocators` | `tlsf_allocator` (fixed pool and growing), `pool_allocator`, `bucket_allocator`, `arena_allocator`, `stack_allocator`, `malloc_allocator`, `heap_allocator`, `deferred_allocator` (unbound, then bound) | Random allocate/free/reallocate/expand-in-place with alignments up to 256 and upstream failures: blocks are as large and aligned as asked, never overlap, keep their contents; reallocate keeps the prefix; nothing is left with the upstream; TLSF coalesces its pool back after everything is freed |
| `fuzz_numbers` | `try_parse`/`from_str`/`try_consume_int` in every radix, `int_ops` (checked, wrapping, saturating, overflowing; `checked_cast`, `try_from`, the wrapper types), `detail::wide_int`, `fixed_point` | Parsing against a model of the grammar (overflow reported before trailing junk); arithmetic **differential against the compiler's overflow builtins and `__int128`**; `wide_int<64/128>` against native integers, `wide_int<256>` by identities and exact products; `fixed_point::sqrt` exact (floor of the true root), `mul`/`div` against a wider `fixed_point` |
| `fuzz_strings` | `string_view` searches, comparisons, trimming, splitting, UTF-8 counting, case conversions; `string`, `sso_string`, `inline_string` edits | Views against `std::string_view`; 24 editing operations against `std::string`, with arguments that alias the string itself and injected allocation failures: a failed edit changes nothing |
| `fuzz_sets` | `set`, `tree_set`, `btree_set` (B = 2 and default), `flat_set`, `inline_flat_set`, `sso_flat_set`, `flat_hash_set` | Compared with `std::set` after every operation (insert, erase, find, bounds, first/last, pop, retain, take), with injected allocation failures; no element leaked or destroyed twice |
| `fuzz_collections` | `binary_heap`, `lru_cache`, `slot_map`, `sparse_set`, `inline_sparse_set`, `bloom_filter`, `string_interner` | Each against a model: heap order and `into_sorted_vec`; LRU eviction and promotion order; stale `slot_map` keys stay stale and keys are never reused; sparse-set dense order and erase results; no Bloom false negatives, also after merging; interned symbols are dense and resolve back |
| `fuzz_intrusive` | `intrusive_rbtree`, `intrusive_splay_tree`, `intrusive_hash_table` | Against `std::map`, plus the structure read from the hooks after every operation: parent links, key order, the red-black rules (black root, no red-red, equal black height), hash chains' `pprev` links and bucket placement across `rehash` |
| `fuzz_lists` | `list`, `slist`, `tailq`, `stailq`, `circular_list` | Two lists against `std::vector` models, with injected allocation failures and optionally different allocators: inserts, pops, erase, append, prepend, every splice overload (and its `invalid_argument`/`out_of_bounds` cases), reverse, retain, clone |
| `fuzz_time` | `token_bucket`, `timer_queue` | Bucket against an exact 128-bit model with parameters over the whole 64-bit range; `time_until` is tight (enough tokens after the wait, too few a nanosecond earlier), exact past 2^64 ns, `max()` past what a `duration` holds; timers wake exactly the due sleepers, once |
| `fuzz_reactor` | `io::basic_reactor` on `manual_platform`: watches (level, edge, oneshot), one-shot and periodic timers, completions, `poll`, `run_until`, `stop` | Programs of arm/rearm/cancel/destroy, source changes, timer starts, posts and clock moves, with callbacks that cancel, rearm, restart, post or destroy any object (their own included) or stop the reactor. Every callback is checked against a model: only live, armed objects run, with events they were told of, never before a deadline, at most once per `poll`; periodic timers do not drift; `cancel`/`post` report what the model expects; after two quiet polls nothing due is left, every armed watch with events has run, and the work count is exact |
| `fuzz_secure` | `secure_vector` | Against `std::vector` with injected allocation failures; every element a shrink vacates is zeroed, and every block the vector gives back to its allocator is all zeros |
| `fuzz_shared` | `shared_ptr`/`weak_ptr` (separate, combined and adopted control blocks), `rc`/`weak_rc` | Copy, move, swap, reset, downgrade, `lock`/`upgrade`, and for `rc` `try_get_mut`, `try_make_mut`, `try_unwrap`, against a reference-count model: strong and weak counts, `is_unique`, `expired`, which object each pointer reaches, and exactly the model's objects alive |
| `fuzz_owners` | `unique_ptr`, `unique_polymorphic_ptr`, `intrusive_ptr`, `boxed_slice`, `any`, `function`, `cow`, `inplace_function`, `optional` | Each against a model with injected allocation failures: inline and heap payloads for `any`/`function`, destruction through a base pointer, `intrusive_from_this` and use counts, a borrowed `cow` source never changed, captures relocated intact by `inplace_function` moves and swaps, `optional` moves emptying their source; no value leaked or destroyed twice, nothing left allocated |
| `fuzz_bytes` | `bytes_mut`, `bytes` (directly on the counting allocator, and over a `malloc_allocator` so growth expands in place, reallocates or copies) | Against byte-vector models: pushes, slices and integers in both byte orders, freezing, slicing and splitting views of one shared buffer (in and out of range), copies and moves; a failed operation changes nothing, a moved-from view is empty, later writes never reach frozen bytes |
| `fuzz_rings` | `ring_buffer`, `inline_ring_buffer`, `outline_ring_buffer`, `sso_ring_buffer`, of bytes and of 32-bit elements | Against `std::deque`: both ends, overwriting pushes, bulk and overwriting writes, `read`, `peek`, `consume`, `truncate`, `unwrite`, `try_reserve`, `try_resize`, `make_contiguous`, read and write slices with `commit`, `find`, `ring_buffer_ref`, object reads and writes, and `align_write_head` against the padding computed from the storage addresses; rings with no storage yet included |
| `fuzz_mpmc` | `mpmc_queue` (inline, outline, heap), under simulated concurrency | See *Simulated concurrency* below. Up to five threads interleaved at the queue's fault points; positions are claimed and published in order, a pop gets exactly the value pushed at its position, failures happen exactly when a cell is still held, nothing lost, duplicated or leaked |
| `fuzz_spsc` | `spsc_ring_buffer` (inline, outline, heap), under a simulated second thread | The consumer runs inside producer operations and the producer inside consumer ones; values arrive in order, failures only when space or data was missing at the start, data a read transaction holds is never overwritten before it is released, `try_peek_object` at offsets up to `SIZE_MAX` |
| `fuzz_c_lists` | `c_list`, `c_slist`, `c_stailq`, `c_tailq` | Two lists over one node pool, every insertion, removal, range and whole-list splice overload and move, with arguments that meet the preconditions; the links read back give the model's order, every `prev` points at the slot that points to its node, `front`/`back` agree |

Each harness starts with control bytes that pick a mode, an output size or a container; the comment at the top of
each file describes its input layout. The zlib, liblz4 and libxxhash comparisons are compiled in when CMake finds
the libraries (`zlib1g-dev`, `liblz4-dev`, `libxxhash-dev`).

## Simulated concurrency

`fuzz_mpmc` and `fuzz_spsc` test lock-free structures in a single thread through their fault points (see
[fault injection](fault-injection.md)): `mpmc_queue` and `spsc_ring_buffer` mark the places where a thread could be
preempted (after reading the other side's index or claiming a cell, before publishing or releasing it). The harness
defines `RELOCO_ENABLE_FAULT_INJECTION` and arms a hook on each; the hook takes a byte of input and runs nothing, or
an operation of another simulated thread, which reaches fault points of its own. One input is thus one interleaving,
replayed exactly, and ASan sees every element's lifetime. The model is kept in terms of positions (which push claimed
which cell, which pop released it), so results are checked exactly even in the middle of other operations.

Without `RELOCO_ENABLE_FAULT_INJECTION` the fault points compile to nothing. To check that a harness of this kind
would notice a broken algorithm, temporarily break the code (release a cell before reading it, report one free slot
too many) and replay the seeds: they must fail.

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

## Coverage

```sh
CXX=clang++ scripts/fuzz-coverage.sh                    # the seed corpora
JPLCZ_RELOCO_FUZZ_CORPORA=build-fuzz/fuzz-work CXX=clang++ scripts/fuzz-coverage.sh   # plus what a run found
```

The script builds the harnesses with Clang's source-based coverage (standalone engine, no sanitizers) in
`build-fuzz-coverage/`, replays the corpora, and writes `coverage/summary.txt` (lines, regions and branches per file
of `include/reloco`) and an HTML report, `coverage/html/index.html`. Uncovered branches in a parser show where seeds
or harness modes are missing; a header the summary leaves out entirely has no harness. It uses the `llvm-profdata`
and `llvm-cov` matching `CXX` (`clang++-22` uses `llvm-cov-22`).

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
- Check a `result` with `RELOCO_FUZZ_CHECK_OK(expr)`: it names the error when it fails.
- For containers, use `fuzz/fuzz_alloc.hpp`: `failing_allocator_tag` fails the next allocation on request (or every
  allocation after a budget runs out) and counts outstanding blocks, and `reloco_fuzz::tracked` counts live elements.
- Add the harness to `scripts/fuzz-coverage.sh` too.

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
- `write_json`, `write_cbor` and `json::try_from` of a struct with an empty byte-sequence member (`vector<std::byte>`,
  `inline_vector<std::byte, N>`), and reading an empty byte string into one, called `data()` on the empty container,
  which asserts.
- `wrapping_mul` of 16-bit types multiplied after promotion to `int`, which overflows (undefined behaviour) for
  `0xFFFF * 0xFFFF`.
- `string`/`sso_string`/`inline_string`: `try_center` left the string half padded when it ran out of room;
  `try_replace_range` with a longer replacement failed on a fixed-capacity string that had room for the result;
  `string::try_assign("")` left the buffer unterminated; `try_insert` doubled the capacity on every call, even with
  room to spare.
- `token_bucket::time_until`: waits longer than 2^64 nanoseconds (about 584 years) wrapped around to short ones, a
  wait beyond `duration::max()` came back as a finite one, and a refill of nearly 2^64 tokens per period rounded
  the number of periods down to zero. `refill` had the same rounding wrap and filled the bucket a period early.
- `io::basic_reactor::poll`: a callback that cancelled or destroyed an object pulled readiness noticed during the
  pass (a level-triggered watch's re-check, a re-posted completion) into the same pass, so one object could run twice
  in one `poll`, against its documented promise.
- `malloc_allocator`: an `expand_in_place` (or `realloc`'s in-place attempt) that failed after absorbing a free
  neighbor left the block grown with the neighbor's stale footer inside it; freeing the next block coalesced into
  memory still in use, and a later allocation overlapped a live block.
- `bytes`: a moved-from `bytes` kept its pointer and length while giving up the buffer, so reading it after the new
  owner let go was a use after free. It is now empty.
- `ring_buffer` (and the SSO ring) with no storage yet: `consume`, `align_write_head` and the back-inserter
  `push_back` divided by the zero capacity; `push_back` then wrote through the null storage pointer.
- `ring_buffer::align_write_head`: padding that ran past the end of the storage wrapped the write position to an
  index that was not aligned.
- `spsc_ring_buffer::try_peek_object`: `offset + size` wrapped around for a huge offset, passed the bounds check,
  and the copy read far outside the ring. `try_write` of nothing into a full ring, and `read` into an empty span,
  passed null pointers to `memcpy`.
