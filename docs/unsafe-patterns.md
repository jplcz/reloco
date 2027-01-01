# Unsafe patterns

The mistakes behind critical bugs in C and C++ are few, and they repeat. This page lists them: what goes
wrong, a public vulnerability of the kind, and what stops the pattern in code that uses reloco. Each
answer in the *Stopped by* column was tried on a small example.

How common they are: in the [CWE Top 25 of 2025][top25], out-of-bounds write is 5th, use after free 7th,
out-of-bounds read 8th, null dereference 13th, and three more entries are buffer overflows. Among the
weaknesses with [known exploited vulnerabilities][kev], use after free is 2nd and out-of-bounds write 3rd.

How to read the tables:

- **unsafe**, **borrow**, **uninit**, **index**, **surprise**, **send-sync**, **atomic-context** are checks
  of [`reloco-tidy`](reloco-tidy.md), with the [rule](reloco-tidy-rules.md) in brackets.
- "unsafe" means that the code does not pass outside `RELOCO_UNSAFE("reason")`. Inside, a person has to
  check it, as in Rust. "Also in unsafe code" marks the checks that go on there.
- **run time** means that reloco's types stop the program, or return an error, before memory is touched.
- A vulnerability is named as an example of the kind of mistake. It does not mean that the check was run
  on that program.

## Lengths and bounds

| Pattern | What goes wrong | CWE | Example | Stopped by |
|---|---|---|---|---|
| `memcpy(to, from, len)` with a `len` from the message | Reads or writes past the buffer | 125, 787, 120 | [CVE-2014-0160][] (Heartbleed), [CVE-2022-23093][] (ping) | unsafe (C14); `span::copy_from` compares the lengths at run time |
| `p[i]`, `v[i]`, `*it` without a check | Out-of-bounds access | 125, 787 | [CVE-2021-4034][] (pkexec) | unsafe (C14, S2); `array` and `span` check at run time |
| `i < 8 ? t[i] : 0` with a signed `i` | A negative index passes | 129, 839 | [CVE-2013-2094][] (Linux perf) | index (C20), also in unsafe code |
| `for (i = 0; i <= v.size(); ++i)` | One element too many | 193 | [CVE-2021-3156][] (sudo) | surprise (P2); run time |
| `v[i] != 0 && i < v.size()` | The element is read before the question | 125 | | surprise (P2), also in unsafe code; run time |
| `for (unsigned i = n; i >= 0; --i)` | Always true: the loop never ends | 835 | | surprise (P2) |
| `for (at = 0; at != size; at += n)`, `if (at == size) break;` | A step over the end, and the loop goes on behind it | 835, 125 | | surprise (P2), also in unsafe code; write `<` |
| `room - used > 0` with unsigned numbers | True also if `used` is larger | 191 | | surprise (P2) |
| `len > limit - used` | The difference wraps, and any length passes | 191 | [CVE-2022-0185][] (Linux), [CVE-2021-31956][] (NTFS) | surprise (P2), if nothing was compared before |
| `v[first + find(x)]`, where `find` returns `SIZE_MAX` or -1 for none | The sum wraps to the element before, and the check of the index passes | 253, 393, 823 | | surprise (P8), also in unsafe code; return `optional<size_t>` |
| `if (n < 4) skip(n - 4)` | By its own condition always a very large number | 191 | | surprise (P8) |
| `memcpy(to, from + 12, len - 12)` of a message shorter than its header | The difference wraps, and is a length near the greatest one | 191, 125, 787 | [CVE-2026-160782][] (NXDNGateway), [CVE-2026-88833][] (BusyBox udhcpc), [CVE-2026-7423][] (FreeRTOS), [CVE-2026-67298][] (FreeRDP) | unsafe (C14), and surprise (P9) also in unsafe code; run time with `span` |
| `sizeof(header) - a->len` | The two sides the wrong way round | 191 | [CVE-2026-63868][] (Linux GARP) | surprise (P9), in unsafe code; run time with `span` |
| `all[count - 1]` of none | The element before the first one | 129, 191 | [CVE-2025-38146][] (Linux openvswitch) | surprise (P9), in unsafe code; run time with `span` |
| `len - 1 - start >= want` | True for a message that is too short | 191 | [CVE-2026-74671][] (Linux IMA) | surprise (P9), if nothing was compared before |
| `uint16_t n = callback(..)`, where the error is -5 | The error is a length of 65531 | 195, 253 | [CVE-2026-113781][] (ESP-IDF), [CVE-2026-54616][] (NanaZip) | surprise (P9), if the body of the function is seen |
| `uint8_t at = free_slot(); if (at < 0)`, where -1 is none | It is 255, and never below 0 | 197, 570 | [CVE-2026-93670][] (Zephyr I3C) | surprise (P9) |
| `parts[d.part]` where `part` is still -1 | The element before the first one | 129, 824 | [CVE-2026-97423][] (Linux CXL) | surprise (P9), except in the class itself |
| `for (; i < n; ++i) if (..) break;`, then `a[i]` | Nothing was found, and `i` is `n` | 129, 125 | | surprise (P9) |
| `1U << countr_zero(mask)`, `1 << (ffs(size) - 1)` of 0 | A shift by all bits, or by -1 | 1335 | [CVE-2026-98636][] (squashfs), [CVE-2026-98135][] (NTFS) | surprise (P9) |
| `o.size *= 2; p = realloc(o.all, o.size); if (!p) return;` | The object says that it has room, and has none | 787, 190 | [CVE-2024-45492][] (Expat), [CVE-2021-46143][] (Expat) | surprise (P10) |
| `n = strlen(b); strcat(b, x); if (room - n < ..)` | `n` is the length from before | 787, 121 | [CVE-2017-9047][] (libxml2), [CVE-2025-24928][] (libxml2) | surprise (P10), in unsafe code |
| `at += length_of[text[at]]` with a 0 in the table | The loop never ends | 835 | [CVE-2021-42260][] (TinyXML), [CVE-2020-7595][] (libxml2) | surprise (P10) |
| `if (room < name_length + prefix_length + 2)` with lengths as `int` | The sum of long ones is negative | 190, 787 | [CVE-2025-6021][] (libxml2) | surprise (P10) |
| `if (n <= 32) x << n` | A shift by all bits is undefined | 1335, 758 | | surprise (P8) |
| `i <= 8 ? a[i] : 0` of 8 elements | One element too many | 193, 125 | | index (C20), also in unsafe code; run time |
| `v.size() - 1` with an empty `v` | A very large number | 191 | | surprise (P2), in a comparison |
| `if (at + n <= size)`, `size_t end = at + n;` | The sum wraps, and the check passes | 190, 787 | | index (C20), also in unsafe code, unless the values show that it fits |
| `w * h * 4` in 32 bits, then a size | The buffer is too small | 190, 680 | [CVE-2015-1538][] (Stagefright), [CVE-2018-14634][] (Linux) | index (C20), if it is widened to 64 bits |
| `at += 4 + len` with a 32-bit `len` | `len` of 0xFFFFFFFC adds 0, and the loop never ends | 190, 835 | | index (C20), also in templates that nothing uses |
| `malloc(n * sizeof(T))` | The same, in 64 bits | 190, 680 | [CVE-2021-22156][] (QNX `calloc`) | unsafe (C10), and index (C20) also in unsafe code; reloco's containers check the product |
| `(n + a - 1) & ~(a - 1)`, `(n + a - 1) / a * a` | Near the greatest number it is 0: a tiny block for a huge request | 190, 131 | | index (C20), also in unsafe code; `checked_next_multiple_of` |
| `int n = size;`, `uint8_t n = len - 8;` | The value is cut, and the check was of another one | 197, 681 | [CVE-2021-33909][] (Linux seq_file) | surprise (P2) |
| `static_cast<uint16_t>(size)` that does not fit | As above, but written out | 197 | | index (C20), after a check that lets more pass than fits; `reloco::try_from` checks it |
| `uint64_t mask = 1 << n` | The shift is done in 32 bits | 190 | | surprise (P2) |
| `std::copy(a.begin(), a.end(), b.begin())`, `copy_n`, `fill_n`, three-iterator `equal` | Nothing knows how long `b` is | 787, 125 | | unsafe (S2) |
| `sort(a.begin(), b.end())` | The range has no end | 125, 787 | | unsafe (S2) |
| `string_view("abc", 9)`, `string(nullptr)` | Reads past the literal, or at null | 125, 476 | | unsafe (S2) |
| `reloco::span(p, n)`, `string_view(p, n)` from any pointer | The length is only a claim | 125, 787 | | unsafe (S2), as for the `std` ones |
| `strcpy`, `sprintf`, C arrays | No length at all | 120, 121, 122 | [CVE-2020-8597][] (pppd) | unsafe (C14) |
| `at += snprintf(p + at, n - at, ..)` | It returns the length that the text would have had, and the next write is past the end | 787, 252 | [CVE-2018-1000140][] (librelp) | surprise (P3) where it is added at once, also in unsafe code; unsafe (C14) |
| `size_t n = read(..)`, `at += recv(..)`, `b[n] = 0` | -1 for an error becomes the greatest length, or the byte before the buffer | 253, 195, 787 | | surprise (P4), also in unsafe code |
| `n = read(fd, b, sizeof(b)); b[n] = 0;`, `malloc(strlen(s))` | One byte past the end if it is full | 193, 131 | | surprise (P4), also in unsafe code |
| `strncat(b, s, sizeof(b))`, `strncpy(b, s, sizeof(b))` | Counts what is added; no 0 at the end | 787, 170 | | surprise (P4), also in unsafe code |
| `line[strlen(line) - 1]` of an empty line | The byte before the text | 125, 787 | | surprise (P4), also in unsafe code |
| `a + b < a` with signed numbers, `p + n < p` | The compiler may leave the question out | 190, 758 | | surprise (P5), also in unsafe code; `checked_add` |
| `-x`, `abs(x)` of the least number | There is no such positive number | 190 | | surprise (P5), where it becomes unsigned |
| `x >> (32 - n)` with an `n` of 0 | A shift by all bits is undefined | 758 | | surprise (P5) in rotations and masks; `rotate_left`, `low_bits` |
| `for (uint8_t i = 0; i < n; ++i)` | Starts again at 0, and never ends | 835, 197 | | surprise (P5) for 8 and 16 bits |
| `v.reserve(n); v[i] = x;` | There is room, but no element | 787 | | surprise (P5), also in unsafe code |
| `string_view::data()` for a function that reads up to a 0 | Reads on to the next 0 in memory | 170, 125 | | unsafe (C14). In unsafe code: nothing yet |
| `p + n * sizeof(T)` | Scaled twice | 468 | | unsafe (C14); in unsafe code, `bugprone-sizeof-expression` of clang-tidy |
| Off by some bytes in a parser with raw pointers | Writes past a table | 787, 122 | [CVE-2023-4863][] (libwebp), [CVE-2022-3602][] (OpenSSL), [CVE-2021-22555][] (Linux) | unsafe (C14); run time with `span` |

## Lifetime and ownership

| Pattern | What goes wrong | CWE | Example | Stopped by |
|---|---|---|---|---|
| A pointer, view or iterator used after the owner changed or died | Use after free | 416 | [CVE-2019-5786][] (Chrome) | borrow (B1, B3) |
| `for (x : v) v.push_back(x)` | The loop walks freed memory | 416 | | borrow (B1) |
| Returning a view of a local | Use after return | 562 | | borrow (B4) |
| Two owners, or `delete` on two paths | Double free | 415 | [CVE-2019-11932][] (GIF in WhatsApp), [CVE-2024-1086][] (nf_tables) | unsafe (C10), borrow (D2, D3) |
| A reference count changed by hand, and missed on an error path | Freed while in use, or the count wraps | 911, 416 | [CVE-2016-0728][] (Linux keyrings) | unsafe (C10) for what is released by hand; `rc` and `shared_ptr` count |
| Use after a move | An empty or half-empty object | 416, 664 | | borrow (B5), with `.take()` as advice |
| A moved optional that a destructor still finds full | The resource is released twice | 415 | | surprise (P1) |
| `p.release();` | A leak | 401 | | surprise (P3) |
| `unique_ptr<T>(new T[n])`, `shared_ptr<T>(this)`, two owners of one `p` | The wrong delete, or two of them | 762, 415 | | surprise (P5), also in unsafe code |
| `string::try_create(s)`, `vector<T> out;` in a function that was given an allocator | Memory from the default one: an arena does not free it, and the limit of a pool does not hold | 770 | | surprise (P7) |
| `p = realloc(p, n)` | The old block is lost if there is no memory | 401 | | unsafe (C10); in unsafe code, `bugprone-suspicious-realloc-usage` of clang-tidy |
| An object that is freed, and still in a table | Use after free | 416 | [CVE-2022-2588][] (Linux route4) | borrow (B1) for a table of borrows; unsafe (C10) for one of raw pointers, to be checked by a person |
| Memory that user space still maps is freed | Use after free across a boundary | 416 | [CVE-2024-0582][] (io_uring) | nothing: no analyzer of one program sees the other side |

## Types and values

| Pattern | What goes wrong | CWE | Example | Stopped by |
|---|---|---|---|---|
| `static_cast<derived &>(base)`, `reinterpret_cast`, a union read as another member | Type confusion | 843 | [CVE-2023-0286][] (OpenSSL) | unsafe (C14); `variant` and `any` ask first |
| `*reinterpret_cast<const uint32_t *>(bytes)` | Alignment and aliasing | 704, 843 | | unsafe (C14); `byte_cursor` reads it byte by byte. In unsafe code: nothing yet |
| A variable or field that is not set on every path | Old memory is used or sent | 457, 908, 200 | [CVE-2022-0847][] (Dirty Pipe) | uninit (C15) for locals |
| A struct sent as its bytes, with padding | Old memory goes out between the members | 200 | [CVE-2022-49788][], [CVE-2016-4569][] (Linux) | surprise (P3) for `as_bytes()`; `memcpy` from the struct is unsafe (C14), and not looked at in unsafe code |
| `p->x` first, `if (!p)` after | The compiler may drop the question | 476 | [CVE-2009-1897][] (Linux tun) | surprise (P3), also in unsafe code |
| `char r = memcmp(a, b, n);` | A difference becomes 0, which means equal | 197, 697 | [CVE-2012-2122][] (MySQL login) | surprise (P2) |
| `bool ok = verify(...)` that returns -1 on an error | An error counts as success | 253, 697 | [CVE-2008-5077][] (OpenSSL) | surprise (P2) where a bool is kept or returned; not in `if (verify(...))` |
| `if (s.find(x))`, `bool same = a.compare(b)` | True means the opposite | 253, 697 | | surprise (P2) |
| `strncmp(answer, secret, strlen(answer))` | An empty answer is right | 187, 287 | [CVE-2017-5689][] (Intel AMT) | surprise (P4), also in unsafe code; `==` of spans compares the lengths |
| `mmap(..) == NULL`, `if (!fd)`, `pthread_..() < 0` | The error has another number, and is not seen | 253 | | surprise (P4), also in unsafe code |
| `setuid(user);` | It fails, and the program goes on as root | 252, 273 | [CVE-2010-3316][] (PAM), [CVE-2014-0470][] (Super) | surprise (P4), also in unsafe code |
| `x != 1 \|\| x != 2`, `x == 1 \|\| 2`, `if (f \| 4)`, `(f & 3) == 4` | The check always passes, or never | 570, 571 | | surprise (P5), also in unsafe code |
| `x % 2 == 1` with a negative `x` | The rest is -1 | 682 | | surprise (P5) |
| `memcmp(&a, &b, sizeof(a))` of structs with padding | Equal objects differ | 697 | | surprise (P4), also in unsafe code |
| A result that nobody looks at | The failure goes on | 252 | | `result` is `[[nodiscard]]`; surprise (P1) for some of the standard library |
| `isalpha(c)` with a plain `char` | Reads before a table | 125 | | surprise (P3) |
| `static_cast<uint32_t>(c) << 8` with a plain `char` | From 0x80 on it is 0xFFFFFF.. | 194 | [CVE-2003-0161][] (Sendmail) | surprise (P2), also in unsafe code |
| `char c = getchar()`, then `c == EOF` | The end is missed, or found in the middle | 197 | | surprise (P2) for the conversion that nobody wrote |
| `sort` with `<=` | The algorithm runs off the end | 125, 787 | | surprise (P3) |
| `a.x < b.x \|\| a.y < b.y` as an order | The same | 125, 787 | | surprise (P5) |

## Threads

| Pattern | What goes wrong | CWE | Example | Stopped by |
|---|---|---|---|---|
| Data shared without a lock | A race | 362 | [CVE-2016-5195][] (Dirty COW) | send-sync (T1), unsafe for mutable globals |
| A length read twice from memory that others write | The second value was never checked | 367 | [CVE-2016-6516][] (Linux ioctl) | index (C20) for `volatile`; `volatile_cell::get` gives one copy to check and use |
| `lock()` with a return before `unlock()` | Locked for ever | 667 | | surprise (P3); reloco's locks hand out a guard |
| `lock_guard<mutex>{m};` | Unlocked at once | 667 | | surprise (P1) |
| `a = a + 1` on an atomic | A lost update | 362 | | surprise (P3) |
| `if (!ready) { lock; if (!ready) ..` with a plain `ready` | Another thread sees it before the object | 609 | | surprise (P5); an atomic, or `once_flag` |
| `fetch_sub(1, relaxed) == 1`, then `delete` | Destroyed before the writes of others arrive | 416, 362 | | surprise (P5) |
| `while (!a.compare_exchange_strong(expected, 1));` | The second try expects what it has found, and two threads get the lock | 667 | | surprise (P5) |
| Work in a signal handler or interrupt that may not be done there | A half-changed heap | 364, 479 | [CVE-2024-6387][] (OpenSSH) | atomic-context (T3) for what may sleep; `bugprone-signal-handler` of clang-tidy for signal handlers |
| A thread that uses a local of its creator | Use after return | 416, 562 | | borrow (T2) |

## Resources

| Pattern | What goes wrong | CWE | Example | Stopped by |
|---|---|---|---|---|
| Recursion as deep as the input says | The stack runs out | 674 | [CVE-2022-25313][] (Expat) | `misc-no-recursion` of clang-tidy, which is on for reloco itself; its readers have a limited stack of their own |
| `char b[n];` and `alloca(n)` | The stack pointer jumps over the guard page | 770, 789 | [CVE-2018-16864][] (journald) | unsafe (C10, C12). In unsafe code: `-Wvla` of the compiler, for the array |
| `printf(text)` with a text from outside | Reads and writes through `%n` | 134 | [CVE-2012-0809][] (sudo) | unsafe (C14); microfmt has no `%n`, and checks its format strings |
| `system(command)` | Runs what the input says | 78 | | unsafe (C14); a command line is not checked |
| `if (access(name) == 0) open(name)`, `tmpnam` | The name means another file by then | 367, 377 | | surprise (P4), also in unsafe code |
| `memset(key, 0, sizeof(key)); }` | The compiler leaves it out | 14 | | surprise (P5), also in unsafe code; `secure_wipe` |
| A size from the message, passed to `reserve` | All memory is taken by a few bytes | 789 | | nothing: compare it with what is left of the input; an allocator with a limit stops it |
| A loop that moves on by a length from the message, which is 0 | It never ends | 835 | | nothing: ask for progress in each step, and [fuzz](fuzzing.md) the reader |

## What no memory checker sees

The four leading entries of the CWE Top 25 are cross-site scripting, SQL injection, cross-site request
forgery and missing authorization. They are mistakes of meaning, and code in Rust has them, too. So has
the copied line that skipped the signature check in [CVE-2014-1266][]. Tests, reviews and
[fuzzing](fuzzing.md) are for those.

Some more that no check here finds:

| Pattern | What goes wrong | CWE | Example | What to use |
|---|---|---|---|---|
| An error code of a check that its caller does not tell from another answer | The check counts as passed | 390, 697 | [CVE-2025-26465][] (OpenSSH) | `result<T>`, which has no number for an error |
| Two passes that count differently | The second one writes past what the first has asked for | 787 | [CVE-2024-53104][] (Linux uvcvideo) | One pass, or a container that grows; at run time `span` stops it |
| A number read with `rand()` for a key | It can be guessed | 338 | [CVE-2008-0166][] (Debian OpenSSL) | The system's random numbers; `misc-predictable-rand` of clang-tidy |
| A secret compared by `==` or `memcmp` | The time tells how much was right | 208 | | `secret::ct_eq` |
| An index that is checked, and used before the check has ended | The processor reads ahead | 1037 | [CVE-2017-5753][] (Spectre) | `nospec::sanitize` after the check |
| Names from the input as keys of a table with a known hash | All of them land in one bucket | 407 | | `keyed_hash<T>` as the hash functor |

## Sizes: which function to use

The compiler proves many sums safe: `size()` of a container is at most half of the address space, and a comparison
before limits what comes after. Where it cannot, `reloco-index` asks for one of these:

| The result is | Write |
|---|---|
| the size of an allocation, or an offset | `checked_add`, `checked_mul`, and return the error |
| compared with a limit, and nothing else | `saturating_sum(at, n) <= size`, `saturating_product(w, h)` |
| a part of a span | `subspan(at, n)`, `nth_chunk(i, size)`, `skip_chunks(n, size)`, `first_chunks(n, size)`, which check |
| rounded up to an alignment | `checked_next_multiple_of`; `next_multiple_of` stops the program, `saturating_next_multiple_of` is for comparing |
| meant to wrap: sequence numbers, checksums, addresses | `wrapping_add`, `wrapping_mul` |

`reloco-index.Strict: true` also reports sums whose parts are the object's own members, which a class usually keeps in
range.

## What is missing

- A division by a number that may be 0 is reported only with `reloco-surprise.Strict: true`: mostly it is known not to be.
- The other side of a boundary: memory that another program, a device or a guest still uses.
- A length read twice from shared memory that is not `volatile`.
- Recursion without a limit is not an error by itself. `clang-tidy --checks=misc-no-recursion` finds where to look,
  and a `NOLINTNEXTLINE` with the reason says where it is limited.

[top25]: https://cwe.mitre.org/top25/archive/2025/2025_top25_list.html
[kev]: https://cwe.mitre.org/top25/archive/2025/2025_kev_list.html
[CVE-2003-0161]: https://www.cve.org/CVERecord?id=CVE-2003-0161
[CVE-2008-0166]: https://www.cve.org/CVERecord?id=CVE-2008-0166
[CVE-2008-5077]: https://www.cve.org/CVERecord?id=CVE-2008-5077
[CVE-2009-1897]: https://www.cve.org/CVERecord?id=CVE-2009-1897
[CVE-2010-3316]: https://www.cve.org/CVERecord?id=CVE-2010-3316
[CVE-2012-0809]: https://www.cve.org/CVERecord?id=CVE-2012-0809
[CVE-2012-2122]: https://www.cve.org/CVERecord?id=CVE-2012-2122
[CVE-2013-2094]: https://www.cve.org/CVERecord?id=CVE-2013-2094
[CVE-2014-0160]: https://www.cve.org/CVERecord?id=CVE-2014-0160
[CVE-2014-0470]: https://www.cve.org/CVERecord?id=CVE-2014-0470
[CVE-2014-1266]: https://www.cve.org/CVERecord?id=CVE-2014-1266
[CVE-2015-1538]: https://www.cve.org/CVERecord?id=CVE-2015-1538
[CVE-2016-0728]: https://www.cve.org/CVERecord?id=CVE-2016-0728
[CVE-2016-4569]: https://www.cve.org/CVERecord?id=CVE-2016-4569
[CVE-2016-5195]: https://www.cve.org/CVERecord?id=CVE-2016-5195
[CVE-2016-6516]: https://www.cve.org/CVERecord?id=CVE-2016-6516
[CVE-2017-5689]: https://www.cve.org/CVERecord?id=CVE-2017-5689
[CVE-2017-5753]: https://www.cve.org/CVERecord?id=CVE-2017-5753
[CVE-2017-9047]: https://www.cve.org/CVERecord?id=CVE-2017-9047
[CVE-2018-14634]: https://www.cve.org/CVERecord?id=CVE-2018-14634
[CVE-2018-16864]: https://www.cve.org/CVERecord?id=CVE-2018-16864
[CVE-2018-1000140]: https://www.cve.org/CVERecord?id=CVE-2018-1000140
[CVE-2019-5786]: https://www.cve.org/CVERecord?id=CVE-2019-5786
[CVE-2019-11932]: https://www.cve.org/CVERecord?id=CVE-2019-11932
[CVE-2020-7595]: https://www.cve.org/CVERecord?id=CVE-2020-7595
[CVE-2020-8597]: https://www.cve.org/CVERecord?id=CVE-2020-8597
[CVE-2021-3156]: https://www.cve.org/CVERecord?id=CVE-2021-3156
[CVE-2021-4034]: https://www.cve.org/CVERecord?id=CVE-2021-4034
[CVE-2021-22156]: https://www.cve.org/CVERecord?id=CVE-2021-22156
[CVE-2021-22555]: https://www.cve.org/CVERecord?id=CVE-2021-22555
[CVE-2021-31956]: https://www.cve.org/CVERecord?id=CVE-2021-31956
[CVE-2021-33909]: https://www.cve.org/CVERecord?id=CVE-2021-33909
[CVE-2021-42260]: https://www.cve.org/CVERecord?id=CVE-2021-42260
[CVE-2021-46143]: https://www.cve.org/CVERecord?id=CVE-2021-46143
[CVE-2022-0185]: https://www.cve.org/CVERecord?id=CVE-2022-0185
[CVE-2022-0847]: https://www.cve.org/CVERecord?id=CVE-2022-0847
[CVE-2022-2588]: https://www.cve.org/CVERecord?id=CVE-2022-2588
[CVE-2022-3602]: https://www.cve.org/CVERecord?id=CVE-2022-3602
[CVE-2022-23093]: https://www.cve.org/CVERecord?id=CVE-2022-23093
[CVE-2022-25313]: https://www.cve.org/CVERecord?id=CVE-2022-25313
[CVE-2022-49788]: https://www.cve.org/CVERecord?id=CVE-2022-49788
[CVE-2023-0286]: https://www.cve.org/CVERecord?id=CVE-2023-0286
[CVE-2023-4863]: https://www.cve.org/CVERecord?id=CVE-2023-4863
[CVE-2024-0582]: https://www.cve.org/CVERecord?id=CVE-2024-0582
[CVE-2024-1086]: https://www.cve.org/CVERecord?id=CVE-2024-1086
[CVE-2024-6387]: https://www.cve.org/CVERecord?id=CVE-2024-6387
[CVE-2024-45492]: https://www.cve.org/CVERecord?id=CVE-2024-45492
[CVE-2024-53104]: https://www.cve.org/CVERecord?id=CVE-2024-53104
[CVE-2025-6021]: https://www.cve.org/CVERecord?id=CVE-2025-6021
[CVE-2025-24928]: https://www.cve.org/CVERecord?id=CVE-2025-24928
[CVE-2025-26465]: https://www.cve.org/CVERecord?id=CVE-2025-26465
[CVE-2025-38146]: https://www.cve.org/CVERecord?id=CVE-2025-38146
[CVE-2026-7423]: https://www.cve.org/CVERecord?id=CVE-2026-7423
[CVE-2026-54616]: https://www.cve.org/CVERecord?id=CVE-2026-54616
[CVE-2026-63868]: https://www.cve.org/CVERecord?id=CVE-2026-63868
[CVE-2026-67298]: https://www.cve.org/CVERecord?id=CVE-2026-67298
[CVE-2026-74671]: https://www.cve.org/CVERecord?id=CVE-2026-74671
[CVE-2026-88833]: https://www.cve.org/CVERecord?id=CVE-2026-88833
[CVE-2026-93670]: https://www.cve.org/CVERecord?id=CVE-2026-93670
[CVE-2026-97423]: https://www.cve.org/CVERecord?id=CVE-2026-97423
[CVE-2026-98135]: https://www.cve.org/CVERecord?id=CVE-2026-98135
[CVE-2026-98636]: https://www.cve.org/CVERecord?id=CVE-2026-98636
[CVE-2026-113781]: https://www.cve.org/CVERecord?id=CVE-2026-113781
[CVE-2026-160782]: https://www.cve.org/CVERecord?id=CVE-2026-160782
