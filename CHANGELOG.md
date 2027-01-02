# Changelog

## Unreleased

### Added

- `time_zone.hpp`: what the clocks of a place show, by a rule (`CET-1CEST,M3.5.0,M10.5.0/3`) or a file of the time zone
  database, and when they are set. `cron_schedule` and `cron_timer` can follow one.
- `civil_time::to_rfc3339(offset_minutes)`.
- `network_sim.hpp`, `io/network_sim.hpp`: a network for tests that delays, loses, doubles, damages and cuts, the same
  for the same seed, with sockets and streams for code on a reactor.
- `decimal.hpp`: numbers of up to 38 digits for money and measurements, exact or rounded in the way that you say.
- `spake2plus.hpp`: pairs two devices by a short code (SPAKE2+, RFC 9383, and as Matter has it), by a crypto library of
  your choice.
- `wasm_wasi.hpp`: runs ordinary programs that were compiled for WASI, with the output, input, files and time that you
  give them.
- `nearest.hpp`: finds the vectors that are most like one among very many, as models for faces, sounds or words give
  them, with integers only, also from flash.
- `flatbuffers.hpp`: reads FlatBuffers where they are, without unpacking them, and writes them.
- `lorawan.hpp`: a device in a LoRaWAN 1.0.4 network, class A or C, for nine regions; also `lorawan_region.hpp` and
  `lorawan_frame.hpp`.
- `test.hpp`, `test_runner.hpp`, `test_main.hpp`: unit tests, also for targets without an operating system, and
  `reloco_discover_tests()` for CMake (docs/testing.md).
- `test_cases.hpp`: tests for each row of a table, for each type, and with fixtures.
- `test_faults.hpp`: repeats a test with another step that fails each time, for memory, simulated devices and the new
  fault point `RELOCO_FAULT_FAIL`.
- `fault_points.hpp`: tests can let the calls of the system in reloco fail: files, sockets, memory maps, threads,
  processes, the reactor. `--faults` lists the fault points that no test has let fail, and `--need-faults` makes that a
  failure.
- `test_negative.hpp`, `test_files.hpp`: inputs that have to be refused, each with its error; a good input with every
  kind of damage; folders of files with their expected answers; tests that have to fail, and `RELOCO_PLANTED` for a
  mistake that a test has to notice.
- `test_random.hpp`: tests with many random inputs, or steps in a random order, also with faults in them. The smallest
  input that fails is printed. A fuzzer can give the inputs, too.
- `posix::command::create` and `child::wait_with_output` take an allocator.
- `test_process.hpp`: `RELOCO_CHECK_STOPS` for what has to fail an assertion; `--each-alone` runs each test in a process
  of its own. Also on Windows.
- `test_junit.hpp`: `--junit report.xml` for CI systems.
- `test_compile.hpp`, `reloco_test_must_not_compile()` for CMake: code that the compiler has to refuse, or `reloco-tidy`
  to report.

### Fixed

- `bit_ops.hpp`: `count_ones` in a kernel (`RELOCO_KERNEL`) calls no library of the compiler. That of GCC for AArch64
  uses a floating-point register, which ends a kernel that has them off.
- `measured_allocator.hpp` needs no 64-bit atomics, which many CPUs with 32 bits do not have.
- `quic.hpp`: three ways in which a connection could hang until the idle timeout: a damaged or made-up first packet kept
  the real client out; a server hello was lost while the window was full; the server changed keys while its last word of
  the handshake was lost.

## v0.17.0

### Added

- `linearizable.hpp`: whether what several threads got from a container could come from one call after the other.
- `measured_allocator.hpp`: counts what a part of a program takes from an allocator, and can limit it.
- `zstd.hpp`, `zstd_compress.hpp`: dictionaries, for many small messages.
- `text_map.hpp`: an ordered map for text keys, with completion and the longest key that a text begins with.
- `crdt.hpp`, `crdt_text.hpp`: a counter, a map and a text that several devices change, also offline, and that are the
  same on all once they have heard from each other.
- `text_map::erase_if`.
- `lsm_store.hpp`, `lsm_file.hpp`: keys and values in flash memory or a file, made for many writes (a log-structured
  merge tree), that survive a loss of power.
- `unicode_graphemes.hpp`: characters as people see them (grapheme clusters), and the columns of text on a terminal.
- `unicode_lines.hpp`: where lines of text may end, in all scripts, and text cut into lines that fit.
- `unicode_normalize.hpp`: the normalization forms of Unicode (NFC, NFD, NFKC, NFKD).
- `unicode_bidi.hpp`: the order in which text is shown that has Hebrew or Arabic in it (UAX #9).
- `json_schema.hpp`: whether a JSON or CBOR document is as a JSON Schema has it (draft 2020-12), and what is wrong where.
- `cddl.hpp`: whether CBOR is as a CDDL specification has it (RFC 8610), and what is wrong where.
- `key_exchange.hpp`: ECDH with P-256 and P-384 (`ecdh_p256`, `ecdh_p384`), by a crypto library of your choice.
- `cmac.hpp`: AES-CMAC (RFC 4493), likewise.
- `ascon.hpp`: Ascon, NIST's encryption and hashes for small devices (SP 800-232). Not for security, as all crypto of
  reloco's own.
- `xml.hpp`, `xml_document.hpp`: reads and writes XML with namespaces, piece by piece or as a tree. Nothing recurses, and
  entities are never expanded.
- `ble_host.hpp`, `ble_gatt.hpp`, `ble.hpp`: a Bluetooth Low Energy host (HCI, L2CAP, ATT, GATT), as peripheral and as
  central.
- `ble_security.hpp`, `ble_crypto.hpp`: pairing (LE Secure Connections only), encrypted connections, remembered devices
  and values that need them, with a crypto library of your choice.
- `wasm.hpp`: runs plugins in WebAssembly that nobody has to trust, with fixed memory and a limited number of steps.
  Floats work without a processor that has them. A plugin can be saved at any pause, and go on later or elsewhere.
  `demos/wasm_doom` plays Doom with it.
- `regex_options::utf8` and `regex::assign`: patterns over whole characters of UTF-8 instead of bytes.

### Fixed

- `regex`: a repeated letter beyond ASCII (`é+`) repeats as a whole, not only its last byte.
- `json_equivalent`, and with it `test` of `json_patch`, compares numbers by value: 1 is 1.0 (RFC 6902).

## v0.16.0

### Added

- `io::tcp_dialer`, `io::tls_dialer`, `io::proxy_dialer`, `io::serve_http` and `io::serve_https` take an allocator, as
  their last argument.
- `property.hpp`: tests what should hold for all inputs with random ones, and makes a failing input small.
- `x509_request.hpp`: asks for certificates for a key of one's own (PKCS #10), and checks such requests.
- `pem.hpp`: reads and writes PEM.
- `x509_revocation.hpp` and `ocsp.hpp`: whether a certificate was revoked, by the list of its issuer (CRL) or by asking
  (OCSP).
- `webauthn.hpp`: logins with passkeys and security keys (WebAuthn), the server's side.
- `io/http_files.hpp` and `http_range.hpp`: files over HTTP. A server for a directory, with `ETag`s, conditional
  requests and ranges, and downloads that go on where they were cut off.
- `resampler::adjust` follows a source whose clock runs a little too fast or too slowly.
- `io/dns_tls.hpp`: asks DNS servers over TLS (RFC 7858), for `resolve`, `connect_host` and `tcp_dialer`.
- `ptp.hpp`: keeps the clocks of a network together (PTP, IEEE 1588), as leader or follower.
- `snmp.hpp`: lets a management system watch and set a device: an SNMP agent, versions 1 to 3, with notifications.
- `dbus.hpp`, `io/dbus.hpp`: a D-Bus client, to talk to systemd, NetworkManager, BlueZ and the like or to offer a
  service, without libdbus.
- `ssh_client.hpp`: an SSH client, to run commands on other machines; `io::ssh_connection` runs it too.
- `sftp.hpp`, `io/sftp.hpp`: an SFTP client, for the files of other machines over SSH.
- `raft.hpp`: several machines agree on one sequence of commands (Raft), with snapshots and changing members.
- `http2.hpp`, `hpack.hpp`, `io/http2.hpp`: HTTP/2 for servers and clients.
- `typed_index.hpp`: numbers of things that cannot be mixed up, and vectors and tables that they index.
- `list_pool.hpp`: very many short lists in one piece of memory, each named by 32 bits.
- `interner.hpp`: stores each distinct value once, so that comparing numbers compares structures.
- `scoped_map.hpp`: a map with scopes, for the names of a program.
- `undo_log.hpp`: going back to an earlier state of a vector, or of any structure.
- `worklist.hpp`: what is still to be done, with nothing in it twice.
- `bit_matrix.hpp`: one bit for each pair of numbers, with the transitive closure.
- `compact_graph.hpp`: a graph in two arrays, its reverse, and post-orders without recursion.
- `split_field.hpp`: numbers whose bits are scattered over a word, as the immediates of instructions.
- `code_buffer.hpp`: machine code with labels, for any instruction set.
- `sized_int.hpp`: integers of a width that is known only at run time.
- `known_bits.hpp`: what is certain about a number that is not known yet, by bits and as a range.
- `soa_vector.hpp`: records whose fields are in columns of their own.
- `executable_memory.hpp`: memory for code that a program makes itself, never writable and executable at one address.
- `address_map.hpp`: what an address belongs to, looked up without a lock. `epoch_collector` has `get_allocator`.
- `compressed_set.hpp`: sets of 32-bit numbers in little memory (Roaring bitmaps), with their common file format.
- `concurrent_hash_map.hpp`: a hash map for many threads, looked up without a lock.
- `work_pool.hpp`: loops, sums and sorting on all processors.
- `lwm2m.hpp`: lets a server manage a device: an LwM2M 1.1 client over CoAP, without I/O or allocation.
- `tpm2.hpp`: seals secrets to the state of a machine, signs, quotes and measures with a TPM 2.0, without I/O or allocation.
- `quic_packet.hpp`: reads, opens and seals the packets of QUIC version 1.
- `quic.hpp`: connections of QUIC version 1 for clients and servers, without I/O or allocation; `io/quic_openssl.hpp` makes their handshake with OpenSSL, and `io/quic.hpp` runs them on a UDP socket.
- `http3.hpp`, `qpack.hpp`, `io/http3.hpp`: HTTP/3 for servers and clients, on `quic.hpp`, with priorities (`http_priority.hpp`), pushes and, if you give it memory, a table of headers.
- `text_search.hpp`, `suffix_array.hpp`: search for one text or many at once, and an index for many searches.
- `text_diff.hpp`: the changes between two texts, patches in the unified format, and edit distance.
- `range_query.hpp`: sums, the least and the like of any part of a sequence (Fenwick tree, segment tree, sparse table).
- `graph.hpp`: `shortest_path_to` (A*), `spanning_forest` and `color_graph`; `max_flow.hpp` with the minimum cut, and `assignment.hpp` (Hungarian algorithm).
- `sorting.hpp`: radix sort, a merger of sorted runs, and the best few of many.
- `guarded_mutex`, `rw_lock` and `pin_list` have `constexpr` constructors: a global one needs no static constructor.
- `s3_fifo_cache.hpp`: a cache that a long scan does not empty (S3-FIFO).
- `cuckoo_filter.hpp` and `fuse_filter.hpp`: filters from which values can be removed, and with 9 bits for each value.
- `consistent_hash.hpp`: rendezvous hashing with weights, and jump hashing. `sketch.hpp`: `min_hash`, for how much two sets have in common.
- `text_buffer.hpp`: a text that is edited anywhere in a few steps, with its lines (a piece table in a tree).
- `geometry.hpp`, `box_index.hpp` and `kd_tree.hpp`: exact geometry in the plane with integers, and what is near or inside among many (R-tree, k-d tree).
- `number_theory.hpp`, `line_fit.hpp` and `curve.hpp`: `mul_div`, primes, inverses and nearest fractions; least squares; and smooth curves through points, with integers.
- `sat_solver.hpp`, `exact_cover.hpp` and `simplex.hpp`: conditions with yes and no, covering everything once, and the best amounts under limits, exactly.

### Changed

- `unique_ptr<T>::try_allocate(alloc, ..)`, `vector<T>::try_emplace_back` and all others that construct a `T` with an
  allocator at hand pass it to a constructor of `T` that takes an `allocator_ref` as its last argument.
- `net::resolve`, `io::resolve`, `io::connect_host` and `io::dns_lookup` take their memory from the allocator of the
  host's name.
- `try_convert_to`, `try_drain`, `try_extract_if`, `into_keys` and `into_values` make their result in memory of the
  container's allocator, no longer of the default one. A result that has to outlive that allocator takes another:
  `try_convert_to<Other>(alloc)`.
- `model::tracked`: `set` is `const`, as threads share it, and `get` gives a copy.

### Fixed

- Elements that `vector`, `sso_vector`, `vec_deque` and `sso_vec_deque` construct (`try_emplace_back`,
  `try_emplace_front`, `try_append`) get the container's allocator, as with `try_insert_at` and `try_resize`. They got the
  default one.
- `vec_deque::try_clone()` and `cow::try_clone()` keep the allocator, and `mqtt_client` uses its own for all buffers.
- `read_proto` reads repeated and optional strings into memory of the given allocator only.
- `ring_buffer::try_clone` and `sso_ring_buffer::try_clone` compile.
- `io::ssh_connection` came to a halt if both sides had much to send at the same time.
- `io/dtls.hpp`: a late alert that ended an earlier connection from the same address does not end a new one.

## v0.15.0

### Added

- `shamir.hpp`: splits a secret into parts, any few of which give it back (Shamir's secret sharing).
- `qr_code.hpp`: makes QR codes for displays and labels, without allocating.
- `net/stun.hpp` and `io/stun.hpp`: by which address and port others see a socket behind a router (STUN).
- `tar.hpp`, `cpio.hpp` and `zip.hpp`: read and write archives, without allocating.
- `xz.hpp` and `brotli.hpp`: decompress .xz, .lzma and Brotli, in the caller's memory.
- `bit_set.hpp`: sets of bits whose size is known at run time, or fixed, with ranges, searching and joining.
- `grouped_list.hpp`: many short lists, one for each number, in one array, such as the edges of a graph.
- `vector::try_assign(count, value)`.
- `json_pointer.hpp`: JSON Pointer, JSON Patch and JSON Merge Patch; `json::try_insert`.
- `yaml.hpp`: reads YAML 1.2 into a `json` value or your own types.
- `cms.hpp`, `cms_verify.hpp` and `cms_sign.hpp`: read, check and make signed messages (CMS, PKCS #7); `der::writer`; `x509_certificate::whole`.
- `ml_kem.hpp` and `ml_dsa.hpp`: post-quantum key agreement (ML-KEM) and signatures (ML-DSA), by a crypto library of your choice.
- `xts.hpp`: encrypts the sectors of a disk (AES-XTS), by a crypto library of your choice.
- `lms.hpp`: checks LMS and HSS signatures, for secure boot.
- `ssh.hpp` and `io/ssh.hpp`: an SSH server for a remote shell on a device, with post-quantum key agreement if the crypto library has it.
- `mail.hpp`, `smtp.hpp` and `io/smtp.hpp`: write mail with attachments, and send it through a mail server, with STARTTLS and login.
- `bpf.hpp`: checks and runs small programs that nobody has to trust (BPF, as clang compiles it), such as packet filters.
- `jpeg.hpp`: reads baseline and progressive JPEG and writes baseline, in the caller's memory.
- `audio.hpp`, `wav.hpp` and `flac.hpp`: sample formats, mixing and other sample rates; WAV files, IMA ADPCM and reading FLAC. In integers.
- `png.hpp` and `qoi.hpp`: read and write pictures, in the caller's memory.
- `zstd_compress.hpp`: compresses with Zstandard, in the caller's memory, for small machines too.
- `pixel_convert.hpp`, `indexed_picture.hpp`, `yuv.hpp` and `color_math.hpp`: 18 pixel formats, palettes, dithering, pictures of cameras and videos, and colour maths.
- `plugin.hpp` and `plugin_directory.hpp`: plugins in C or C++, with dependencies, versions and services, from a set of directories or as a kernel defines it.
- `dynamic_library.hpp`: opens modules at run time, on Windows too.
- `saturating_sum` and `saturating_product`, for sizes that are compared with a limit, and `span::nth_chunk`, `skip_chunks` and `first_chunks`.
- `checked_next_multiple_of`, `next_multiple_of` and `saturating_next_multiple_of` round sizes up to an alignment.
- `keyed_hash.hpp`: a hash functor with a random key, for tables whose keys come from outside. `flat_hash_map`, `flat_hash_set` and `lru_cache` take functors with a key.
- `low_bits<T>(n)`: a number with its lowest `n` bits set, also for 0 and for all.

### Changed

- Floating point needs `RELOCO_ENABLE_FLOAT` everywhere now: also in `filter.hpp`, `fft.hpp`, `matrix.hpp`, `kalman.hpp`,
  `quaternion.hpp` and `random.hpp`. Without it, filters are designed with `design_number`, a `fixed_point`:
  `biquad_lowpass<q16>(design_number::from_ratio(50, 1000))`. No table is calculated with floating point any more.
- `fixed_point::from_ratio(1, 20)` is 0.05, and `bernoulli(rng, 1, 1000)` is true one time in 1000.

### Fixed

- `span::try_subspan(offset, count)` refuses a count of all ones, as every other that is too large. It took it for "the rest", also if a file said so.
- `string_interner` hashes with a random key: nobody can choose strings that make it slow.
- `io/dtls.hpp`: a client that connects again from the same address is not confused by late answers to its last attempt.
- On Windows, headers can be used after `<ole2.h>` and others that define `small` or `far` as macros.
- With libgcrypt, secret keys go through its secure memory if the program has set that up, so it wipes its copies.
- Counts and capacities near the greatest number are refused. `boxed_slice`, `string`, `sso_string` and `heap_spsc_ring_buffer` calculated a size that wrapped around, allocated too little and wrote past its end.
- `heap_allocator` and `malloc_allocator` refuse sizes near the greatest number. Rounded up to the alignment they wrapped around, and a request for nearly all memory got a block of a few bytes.
- Moving an iterator of `masked_byte_region` by the least number does not overflow.

## v0.14.0

### Added

- `semver.hpp`: semantic versions, which one is newer, and requirements such as `^1.4`.
- `csv.hpp` and `ini.hpp`: read tables and settings from text, without allocating.
- `net/ip_network.hpp`: networks such as `10.1.0.0/16`, and what kind of address one is.
- `graph.hpp`: topological sort, shortest paths and disjoint sets, in memory of the caller.
- `sketch.hpp`: counts different values, and how often each comes, in little fixed memory (HyperLogLog, count-min).
- `trace_context.hpp`: the `traceparent` and `tracestate` headers, which follow a request across services.
- `nmea.hpp`: position, time and speed from GPS receivers (NMEA 0183), and sentences to them.
- `cordic.hpp` and `quaternion.hpp`: sine, cosine and angles without floating point, and rotations in space.
- `lin.hpp` and `doip.hpp`: the LIN bus, and vehicle diagnostics over Ethernet.
- `one_time_password.hpp` and `base32.hpp`: codes by time or counter (TOTP, HOTP) to log in with.
- `jwt.hpp` and `jwk.hpp`: JSON Web Tokens, and the keys that identity providers publish.
- `http_multipart.hpp`, `http_cookies.hpp` and `http_auth.hpp`: uploads, cookies, and Basic and Digest logins.
- `net/proxy.hpp` and `io/proxy.hpp`: connections, and `http_client`, through SOCKS5 and HTTP proxies.
- `noise.hpp`: the Noise protocol, encrypted connections by known keys and without certificates.
- `io/dtls.hpp`: encrypted datagrams (DTLS 1.2) by OpenSSL or Mbed TLS, with certificates or shared keys, also for CoAP.

### Fixed

- `run_for` and `run_until` of a reactor return on time even if its callbacks always have more to do.

## v0.13.0

### Added

- `flash_files.hpp`: a small file system in flash memory that survives a loss of power, with wear levelling.
- `dfu.hpp`: new firmware over USB (DFU 1.1), and DFU files.
- `j1939.hpp` and `canopen.hpp`: SAE J1939, and a CANopen device and SDO client, on CAN.
- `heatshrink.hpp`: compression that needs little memory to unpack, in the format of the heatshrink library.
- `hpke.hpp`: encryption for a public key (RFC 9180), by a crypto library of your choice.
- `sse.hpp` and `io/sse.hpp`: server-sent events, for servers and clients.
- `fft.hpp`: the fast Fourier transform, also for fixed point.
- `range_compare.hpp`: compares containers, also of different types: in order, in any order, or as words in a dictionary.
- `==` for `range`, the other range types and `bound`.
- `glob.hpp` and `regex.hpp`: patterns for names and paths, and small regular expressions without allocation.

### Fixed

- `try_resize(count)` and `try_allocate_sized` of vectors gave zeros to elements of a trivially copyable type with default
  member initializers, instead of their default values.
- Coroutines crashed now and then when built with MSVC, whose frames need 16-byte alignment and got 8. The same for the
  `operator new` of `malloc_allocator_libc.cpp`.
- `tcp_connector`, and with it `connect_host`, reports the error of the last address, not of the attempt that ended last.

## v0.12.0

### Added

- `flash_store.hpp`: named settings in flash memory that survive a loss of power at any moment, with wear levelling.
- `radix_map.hpp`: a sparse map from integers to values that threads read without a lock.
- `id_allocator.hpp`: small unique integers, such as handles and interrupt numbers, from a lock-free bitmap.
- `cobs.hpp`: packets with a CRC over a serial line; `serial_link.hpp`: the same with acknowledgements, so none is lost.
- Error correction: `reed_solomon.hpp`, `erasure_code.hpp`, `bch.hpp`, `secded.hpp`, and `galois.hpp` under them.
- `aead.hpp` (AES-GCM, ChaCha20-Poly1305) and `hkdf.hpp`, by the same crypto library as `digest.hpp`.
- `RELOCO_CRYPTO_MBEDTLS_DIRECT`: Mbed TLS without PSA, also for TLS.
- `io/dns.hpp`: name lookup on the reactor, without threads; `connect_host` and `tcp_dialer` take it too.
- `io/mqtt.hpp` and `mqtt.hpp`: an MQTT client, 3.1.1 and 5, over TCP or TLS.
- `io/coap.hpp` and `coap.hpp`: CoAP requests and a server over UDP.
- `io/modbus.hpp` and `modbus.hpp`: Modbus RTU and TCP, both sides.
- `isotp.hpp` and `io/can.hpp`: CAN frames and messages (ISO-TP), on Linux also on the reactor.
- `uds.hpp` and `io/uds.hpp`: vehicle diagnostics (ISO 14229), for the tester and the device.
- `sntp.hpp` and `io/sntp.hpp`: the time from a server.
- `x509.hpp` and `der.hpp`: reading certificates and other ASN.1; `x509_verify.hpp` checks who issued them.
- `msgpack.hpp`: MessagePack, also for `json` and your own types.
- `matrix.hpp` and `kalman.hpp`: small matrices and a Kalman filter, also for fixed point.
- `io/retry.hpp` and `retry.hpp`: trying an operation again, with pauses, time limits and a circuit breaker.
- `signature.hpp` (Ed25519, ECDSA P-256 and P-384) and `key_exchange.hpp` (X25519), by a crypto library of your choice.
- `firmware_update.hpp`: signed images in two slots of flash, with a way back.
- `flash_settings.hpp`: typed values in a `flash_store`.
- `protobuf.hpp`: Protocol Buffers by a list of fields.
- `zstd.hpp`: Zstandard decompression in fixed memory.
- `state_machine.hpp`: hierarchical state machines, checked by the compiler.
- `filter.hpp`: biquad and FIR filters, averages, and a PID controller, also for fixed point.
- `metrics.hpp`: counters, gauges, and the text format of Prometheus.
- `write_toml`.
- `uuid.hpp`: reading, writing and making UUIDs.
- `model.hpp`: tests lock-free code in every order of its threads (Rust's `loom`); `sync_atomic.hpp` for code that it
  should check.
- `delta.hpp`: patches between two versions of an image, applied in a fixed amount of memory.
- `password.hpp`: stored passwords with scrypt or PBKDF2, and keys from passwords, by the chosen crypto library.
- `rsa.hpp`: checking RSA signatures (PKCS #1 and PSS), also those of certificates, by the chosen crypto library.
- `digest.hpp`: SHA-384 and SHA-512.
- `flash_log.hpp`: a log in flash memory that survives a loss of power, the newest records in place of the oldest.
- `database.hpp`: a small database with transactions on a file or a block device (a B-tree with a write-ahead log).
- `merkle_tree.hpp`: checking parts of a large image without reading all of it, in the format of dm-verity.
- `io/mdns.hpp` and `net/mdns.hpp`: names and services on the local network without a server (mDNS, DNS-SD).
- `cron.hpp`: schedules as in a crontab, and timers for them that cope with a clock that is set.
- `suit.hpp`: signed manifests for updates (IETF SUIT), which say what image is for which device.
- `cose.hpp` and `cwt.hpp`: signed, authenticated and encrypted messages and tokens in CBOR; `cbor_item.hpp` under them.
- `big_uint.hpp`: exact arithmetic with integers of any size, and modulo an odd number.
- `io/serial_port.hpp`: serial ports as streams, on Linux, macOS, the BSDs and Windows.
- `interval_map.hpp`: values for ranges of keys; `prefix_table.hpp`: the longest prefix that fits an address.
- `ihex.hpp`, `srecord.hpp` and `uf2.hpp`: firmware images as Intel HEX, S-records and UF2, read and written.
- An `expected` can be assigned an `unexpected` even if its value cannot be assigned.
- WebSocket compression (`permessage-deflate`), if both sides agree to it; `deflate_message` and `inflate_message`.

### Changed

- `epoch_reclaim.hpp`: `epoch_handle` and `epoch_guard` are now `epoch_thread` and `epoch_pin`. `epoch.hpp` has the old
  names too, so no program could include both.
- `tls_slot_vector` and `tls_local_slots` lend values to a function: `with` and `with_or_create`. The vector's
  `try_find` and `get_or_create` need exclusive access, and `tls_local_slots` has only the unsafe `*_unguarded` forms.

- The built-in hashes and ciphers now say that they are not meant for security: choose a crypto library.

### Fixed

- `seqlock.hpp`: on processors that reorder stores, such as Arm, a reader could take a torn copy for a good one.
- On epoll, a read and a write could not wait for the same descriptor at once: the second failed with `already_exists`.
- On epoll and kqueue, an operation object kept after its descriptor was closed could stop another one that had got the
  same descriptor number, or fail when it was started again.
- `accept_loop::stop` could touch the loop after its end handler, on another thread, had destroyed it.
- `instant::now()` could read the wall clock instead of the monotonic one, depending on which headers came before
  `instant.hpp`. In a program with both, timers could wait forever.
- `saturating_*` and `overflowing_*` of `int_ops.hpp` work in constant expressions of C++17.
- `secure_wipe` of a `span` wiped the span, not what it refers to.
- `tls_slot_vector`: creating a value while another thread called `clear` could write through a null slot array.

## v0.11.0

### Changed

- `event`, `auto_reset_event`, `blocking_pool` and `task_group::spawn` work through `const` (shared) access, so threads
  can share them without mutable references.
- Threads can share a `keyed_intrusive_registry`: `with` and `with_or_create` lend a value while the lock is held. The
  references of `try_find` and `get_or_create` outlive the lock, so these now need exclusive access; ports that give
  each context its own key use the unsafe `try_find_unguarded` and `get_or_create_unguarded`.
- `unique_lock` and `shared_lock` also lock a `const` mutex. For reloco's mutexes `mutex()` and `release()` return a
  pointer to `const`. A reactor's `backend()` is `const` too.

### Fixed

- `optional<T &>` is Send and Sync when `T` is Sync, and `value_ref<T>` follows Rust's references.
- Clang builds no longer contain the text of reloco-tidy's annotations, such as the reasons given to `RELOCO_UNSAFE`.
- `RELOCO_SHARED` libraries lacked the code of HTTP, WebSocket, TOML, `bytes`, ring buffers, trees and `io::file`, and
  did not build on Windows with `http.hpp` or `websocket.hpp`.

## v0.10.1

### Added

- HTTP servers and clients: `serve_http` with routes, limits and a clean shutdown; `http_client` with connection reuse,
  redirects and a time limit. Both work on any stream.
- TLS: `tls_stream`, by OpenSSL, wolfSSL, Mbed TLS, Botan, Windows or your own library; `https` for the HTTP
  client and `serve_https`.
- `connect_host` connects by name. UDP multicast, and many datagrams per call.
- `stall_detector` finds slow handlers and stuck operations of a reactor.
- `deflate.hpp`: DEFLATE, zlib and gzip compression.
- `digest.hpp`: SHA-256, SHA-1 and HMAC, by the crypto library you choose with a macro or by reloco itself.
- `url.hpp`, `civil_time.hpp` (RFC 3339 and HTTP dates) and `command_options.hpp` (declared options and `--help`).
- `strand.close()`: from then on none of the strand's callbacks run.

### Fixed

- Races in a multi-threaded reactor: destroying an operation while its handlers run on another thread, and changing a
  watch from two threads at once. A cancellation could also be lost.

## v0.10.0

reloco now follows Rust's memory-safety model, checked by reloco-tidy v2 (`docs/reloco-tidy-rules.md`), and its I/O
library has grown from an event loop into files, networking, HTTP and WebSocket.

### Breaking

**Unsafe code**

- Unsafe operations need a `RELOCO_UNSAFE("reason")` block or function. It replaces `RELOCO_BEGIN_UNSAFE_CODE`,
  `RELOCO_UNSAFE_BUFFER_USAGE`, `RELOCO_CHECKED` and the like.
- Promise macros take a reason, such as `RELOCO_ASSUME_ALIGNED(alignment, reason)`.
- `RELOCO_ASSERT` checks in every build; `RELOCO_DEBUG_ASSERT` does not in release builds.
- Undefined arithmetic traps. Turn it off with `JPLCZ_RELOCO_TRAP_UB=OFF`.

**References and pointers**

- Functions return `result<T &>` and `optional<T &>`, not `reference_wrapper` or pointers: drop the extra `.get()`.
- `rc`, `shared_ptr` and `intrusive_ptr` give `const T &`. To change the value, use `try_get_mut`, `try_make_mut`, or a
  cell, lock or atomic inside it.
- `once_cell` and `once_lock`: `get()` is now `try_get()`. `lazy_cell` and `lazy_lock`: `get()` returns a reference.
- `as_deref` works on smart pointers only.
- `any` holds only values that borrow nothing.
- `as_writable_bytes` and `cast_to` need a type that any bytes are valid for (`is_from_bytes_v`).

**Containers and allocators**

- `list`, `slist`, `tailq` and `stailq` are edited through `cursor_front()`; `erase`, `try_insert` and `try_splice` at a
  position are gone.
- Methods that use up their object are called on an rvalue: `std::move(tx).commit(n)`, `std::move(guard).cancel()`.
- Iterator callbacks such as `map` and `for_each` get owned items as rvalues.
- Allocators receive their context as `value_ref<const context_type>`.

**Threads and I/O**

- `spawn` needs `Send + 'static`; use `thread_scope` for threads that borrow.
- `function` and `function_ref` are not Send.
- `allocator_ref` needs a Sync context.
- I/O callbacks receive their own handle, and must be Send on a `multi_threaded` reactor.
- `async_accept` on a descriptor gives an `owned_c_fd`, not an `int`.
- `work_guard` is now `io_work_guard<Reactor>`, and `manual_platform`'s idle hook is `with_idle`.
- Tasks get their waker from `current_waker(handle)`, not from the executor; `sleep_until` takes none.

### Added

**I/O**

- Backends: `io_uring` on Linux and completion ports on Windows (the default there).
- Files, TCP, UDP and Unix sockets, name lookup, child processes, file watching, and `serve` for whole servers.
- HTTP/1.1 and WebSocket, for servers and clients, without allocation.
- Buffered reads and writes, copying between streams, sending files, and your own stream types.
  `memory_stream_pair` tests them without sockets.
- Channels, `semaphore`, `async_mutex`, `task_group`, `try_when_all`, `interval`, and `blocking_pool` for work that
  blocks.

**System**

- `reloco::net`: addresses, and blocking TCP and UDP sockets on POSIX and Windows.
- `reloco/posix/`: processes, directories, shared memory, file locks, atomic file replacement, `confined_directory` and
  more.
- `c_fd`, `c_file`, `memory_map`, `path_view`/`path_buf` and `command_line`.

**Data and memory**

- `toml.hpp` reads TOML 1.1 into `json` values or your own types.
- `optional<T &>`, `unsafe_cell`, `typed_arena`, `pin_list`, `ptr.hpp` and safe byte views (`from_bytes.hpp`).
- `secret`, `untrusted` and constant-time operations.
- `arc_swap`, `watch_channel`, `broadcast_channel`, epoch reclamation and `histogram`.
- Many methods Rust has on cells, smart pointers, containers, strings, slices and iterators; see `docs/reference.md`.

### Changed

- `string_view` and spans of Sync elements are Send and Sync. `optional` of a trivially copyable type is trivially
  copyable.
- Masking cookies (`masked_pointer` and others) differ from each other and use system randomness on hosted POSIX.
- `lz4_decompress_block` rejects blocks ending in fewer than five literals. `json_reader` reads `-0` as 0.

### Removed

- reloco-tidy v1 with its annotations, the typestate macros and `as_known()`.
- The CMake option `JPLCZ_RELOCO_ENABLE_UNSAFE_BUFFER_USAGE`.

### Fixed

- Memory errors in `join_handle::detach()`, `thread_scope`, moved-from `bytes`, `sso_vector`, `spsc_ring_buffer`,
  storage-less `ring_buffer`, `flatten`, `malloc_allocator::expand_in_place`, `string::try_append_all` and `co_await` on
  a `result`.
- `expected` turned a `false` `result<bool>` into `true` on GCC 11 and 12.
- A copy of a borrowed `ref_cell` stayed borrowed for ever.
- Growth on allocators without `reallocate`, `vec_deque::clear()`, string padding and replacement, `token_bucket`
  overflow, `shuffle`, narrow `wrapping_mul`, `ring_buffer::align_write_head`, `lru_cache::try_put` errors, and
  serializing empty byte sequences to JSON.
- `basic_reactor::poll` runs each object at most once per pass. Errors of `json_reader` and `cbor_reader` are final.
- ASan reports when reusing the storage of a destroyed `optional`.
- MinGW: timed waits, `shared_mutex`, `tls_provider`, and the choice of I/O platform.
- Builds on GCC 11 and 12, Clang 13 to 19 and 21, macOS, MSVC and FreeBSD.

## v0.9.0

### Added

- `RELOCO_NO_SANITIZE_ADDRESS` (also HWASan and the kernel KASAN/KHWASAN), `RELOCO_NO_SANITIZE_THREAD`, `RELOCO_NO_SANITIZE_MEMORY` and `RELOCO_NO_SANITIZE_UNDEFINED` (`detail/compat.hpp`): turn off one sanitizer in one function, for code that must read memory a sanitizer flags (stack high-water marks, crash handlers). They expand to nothing where unsupported.
- `mpmc_queue.hpp`: `inline_mpmc_queue<T, Capacity>`, `outline_mpmc_queue<T>` and `heap_mpmc_queue<T>`, a bounded, lock-free, multi-producer/multi-consumer FIFO (Vyukov's design). Elements need only a `noexcept` move constructor and destructor. Neither `try_push` nor `try_pop` ever waits for another thread, so both are safe from interrupt handlers. An `inline_mpmc_queue` at namespace scope is constant-initialized.
- `btree_map.hpp`/`btree_set.hpp`: `btree_map<Key, Mapped, Compare, B>` and `btree_set<T, Compare, B>`, ordered containers backed by a B-tree (up to `2B - 1` elements per node, always balanced), with the same API as `tree_map`/`tree_set`. Elements need a `noexcept` move constructor, insertions and removals invalidate references, and `append` is the fallible `try_append`. A failed insertion changes nothing; nothing recurses.
- `inflate.hpp`: `inflate`, `zlib_decompress` and `gzip_decompress` (with checksum verification) and `gzip_uncompressed_size`, decoding into a caller buffer with a caller-provided `inflate_workspace`.
- `lz4.hpp`: LZ4 block compression and decompression, the LZ4 frame format (checksums, content size, linked or independent blocks) and decoding of the legacy format Linux uses, with a caller-provided `lz4_compress_state`.
- `adler32.hpp`: Adler-32 with the `crc` presets' interface.
- `xxhash.hpp`: `xxh32_hasher` and `xxh32`, XXH32 matching the reference.
- `cbor.hpp`, `json_stream.hpp` and `data_event.hpp`: streaming CBOR (RFC 8949) and strict JSON (RFC 8259) writers and pull readers sharing one event model, never allocating; CBOR uses preferred serialization.
- `json.hpp`: `json`, an nlohmann::json-style document value: parse JSON or CBOR, inspect with `get<T>()` and a missing-aware `operator[]`, change with `try_set`/`try_push_back`, write back as either. Fallible, allocator-aware, and iterative throughout, so nesting depth costs no stack.
- `json_serialize.hpp`: nlohmann-style class serialization. Describe types with `RELOCO_JSON_FIELDS` (plus `_WITH_DEFAULTS` and `_INTRUSIVE` variants) and `RELOCO_JSON_ENUM`, or write ADL `to_json`/`from_json` hooks or a `json_adapter<T>`. Convert through a `json` value (`json::try_from`, `get<T>`, `get_to`) or stream straight to and from JSON text and CBOR (`write_json`, `write_cbor`, `read_json`, `read_cbor`, `write_data`, `read_data`) without allocating. Built-in support for strings, `optional`, sequences, maps, byte containers and `fixed_point` (exact decimal conversions in integer arithmetic, so fractional values work without floating point), and `data_path` reports where a read failed as a JSON Pointer. Reads take an allocator (`default_allocator()` unless given) for everything they allocate in the caller's value, separate from the document's allocator. Without `RELOCO_ENABLE_FLOAT`, `json_writer::float_bits` (and dumping a `json` value holding a float) writes the shortest round-trip decimal in integer arithmetic for magnitudes from 2^-70 to 2^64, which covers every `fixed_point` value.
- `json`: null, booleans and numbers carry no allocator. Values stored in a document take its allocator, and are copied into it when they own memory from another. `dump(alloc)`, `to_cbor(alloc)`, `swap`, and `nullptr` overloads of `try_set`/`try_push_back` were added.
- `json::read_from` reads one value from a reader positioned inside a larger document; `json::try_append` adds an object entry without looking for an existing one.
- `RELOCO_ENABLE_FLOAT`: opt-in floating point for JSON text (`strtod`/`snprintf`). Without it CBOR floats still pass through as `double` bits.
- `base64.hpp` and `hex.hpp`: strict base64 (standard and URL alphabets, padded or not) and hex encoding and decoding into caller buffers.
- `io/reactor.hpp`: `reloco::io::basic_reactor<Platform>`, a single-threaded event loop over readiness watches (level, edge and oneshot), timers (red-black tree, drift-free periodic timers with overrun counts) and posted completions. Objects are intrusive and nothing allocates. `notify`, `post` and `stop` are lock-free and safe from other threads and interrupt handlers. Everything environment-specific sits behind a small platform contract, so the same loop runs in a kernel.
- `io::multi_threaded`: many threads run one reactor, objects are usable from any thread, one object's callbacks never overlap, `reactor::strand` serializes a group, and destroying an object waits for its callback running elsewhere. Locks come from the platform's `sync` (`posix_sync` for the user-space platforms), so kernels use their own.
- `io::basic_reactor::cancel_signal` and `cancel_slot`: a sticky stop request that `emit()` raises from any context (lock-free, interrupt-safe) and that runs every connected slot's callback on the reactor.
- `io/signals.hpp`: `io::signal_set` delivers POSIX signals on a reactor (`async_wait`, and `co_await io::wait_signal` in C++20), on every platform. reloco changes a signal's action only for signals added to a set, and restores it afterwards.
- `reactor::timeout_signal`: a cancel signal that emits itself when its timer expires, the C++17 way to put a timeout on any operation.
- `io/fd_ops.hpp` (C++17) and `io/async_fd.hpp` (C++20): non-blocking `async_read_some`, `async_read`, `async_write_some`, `async_write`, `async_accept` and `async_connect`. The C++17 forms run on caller-owned operation objects with completion handlers (exactly once, always from the reactor); the C++20 forms are awaitables. Both allocate nothing, take an optional `cancel_signal`, and never discard data a cancelled operation already moved.
- `io::with_timeout`/`with_deadline`, `io::when_all`/`when_any` and `io::schedule(r, strand)` for reactor coroutines.
- `io::io_events::without()`; `io_events::bits_type` is now `std::uint32_t`.
- `io/coroutine.hpp` (C++20): `wait_ready`, `sleep_until`/`sleep_for` and `schedule` awaitables for `reloco::task`, each taking an optional `cancel_signal`, and `io::spawn` to run a task detached on a reactor. Waiting allocates nothing beyond the task frame.
- `io/epoll_platform.hpp`, `io/kqueue_platform.hpp`, `io/poll_platform.hpp`, `io/select_platform.hpp`: user-space platforms. `io/platform.hpp` picks one as `reloco::io::reactor` (override with `RELOCO_IO_BACKEND_*` or `RELOCO_IO_PLATFORM`). `io/manual_platform.hpp` adds simulated time for tests. `docs/io-kernel-ports.md` sketches FreeBSD and Haiku kernel platforms.
- `cache_line.hpp`: `cache_line_size` (and the `RELOCO_CACHE_LINE_SIZE` override) moved out of `atomic_ring_buffer.hpp` so other lock-free types can use it; `atomic_ring_buffer.hpp` still provides it.

- reloco-tidy: `reloco-lifetime-annotations` also requires `RELOCO_LIFETIME_CAPTURE_BY_THIS` on parameters that a `RELOCO_POINTER` class's member functions store into the object, and `reloco-borrow-check` reports a local destroyed while another local that captured it through such a parameter still needs it (used later, or destroyed later with a non-trivial destructor).
- reloco-tidy: `reloco-narrowing-flow` bounds `|`, `^` and `<<`, and accepts a value proven to be a byte stored into `char`.

### Changed

- `utf8_encoded::view()` and `string_interner::resolve()` can no longer be called on a temporary (deleted `const &&` overloads): bind the result to a variable first.
- `sparse_set::erase`, `expected::unwrap_or_else` and `expected::unwrap_or_default` are `[[nodiscard]]`.
- `waker`'s `data` argument is `RELOCO_LIFETIMEBOUND`; `mem_block` and `slot_key` are `RELOCO_COPYABLE`.
- Every public header now passes the strict reloco-tidy profile in C++17, C++20 and C++23 modes.

### Fixed

- reloco-tidy: storing a pointer parameter's value (`p_(p)`, `p_ = p`) and storing the address of a reference to a handle (`other_ = &peer`) were not seen as borrows by `reloco-lifetime-annotations`.
- reloco-tidy: `reloco-borrow-check` and `reloco-aliased-arguments` treated `reloco::value_ptr` differently from a raw pointer, reporting `v.owner_->remove(v)` and use of a node after reading its stored `value_ptr` link.
- reloco-tidy: `reloco-borrow-check` took a `string_view` (any view templated on a non-const `char`) for a mutable borrow, so reading the object it views, as `const string_view shown = text(); ... selection_start()`, was reported. A view whose `data()` returns only pointers to const now borrows shared.
- `detail/sanitizer.hpp`: `RELOCO_USE_VALGRIND` never took effect. clang-format had turned `RELOCO_HAS_INCLUDE(<valgrind/memcheck.h>)` into `<valgrind / memcheck.h>`, a header that never exists.
- `utf.hpp`: `utf8_to_utf16_length` was a non-inline function defined in the header, so including `utf.hpp` from two translation units failed to link.

## v0.8.0

### Fixed

- `gdb_printers.hpp` failed to assemble with Clang on 32-bit ARM, where `@` starts a comment: the generator (`tools/gdb/generate_embedded_header.py`) now emits `%progbits` there.
- `RELOCO_TYPE_ID_BY_NAME` (always on for Windows): qualified and pointer forms of a registered type (`const T`, `T &`, `T &&`, `T *`, and chains of them) now derive their identity from the registration: the base name plus the exact qualifier chain. Before, they kept address identity, so a fault point taking a `T &` argument never matched across DLLs.
- clang-format clean-up of `include/`, `tests/` and `demos/`. The overlong `NOLINTNEXTLINE` justifications in `bytes.ipp` were shortened rather than wrapped, because a wrapped comment moves the suppression off the code line.
- `-Wnull-dereference` in the red-black tree's erase rebalancing (GCC `-O3`): it now asserts that a doubly-black node has a sibling, which the algorithm guarantees.
- Strings compare transparently. `string`, `sso_string` and `inline_string<N>` support `==`, `!=`, `<`, `<=`, `>` and `>=`, in either order, with each other (any capacity), `string_view`, `std::string_view`, `std::string`, `const char *` and literals. Before, the owning strings compared only with their own type and `string_view`, ordering against views was missing, and `string_view` itself had no `<=`, `>` or `>=`.
- The masking and tamper cookies (`masked_pointer`, `masked_byte_region`, `tamper`), the `tls_slot_vector` slot table and its hosted thread pointer now sit behind `RELOCO_API` accessors (new `.ipp` files, covered by `reloco_compile.hpp`), so under `RELOCO_SHARED` one module owns them on every platform. Their classes are also `RELOCO_EXPORT`, for header-only builds with `RELOCO_ENABLE_EXPORT`. Before, each shared object built with `-fvisibility=hidden` got its own copy, so a pointer masked in one module failed its integrity check in another.
- `RELOCO_API` and `RELOCO_TYPE_INSTANCE` use `__declspec(dllexport)`/`dllimport` on every Windows toolchain (`_WIN32`), not only MSVC. MinGW ignores the visibility attribute, and its linker stops exporting everything automatically once a DLL has a single explicit `dllexport`, which dropped all of reloco's exports.
- `heap_allocator` builds with MinGW: the Windows CRT's `_aligned_malloc`/`_aligned_free` path is now selected by `_WIN32` instead of `_MSC_VER`, as MinGW has no `std::aligned_alloc`.
- `span::as_bytes()` and `as_writable_bytes()` no longer claim the result borrows the span object itself; it borrows what the span views, so the result may outlive a temporary span.
- `duration::operator+` (and so `instant::operator+`) silently wrapped around on overflow, although `instant` documented it as saturating. It now saturates to `duration::max()`.
- `try_from`'s "implicitly convertible" rule no longer silently narrows an enum or class with `operator int` to a smaller integer, and no longer converts to a view (such as `string` to `string_view`), which could dangle.

### Added

- `semaphore.hpp`: `semaphore`, a counting semaphore on a futex word (the C++17 counterpart of `std::counting_semaphore`) with `acquire`, `try_acquire`, `try_acquire_for` and `release(n)`; no system call when uncontended.
- `latch.hpp`: `latch`, a single-use countdown (the C++17 counterpart of `std::latch`), without allocation.
- `sparse_set.hpp`: `sparse_set<Index>` and `inline_sparse_set<Universe, Index>`, sets of small integers with O(1) insert, erase and lookup and gap-free iteration.
- `arena_allocator.hpp`: `arena_allocator`, bump allocation across blocks drawn from an upstream allocator, with `reset`, `mark`/`rewind` and `release`. It supports `reallocate` and `expand_in_place`, so containers grow in place at the end of the arena.
- `crc.hpp`: a `constexpr` CRC engine for any catalogue CRC of 8 to 64 bits, bitwise or table-driven, with presets (`crc8`, `crc16_ccitt_false`, `crc16_xmodem`, `crc16_modbus`, `crc32`, `crc32c`, `crc32_mpeg2`, `crc64_xz`, `crc64_ecma182`) checked against the catalogue at compile time.
- `random.hpp`: `splitmix64`, `xoshiro256ss` (with `jump()`) and `pcg32`, plus `uniform_below`, `uniform_in`, `uniform_unit`, `bernoulli` and `shuffle`. Moved down from structo, whose `prng.hpp` now builds on them.
- `string_interner.hpp`: `string_interner`, which stores each distinct string once in an internal arena and hands out dense 32-bit symbols.
- `slot_map.hpp`: `slot_map<T>`, dense storage addressed by generational `slot_key`s; a removed value's keys never match again, even after its slot is reused.
- `bloom_filter.hpp`: `bloom_filter<T, H>`, a probabilistic membership filter sized in bits per value, with integer-only sizing.
- `event.hpp`: `event` (manual reset) and `auto_reset_event`, one-bit signals on a futex word.
- `cancellation.hpp`: `cancellation_source` and `cancellation_token`, cooperative cancellation with an interruptible `wait_for`.
- `backoff.hpp`: `backoff` for spin-wait loops (moved down from structo's `sync::backoff`, which now derives from it) and `retry_backoff` for capped, optionally jittered delays between retries.
- `token_bucket.hpp`: `token_bucket`, a rate limiter that allows bursts, with exact integer refill and a caller-supplied clock.
- `siphash.hpp`: keyed `siphash13_hasher` and `siphash24_hasher` for hash tables fed untrusted keys; `xxhash.hpp`: `xxh64_hasher`/`xxh64`, matching the reference XXH64; `hash.hpp`: `hash_with(hasher, value)` for hashers that carry a key or seed.
- `utf.hpp`: UTF-8/UTF-16 decoding, encoding, iteration and transcoding over plain views and spans, for `char16_t`, `uint16_t` and 16-bit `wchar_t`, strict or replacing malformed input with U+FFFD.
- `bit_stream.hpp`: `bit_reader` and `bit_writer`, bounds-checked bit fields of up to 64 bits, MSB-first or LSB-first. structo's debug symbol table decoder now uses it.
- `tlsf_allocator.hpp`: `tlsf_allocator`, Two-Level Segregated Fit allocation in bounded time over caller-given pools, optionally growing from an upstream allocator.
- `RELOCO_TYPE_ID_BY_NAME`: a type registered with `RELOCO_TYPE_ID_NAME` keeps one `type_id` across module boundaries that never merge `type_id_tag<T>::tag` (Windows DLLs, `-Bsymbolic`, `RTLD_LOCAL` plugins), so `any` and cross-module fault points work there. Always on for Windows; opt-in elsewhere through `reloco_user_config.hpp`. `type_id` then carries a 64-bit name key, and registered names must be unique per type. `RELOCO_SHARED` modules must agree (link-time check with `RELOCO_ENABLE_ABI_CHECK`).
- `RELOCO_ENABLE_ABI_CHECK` (off by default): under `RELOCO_SHARED`, a module built with a different `RELOCO_SSO_STRING_CAPACITY`, `RELOCO_TLS_MAX_SLOTS`, mutex or thread backend, `RELOCO_TYPE_ID_BY_NAME` or fault-injection setting than the reloco shared library fails to link (or a plugin fails to load), naming the setting (`detail/abi_check.hpp`). It is opt-in because its exported marker symbols become part of the library's interface, which breaks mixing separately built packages.
- Shared-object tests (`tests/shared_objects/`): a core library, two plugins and a test program, all built with hidden visibility, check that slots, singletons, the slot table, masking cookies, park and fault points are one per process. `scripts/check-windows-dlls.sh` runs them as MinGW-w64 DLLs under Wine.
- `RELOCO_TLS_DECLARE(T, Tag)`/`RELOCO_TLS_DEFINE(T, Tag)` and `RELOCO_PER_CPU_DECLARE(T, Tag)`/`RELOCO_PER_CPU_DEFINE(T, Tag)`: give a `tls_provider` or `per_cpu_provider` slot one owning module, so every shared object uses the same slot instead of its own copy. This works with or without `RELOCO_SHARED`. OS ports can replace the expansion through `RELOCO_TLS_MODEL_OS_DECLARE`/`_DEFINE` and `RELOCO_PER_CPU_MODEL_OS_DECLARE`/`_DEFINE`.
- The same pairs for `fallible_singleton<T>`/`atomic_fallible_singleton<T>` (`RELOCO_SINGLETON_DECLARE`/`_DEFINE`, `RELOCO_ATOMIC_SINGLETON_DECLARE`/`_DEFINE`) and `tls_slot_index<T, Tag>` (`RELOCO_TLS_SLOT_INDEX_DECLARE`/`_DEFINE`).
- `_API` forms of every pair (`RELOCO_TLS_DECLARE_API(api, T, Tag)`, ...) that take the owning library's `dllexport`/`dllimport` switch and work on Windows by exporting only each slot's accessor. The plain forms remain no-ops on Windows. See `docs/shared-library.md`, Part 3.
- Under `RELOCO_SHARED`, `park.hpp`'s per-thread parker is created by the `RELOCO_API` function `detail::current_thread_parker()` (new `park.ipp`), so the `RELOCO_SHARED_BUILD` translation unit owns it and `unpark()` from one module wakes `park()` in another. `reloco_compile.hpp` now also covers `thread.hpp`, whose `RELOCO_API` functions it previously left undefined.
- `fault_injection.hpp` works in `RELOCO_SHARED` builds: the shared-stack root-slot accessors moved out of line to `fault_injection.ipp` (`RELOCO_API`), so fault points in code compiled into a shared library can be armed from another module. `reloco_compile.hpp` emits them when `RELOCO_ENABLE_FAULT_INJECTION` is defined. Under `RELOCO_SHARED` the shared-stack design is forced; `RELOCO_FAULT_INJECTION_UNLIMITED_TLS=1` is a compile error there. Fault signatures are now compared one `type_id` per type (`Tag`, then each `Args`), so a fault point matches across shared objects once its `Tag` is registered with `RELOCO_TYPE_ID_NAME`. See `docs/fault-injection.md`.
- `RELOCO_TYPE_ID_NAME` marks its `type_id_tag<T>` specialization `RELOCO_EXPORT`, so registering a name also gives a hidden `T` one process-wide `type_id` across shared objects.
- `RELOCO_SHARED` now also turns on `RELOCO_EXPORT` (previously only `RELOCO_ENABLE_EXPORT` or `RELOCO_SHARED_BUILD` did), so consumer modules built with `-fvisibility=hidden` share address-identity symbols such as `type_id_tag<T>::tag` with the library.
- 44 `reloco::error` members for the classic POSIX `errno` values (`bad_file_descriptor`, `no_space`, `connection_refused`, `broken_pipe`, ...). They are appended, so existing numeric values are unchanged. `error_name`, `to_errno`/`from_errno` and the `std::error_category` bridge cover them; `from_errno` now maps `EBADF`, `ENOTDIR`, `EISDIR`, `ENAMETOOLONG`, `EMFILE` and `ENOSPC` to their own members instead of `invalid_argument`/`resource_exhausted`.
- `hash.hpp`: `Hash`/`Hasher` split (`hash_traits`, `hash_one`, `fnv1a_hasher`, `mix_hasher`, `reloco::hash<T>` functor for the hash containers).
- `optional::as_deref`, `as_deref_mut` and the same on `expected`: borrow the pointee of a pointer-like value (raw pointer, `unique_ptr`, ...) as a `reference_wrapper`.
- `error_name(error)` (out-of-line, `error.ipp`), `result::context()`, `RELOCO_TRY_CTX`/`RELOCO_RETURN_IF_ERROR_CTX`, depth-converting `error_chain`, and `vector::try_of(a, b, c)` (Rust `vec![..]`).
- `error_context.hpp`: `error_chain<Depth>`, `chained_result<T, D>` and `with_context` (Rust `anyhow::Context`): heap-free error notes. `expected<void, E>` also gained the converting `unexpected<G>` constructor that `expected<T, E>` already had.
- `span::chunk_by`, `vector::retain_mut`/`dedup_by_key`, and iterator `find_map`, `try_collect`, `into_extend` plus free `from_iter<C>(it)`: Rust `slice::chunk_by`, `Vec::retain_mut`/`dedup_by_key`, `Iterator::find_map`, `collect::<Result<..>>()`, `Extend` and `FromIterator`.
- `from_str.hpp`: `from_str<T>(text)` and `from_str_traits<T>` (Rust `FromStr`) for integers, `bool` and user types.
- `flag_set.hpp`: `flag_set<E>`, a type-safe set of enum flags with a declared valid-bit mask (Rust `bitflags`).
- `as_ref.hpp`: `as_span`, `as_mut_span`, `as_bytes`, `as_str` named borrows of lvalue containers (temporaries are rejected).
- `from.hpp`: `from<To>(x)`, `into<To>(x)` (compile-time-checked lossless conversions, never to a view), `from_traits`, and `default_value<T>()` / `default_traits<T>`.
- `span::binary_search_by_key`.
- Uninitialized vectors of trivial data: `try_resize_for_overwrite`, `try_append_for_overwrite` and `try_create_for_overwrite` on `vector`, `sso_vector` and `inline_vector`. Debug builds poison the new elements with 0xA5.
- `duration`: `max`, `checked_add`, `checked_mul`, `saturating_add/sub/mul` and `abs_diff`. `instant`: `saturating_add`, `saturating_sub` and `abs_diff`; `instant::checked_add` now reports overflow.
- `optional`: `is_none_or`, `inspect`, `take_if`, `and_`, `or_`, `ok_or_else`, and `transpose` in both directions. `expected`: `and_`, `or_` and `flatten`.
- `control_flow.hpp`: `control_flow<B, C>` (Rust `ControlFlow`) and `iterator::try_for_each`, which stops at the first break or `result` error.
- `ordering.hpp`: `min_by`, `max_by`, `min_by_key`, `max_by_key`, `clamp`, `compare_by`, `ordering_to_int` and `ordering_from_int`. See `docs/ordering-and-control-flow.md`.
- `conversions.hpp`: `try_from`/`try_into` for span/vector to `array`, array/span to vectors, `string_view` to owning strings, integers to and from `non_zero`, `wrapping`, `saturating` and `checked`, `optional<T>` to `T`, and `weak_ptr`/`weak_rc` upgrades. `is_borrowing` marks view types, and `try_from` refuses them as a target. See `docs/convert.md`.
- GDB and LLDB pretty printers for the `range.hpp` types, `once_cell`, `lazy_cell`, `poll` and `waker`. See `docs/gdb-pretty-printers.md`.
- `executor.hpp` and `timer_queue.hpp` (C++20): `static_executor<N>` (`try_spawn`, `run_until_idle`, `block_on`) and `timer_queue<N>` with `co_await sleep_until(...)`. See `docs/executor.md`.
- `task::resume()` now resumes the innermost suspended coroutine, so a task awaiting another task can be driven through the outer task when the inner one waits on an external event.
- `condvar` accepts a `guarded_mutex::mapped_guard` in `wait`, `wait_while`, `wait_timeout`, `wait_timeout_while`, `notify_one` and `notify_all`; the predicate sees the narrowed value.
- Range arguments in more APIs: vector `try_erase_range(range)`, new `try_drain<Container>(range)` and `try_splice(range, span)`, string `try_replace_range(range, sv)` and `try_drain(range)`, `span::try_copy_within(range, dest)`. See `docs/range.md`.
- `oneshot.hpp`: `oneshot_channel<T>()` with `oneshot_sender<T>::send` and `oneshot_receiver<T>::recv`/`try_recv`/`recv_timeout` (a one-value channel; dropping the sender unblocks the receiver with `error::container_empty`).
- `markers.hpp`: `manually_drop<T>` (Rust `ManuallyDrop`) and `phantom_data<T>` (Rust `PhantomData`). See `docs/markers.md`.
- `tree_set`/`tree_map`: `lower_bound`, `upper_bound`, `range(bounds)` (Rust `BTreeMap::range`, accepts every `range.hpp` type), `tree_map::range_mut`, `into_keys` and `into_values`. See `docs/tree-containers.md`.
- `iterator.hpp`: double-ended iteration (`next_back`, `rev`, `nth_back`, `rfold`, `rfind`, trait `is_double_ended_v`; supported by `iter()` over bidirectional ranges, `iota`, `map`, `filter`, `fuse`, `chain`), and new adapters `take_while`, `skip_while`, `map_while`, `filter_map`, `cycle`, plus error-aware `try_fold`, fallible `collect<Container>()` and `unzip`. See `docs/reference.md`.
- `bit_ops.hpp`: Rust integer bit operations (`count_ones`, `leading_zeros`, `trailing_zeros`, `swap_bytes`, `reverse_bits`, `rotate_left/right`, `next_power_of_two`, `div_ceil`, `ilog2`, `ilog10`, `checked_pow`, `checked_shl/shr`). See `docs/bit-ops.md`.
- `once_cell.hpp`/`lazy_cell.hpp`: single-threaded `OnceCell`/`LazyCell`. `poll.hpp`/`waker.hpp`/`poll_task.hpp`: `poll<T>`, `waker`, `context`, `is_future_v` and `poll_task` (drives a `task<T>` as a future). `guarded_mutex::into_inner()` and `guard::map()` (`mapped_guard`). `shared_ptr`/`weak_ptr` gain `strong_count`, `weak_count`, `is_unique`, `ptr_eq`, `downgrade`, `weak_ptr::upgrade`. See `docs/once-cell.md`, `docs/poll-waker.md`.
- `rc`/`weak_rc` Rust `Rc` extras: `strong_count`, `weak_count`, `is_unique`, `try_get_mut`, `try_make_mut` (clone-on-write), `try_unwrap`, `unwrap_or_clone`, `downgrade`, `ptr_eq`, `weak_rc::upgrade`, and `try_allocate_cyclic_rc`/`try_create_cyclic_rc` (Rust `Rc::new_cyclic`). `enable_rc_from_this` no longer counts as a weak reference.
- `range.hpp`: Rust range types (`range`, `range_inclusive`, `range_from`, `range_to`, `range_to_inclusive`, `range_full`) with `resolve_range`; `span::try_slice(range)` and `vector::try_extend_from_within(range)` (all vector flavours). See `docs/range.md`.
- `convert.hpp`: Rust `TryFrom`/`TryInto` as `try_from<To>(from)`/`try_into<To>(from)` returning `result<To>`, with a `try_from_traits` customization point; built in for checked integer conversion, infallible implicit conversion and vector to `boxed_slice`. See `docs/convert.md`.
- `span` sort extras: `sort_by_key`, `sort_by_cached_key` (fallible, uses a caller-selectable allocator), `sort_unstable_by` and `sort_unstable_by_key`. See `docs/span-slice-ops.md`.

### Changed

- `span::sort`/`sort_by` no longer use `std::stable_sort` (which allocates a hidden scratch buffer); they use an allocation-free stable insertion-sort + SymMerge.

## v0.7.0

### Added

- `condvar` (`condvar.hpp`): Rust's `Condvar` for `guarded_mutex<T>` -- `wait`/`wait_while`/`wait_timeout`/`wait_timeout_while` take the guard by value and return it with the lock re-held; plus `notify_one(guard)`/`notify_all(guard)` (a live guard is required: notifying must happen with the mutex held). `condition_variable` gains a predicate-less `wait_for(locker, timeout)`. See `docs/reference.md`.
- `guarded_mutex` in-place construction: `guarded_mutex(std::in_place, args...)` and `guarded_mutex(std::piecewise_construct, reloco::tuple<value args...>, reloco::tuple<mutex args...>)`. `guarded_mutex::guard` is now move-assignable (enables `g = cv.wait(std::move(g))`).

## v0.6.2

### Added

- `shared_ptr::unsafe_release()` / `shared_ptr::unsafe_adopt()` and the plain-C `shared_ref.h` (`struct reloco_shared_ref`): store an owning `shared_ptr` reference (object pointer plus control block) inside legacy C structures and take it back later without touching the refcount. Pair every release with exactly one adopt.

## v0.6.1

## v0.6.0

### Added

- `shared_ptr` custom deleters: `try_adopt_shared` (adopt an externally allocated object; failure leaves ownership with the caller) and `try_allocate_shared_with_deleter` (construct plus a finalizer that runs before destruction). Deleters must be `noexcept`. See `docs/reference.md`.
- `unique_polymorphic_ptr<Base>` (`unique_polymorphic_ptr.hpp`): owns a derived object through a base handle without needing a virtual destructor (type-erased destructor, complete-object address and allocator-returned block size are stored), supports virtual/multiple inheritance, `try_allocate<Derived>`, unsafe `adopt`, and a one-way conversion from `unique_ptr<Derived>`. `unique_ptr<T>` stays minimal (exact `T` only). See `docs/unique-ptr.md`.
- Shared mutable-string operations (`detail/string_ops_base.hpp`, inherited by `string`, `sso_string` and `inline_string`): every Rust-`str` view operation forwarded (rvalue-deleted), in-place `trim*_in_place`/`strip_*_in_place`/`truncate`/`retain`/`dedup_chars`/`make_ascii_*case` that reuse the `string_view` algorithms, `try_replace_range`/`try_replace_all`/`try_replacen`/`try_prepend`/`try_split_off`/`try_drain`, `try_assign_repeat`/`try_append_repeat`/`try_extend_from`/`try_pad_*`/`try_center`, and `try_append_int`/`hex`/`base64`/`url`/`escaped`/`char32`/`utf8`/`utf16` encoders, `try_append_display`/`try_append_debug` (via `fmt.hpp` sinks) and decoders. All mutators leave the string unchanged on failure. `inline_string` gains `try_reserve`; the duplicated `find`/`contains`/`starts_with` members moved into the base. See `docs/string-ops.md`.
- Rust-`str`-style `string_view` operations: lazy `split`/`rsplit`/`splitn`/`rsplitn`/`split_terminator`/`split_inclusive`/`split_whitespace`/`lines`, `split_once`/`split_at`, `contains`/`count`/`matches`/`match_indices`/`rfind*`/`find_*_of`, `trim_*_matches`, ASCII case-insensitive comparison, integer parsing (`try_parse`, `try_consume_int`, `try_parse_bool`), UTF-8 validation and iteration, and allocating `try_replace`/`try_to_ascii_*case`/`try_repeat`. Patterns are a character, a predicate or a string. See `docs/string-view-ops.md`.
- Rust-slice-style `span` operations: `split_first/last`, `split_off_*`, `chunks_exact`, `rchunks`, `split/splitn/rsplit`, `starts_with/ends_with`, `strip_prefix/suffix`, `partition_point`, binary search bounds, `try_find/try_max/try_min*`, `any/all/count`, `is_sorted*`, `select_nth_unstable`, `reverse`, `rotate_*`, `fill*`, `swap_*`, `copy_from/copy_within`, `partition`, `fold`, ASCII helpers. See `docs/span-slice-ops.md`.
- `reloco::tuple<Ts...>`: a `std::tuple` with Rust-like `map`/`zip`/`append`/`prepend`/`concat`/`for_each`/`first`/`last`, runtime `visit_at` returning `result<R>`, and hardened rvalue access. See `docs/tuple.md`.
- Owning linked containers `tailq`, `stailq`, `slist`, `list` and `circular_list` (one allocator-backed node per element,
  linking delegated to the `c_*` intrusive containers), plus `c_tailq::back()`, `c_stailq::back()`/`remove_after()`,
  `c_list_head::insert_after()`/`insert_before()` and `allocator_ref::operator==`. Includes `try_prepend`, `try_splice` and `try_splice_after` (same allocator required unless the
  destination is empty). See `docs/linked-containers.md`.
- `expected::unchecked_value()` / `unchecked_error()`: unasserted accessors for hot loops that test `has_value()` outside the loop (rvalues deleted).
- Kernel `block::for_each_sub<B2>`: split a proven block into narrower proven blocks. See `docs/kernel/index.md`.
- Kernel projections `permute`, `diagonal`, `try_reshape`, `try_broadcast` (`project/permute.hpp`, `project/reshape.hpp`). See `docs/kernel/projections.md`.
- Kernel `bound::try_blockwise<B>` and `block_span`: per-block tables (`n / B` entries) indexed by the blocks of a binding. See `docs/kernel/bind.md`.
- Kernel examples: `demos/kernel/example_kernels.hpp` (rescale, rotate_pairs, row_dots, moving_sum) with scalar twins and audit tests; guide `docs/kernel/examples.md`.
- `intrusive_ptr.hpp`: `intrusive_ptr<T>`, `intrusive_ref_counted<Derived, Counter>`, `atomic_refcount`,
  `local_refcount`, `intrusive_ptr_traits<T>`, `try_allocate_intrusive`/`try_create_intrusive`. See
  `docs/intrusive-ptr.md`.
- `byte_cursor.hpp`: `byte_reader` / `byte_writer`, bounds-checked sequential binary parser and serializer. See
  `docs/byte-cursor.md`.
- `endian.hpp`: `byte_order`, `byteswap`, `to_byte_order`/`from_byte_order`, `try_load`/`try_store`. See
  `docs/endian.md`.
- `kernel/` (C++20 and newer): bounds-proven loop domains (`proven_index`, `domain`, `blocks`/`tail`, `pairs`,
  `windows`, `strided`) and the opt-in `RELOCO_KERNEL_CHECKS` inner-loop verification levels, with per-level inline
  namespaces. See `docs/kernel/README.md`.
- `kernel/view/`: rank-N `tensor_view` with dynamic/static strides, `try_make_tensor` (overflow-checked, rejects
  aliasing mutable views), `try_make_contiguous_tensor`, `lane_traits`. See `docs/kernel/views.md`.
- `reloco::kernel` binding layer (C++20+): `try_bind`, `RELOCO_KERNEL_BIND`, `with_bound`, `bound`, `bound_span` and
  `allow_alias` prove once that several spans are long enough and do not alias, so hot loops index them without
  checks. Also `span::unchecked_subspan`. See `docs/kernel/bind.md`.
- `benchmarks/kernel/`, `scripts/check-kernel-codegen.sh` (ctest `KernelCodegen`) and the opt-in
  `JPLCZ_RELOCO_BUILD_BENCHMARKS`: assembly check and timings showing the bound loop matches the unchecked one. See
  `docs/kernel/benchmarks.md`.
- `kernel/algo/`: core algorithms with one-time length and aliasing checks: `fill`, `try_copy`, `try_transform`,
  `transform_in_place`, `try_zip_transform`, `reduce`, `try_sum`, `try_dot`, `try_min`/`try_max`,
  `try_argmin`/`try_argmax`, `try_inclusive_scan`/`try_exclusive_scan`. Each has a fully checked scalar twin in `kernel::reference` for audits. See
  `docs/kernel/algorithms.md`.
- `kernel/project/`: zero-allocation `try_slice`, `try_index`, `try_row`, `try_column`, `try_tile` and `transpose` of a
  `tensor_view`. See `docs/kernel/projections.md`.
- `span::unchecked_at` / `array::unchecked_at`: element access with no check in any build mode, for loops whose
  index range was proven once. See `docs/hardened-containers.md`.

### Fixed

- Clang 18 crash instantiating `string_ops_base`: `[[clang::lifetimebound]]` on its variadic member templates is now omitted on Clang older than 19.
- MSVC: `detail::visit_result` in `tuple.hpp` is SFINAE-friendly.
- `-Wattributes` when compiling `reloco_compile.hpp` with GCC: `basic_string_view<char>` is now explicitly instantiated before the headers that use it.

## v0.4.5

### Breaking

- The iterator source function `reloco::once(value)` is now `reloco::once_item(value)`. It clashed with the
  `reloco::once` class (`once.hpp`) whenever both headers were included in one translation unit.

### Added

- `byte_like.hpp`: `is_byte_like_v<T>`.
- `span`: `cast_to<U>()`, `unsafe_cast_to<U>()`, `try_cast_to<U>()`, `as_chars()`, `as_uint8()`,
  `as_writable_bytes()`, `position()`, `position_if()`, `try_map_to()`.
- `string_view`: implicit conversion from `span<CharT>`, `from_bytes()`, `as_span()`, `as_bytes()`, `as_uint8()`.
- `string` family: `try_append_all`, `try_concat`, `try_allocate_concat`, `try_join`, `try_convert_to`.
- Vectors: `try_insert_span`, `try_erase_range`, `try_swap_remove`, `truncate`, `try_convert_to`, `try_split_off`.
- Deques: `try_append(span)` / `try_assign(span)` (reject spans aliasing the ring storage), `try_create_from` /
  `try_allocate_from`.
- `boxed_slice::try_from_vector` accepts any vector flavour; `boxed_slice::try_convert_to`.
- Sized and span-based factories: `try_create_sized`, `try_create_from`, `try_to_vector`, `try_to_string`.

### Fixed

- `vector::retain` / `dedup_by` did not compile when instantiated.

See `docs/fallible-construction.md` for the new construction and conversion helpers.
