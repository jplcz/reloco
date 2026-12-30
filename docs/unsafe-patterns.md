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
| `len > limit - used` | The difference wraps, and any length passes | 191 | [CVE-2022-0185][] (Linux), [CVE-2021-31956][] (NTFS) | surprise (P2), if nothing was compared before |
| `v.size() - 1` with an empty `v` | A very large number | 191 | | surprise (P2), in a comparison |
| `if (at + n <= size)`, `size_t end = at + n;` | The sum wraps, and the check passes | 190, 787 | | index (C20), also in unsafe code, unless the values show that it fits |
| `w * h * 4` in 32 bits, then a size | The buffer is too small | 190, 680 | [CVE-2015-1538][] (Stagefright), [CVE-2018-14634][] (Linux) | index (C20), if it is widened to 64 bits |
| `malloc(n * sizeof(T))` | The same, in 64 bits | 190, 680 | [CVE-2021-22156][] (QNX `calloc`) | unsafe (C10), and index (C20) also in unsafe code; reloco's containers check the product |
| `int n = size;`, `uint8_t n = len - 8;` | The value is cut, and the check was of another one | 197, 681 | [CVE-2021-33909][] (Linux seq_file) | surprise (P2) |
| `static_cast<uint16_t>(size)` that does not fit | As above, but written out | 197 | | index (C20), after a check that lets more pass than fits; `reloco::try_from` checks it |
| `uint64_t mask = 1 << n` | The shift is done in 32 bits | 190 | | surprise (P2) |
| `std::copy(a.begin(), a.end(), b.begin())`, `copy_n`, `fill_n`, three-iterator `equal` | Nothing knows how long `b` is | 787, 125 | | unsafe (S2) |
| `sort(a.begin(), b.end())` | The range has no end | 125, 787 | | unsafe (S2) |
| `string_view("abc", 9)`, `string(nullptr)` | Reads past the literal, or at null | 125, 476 | | unsafe (S2) |
| `reloco::span(p, n)`, `string_view(p, n)` from any pointer | The length is only a claim | 125, 787 | | unsafe (S2), as for the `std` ones |
| `strcpy`, `sprintf`, C arrays | No length at all | 120, 121, 122 | [CVE-2020-8597][] (pppd) | unsafe (C14) |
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
| Memory that user space still maps is freed | Use after free across a boundary | 416 | [CVE-2024-0582][] (io_uring) | nothing: no analyzer of one program sees the other side |

## Types and values

| Pattern | What goes wrong | CWE | Example | Stopped by |
|---|---|---|---|---|
| `static_cast<derived &>(base)`, `reinterpret_cast`, a union read as another member | Type confusion | 843 | [CVE-2023-0286][] (OpenSSL) | unsafe (C14); `variant` and `any` ask first |
| `*reinterpret_cast<const uint32_t *>(bytes)` | Alignment and aliasing | 704, 843 | | unsafe (C14); `byte_cursor` reads it byte by byte. In unsafe code: nothing yet |
| A variable or field that is not set on every path | Old memory is used or sent | 457, 908, 200 | [CVE-2022-0847][] (Dirty Pipe) | uninit (C15) for locals |
| `p->x` first, `if (!p)` after | The compiler may drop the question | 476 | [CVE-2009-1897][] (Linux tun) | surprise (P3), also in unsafe code |
| `char r = memcmp(a, b, n);` | A difference becomes 0, which means equal | 197, 697 | [CVE-2012-2122][] (MySQL login) | surprise (P2) |
| `bool ok = verify(...)` that returns -1 on an error | An error counts as success | 253, 697 | [CVE-2008-5077][] (OpenSSL) | surprise (P2) where a bool is kept or returned; not in `if (verify(...))` |
| `if (s.find(x))`, `bool same = a.compare(b)` | True means the opposite | 253, 697 | | surprise (P2) |
| A result that nobody looks at | The failure goes on | 252 | | `result` is `[[nodiscard]]`; surprise (P1) for some of the standard library |
| `isalpha(c)` with a plain `char` | Reads before a table | 125 | | surprise (P3) |
| `sort` with `<=` | The algorithm runs off the end | 125, 787 | | surprise (P3) |

## Threads

| Pattern | What goes wrong | CWE | Example | Stopped by |
|---|---|---|---|---|
| Data shared without a lock | A race | 362 | [CVE-2016-5195][] (Dirty COW) | send-sync (T1), unsafe for mutable globals |
| A length read twice from memory that others write | The second value was never checked | 367 | [CVE-2016-6516][] (Linux ioctl) | index (C20) for `volatile`; `volatile_cell::get` gives one copy to check and use |
| `lock()` with a return before `unlock()` | Locked for ever | 667 | | surprise (P3); reloco's locks hand out a guard |
| `lock_guard<mutex>{m};` | Unlocked at once | 667 | | surprise (P1) |
| `a = a + 1` on an atomic | A lost update | 362 | | surprise (P3) |
| Work in a signal handler or interrupt that may not be done there | A half-changed heap | 364, 479 | [CVE-2024-6387][] (OpenSSH) | atomic-context (T3) for what may sleep; `bugprone-signal-handler` of clang-tidy for signal handlers |
| A thread that uses a local of its creator | Use after return | 416, 562 | | borrow (T2) |

## Resources

| Pattern | What goes wrong | CWE | Example | Stopped by |
|---|---|---|---|---|
| Recursion as deep as the input says | The stack runs out | 674 | [CVE-2022-25313][] (Expat) | `misc-no-recursion` of clang-tidy lists it, to be read by a person; reloco's own readers limit the depth |
| `char b[n];` and `alloca(n)` | The stack pointer jumps over the guard page | 770, 789 | [CVE-2018-16864][] (journald) | unsafe (C10, C12). In unsafe code: `-Wvla` of the compiler, for the array |
| `printf(text)` with a text from outside | Reads and writes through `%n` | 134 | [CVE-2012-0809][] (sudo) | unsafe (C14); microfmt has no `%n`, and checks its format strings |
| `system(command)` | Runs what the input says | 78 | | unsafe (C14); a command line is not checked |

## What no memory checker sees

The four leading entries of the CWE Top 25 are cross-site scripting, SQL injection, cross-site request
forgery and missing authorization. They are mistakes of meaning, and code in Rust has them, too. So has
the copied line that skipped the signature check in [CVE-2014-1266][]. Tests, reviews and
[fuzzing](fuzzing.md) are for those.

## Sizes: which function to use

The compiler proves many sums safe: `size()` of a container is at most half of the address space, and a comparison
before limits what comes after. Where it cannot, `reloco-index` asks for one of these:

| The result is | Write |
|---|---|
| the size of an allocation, or an offset | `checked_add`, `checked_mul`, and return the error |
| compared with a limit, and nothing else | `saturating_sum(at, n) <= size`, `saturating_product(w, h)` |
| a part of a span | `subspan(at, n)`, `nth_chunk(i, size)`, `skip_chunks(n, size)`, `first_chunks(n, size)`, which check |
| meant to wrap: sequence numbers, checksums, addresses | `wrapping_add`, `wrapping_mul` |

`reloco-index.Strict: true` also reports sums whose parts are the object's own members, which a class usually keeps in
range.

## What is missing

- The other side of a boundary: memory that another program, a device or a guest still uses.
- A length read twice from shared memory that is not `volatile`.
- Recursion without a limit is not an error by itself. `clang-tidy --checks=misc-no-recursion` finds where to look.

[top25]: https://cwe.mitre.org/top25/archive/2025/2025_top25_list.html
[kev]: https://cwe.mitre.org/top25/archive/2025/2025_kev_list.html
[CVE-2008-5077]: https://www.cve.org/CVERecord?id=CVE-2008-5077
[CVE-2009-1897]: https://www.cve.org/CVERecord?id=CVE-2009-1897
[CVE-2012-0809]: https://www.cve.org/CVERecord?id=CVE-2012-0809
[CVE-2012-2122]: https://www.cve.org/CVERecord?id=CVE-2012-2122
[CVE-2013-2094]: https://www.cve.org/CVERecord?id=CVE-2013-2094
[CVE-2014-0160]: https://www.cve.org/CVERecord?id=CVE-2014-0160
[CVE-2014-1266]: https://www.cve.org/CVERecord?id=CVE-2014-1266
[CVE-2015-1538]: https://www.cve.org/CVERecord?id=CVE-2015-1538
[CVE-2016-0728]: https://www.cve.org/CVERecord?id=CVE-2016-0728
[CVE-2016-5195]: https://www.cve.org/CVERecord?id=CVE-2016-5195
[CVE-2016-6516]: https://www.cve.org/CVERecord?id=CVE-2016-6516
[CVE-2018-14634]: https://www.cve.org/CVERecord?id=CVE-2018-14634
[CVE-2018-16864]: https://www.cve.org/CVERecord?id=CVE-2018-16864
[CVE-2019-11932]: https://www.cve.org/CVERecord?id=CVE-2019-11932
[CVE-2019-5786]: https://www.cve.org/CVERecord?id=CVE-2019-5786
[CVE-2020-8597]: https://www.cve.org/CVERecord?id=CVE-2020-8597
[CVE-2021-22156]: https://www.cve.org/CVERecord?id=CVE-2021-22156
[CVE-2021-22555]: https://www.cve.org/CVERecord?id=CVE-2021-22555
[CVE-2021-3156]: https://www.cve.org/CVERecord?id=CVE-2021-3156
[CVE-2021-31956]: https://www.cve.org/CVERecord?id=CVE-2021-31956
[CVE-2021-33909]: https://www.cve.org/CVERecord?id=CVE-2021-33909
[CVE-2021-4034]: https://www.cve.org/CVERecord?id=CVE-2021-4034
[CVE-2022-0185]: https://www.cve.org/CVERecord?id=CVE-2022-0185
[CVE-2022-0847]: https://www.cve.org/CVERecord?id=CVE-2022-0847
[CVE-2022-23093]: https://www.cve.org/CVERecord?id=CVE-2022-23093
[CVE-2022-25313]: https://www.cve.org/CVERecord?id=CVE-2022-25313
[CVE-2022-3602]: https://www.cve.org/CVERecord?id=CVE-2022-3602
[CVE-2023-0286]: https://www.cve.org/CVERecord?id=CVE-2023-0286
[CVE-2023-4863]: https://www.cve.org/CVERecord?id=CVE-2023-4863
[CVE-2024-0582]: https://www.cve.org/CVERecord?id=CVE-2024-0582
[CVE-2024-1086]: https://www.cve.org/CVERecord?id=CVE-2024-1086
[CVE-2024-6387]: https://www.cve.org/CVERecord?id=CVE-2024-6387
