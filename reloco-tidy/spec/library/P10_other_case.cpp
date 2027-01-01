// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause
// Rule P10: what happens in the other case: without memory, after the text grew, with input nobody thought of. Each of
// these was in a parser of XML, most of them several times.
//
//  * `p = malloc(n); p[0] = ..`: there may be no memory, and nobody asked.
//  * `o.size *= 2; p = realloc(o.all, o.size); if (!p) return;`: the object says that it has room, and has none. The
//    next one who uses it writes past the end.
//  * `n = strlen(b); strcat(b, x); if (room - n < ..)`: n is the length from before.
//  * `while (at < size) at += length_of[text[at]]` with a 0 in the table, or a step that stays 0 in a case that has no
//    branch: the loop never ends.
//  * `if (room < name_length + prefix_length + 2)` with lengths as int: the sum of long ones is negative.
//  * `if (getentropy(b, n)) return true;`: 0 means that it worked.
//
// Rust:      `Vec::try_reserve` changes nothing if it fails, `String` knows its length, iterators end, `usize`.
// Prevents:  CWE-190, CWE-253, CWE-476, CWE-690, CWE-787, CWE-835. In Expat CVE-2022-22822 to 22827, CVE-2021-46143,
//            CVE-2024-45492 and CVE-2026-56403 (size noted early), CVE-2026-76956 (getentropy), CVE-2026-24515; in
//            libxml2 CVE-2017-9047, CVE-2017-9048 and CVE-2025-24928 (length from before), CVE-2025-6021 (lengths as
//            int), CVE-2020-7595; in TinyXML CVE-2021-42260 (step of 0).
// Derived:   from the order of the statements in one function, and the branches that lead from one to the other.
// Declared:  nothing. That memory was asked for is seen in any condition or call that has the pointer.
// checks: reloco-surprise
#include <reloco/lifetime.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

#if defined(__linux__)
#include <sys/random.h>
#endif

namespace p10 {

using text = const char *;
using room = char *;
using bytes = const unsigned char *;

// case: bad nobody_asked_for_memory
room nobody_asked_for_memory(text from, std::size_t n) {
  RELOCO_UNSAFE("spec") {
    auto *p = static_cast<room>(std::malloc(n + 1));
    std::memcpy(p, from, n); // expect: reloco-surprise
    p[n] = 0;
    return p;
  }
}
// case: bad first_byte_without_asking
room first_byte_without_asking(text from) {
  RELOCO_UNSAFE("spec") {
    auto *p = strdup(from);
    p[0] = 'x'; // expect: reloco-surprise
    return p;
  }
}
// case: good memory_is_asked_for
room memory_is_asked_for(text from, std::size_t n) {
  RELOCO_UNSAFE("spec") {
    auto *p = static_cast<room>(std::malloc(n + 1));
    if (p == nullptr)
      return nullptr;
    std::memcpy(p, from, n);
    p[n] = 0;
    return p;
  }
}
void must(bool good);
// case: good memory_is_asserted
void memory_is_asserted(text from, std::size_t n) {
  RELOCO_UNSAFE("spec") {
    auto *p = static_cast<room>(std::malloc(n));
    must(p != nullptr);
    std::memcpy(p, from, n);
    std::free(p);
  }
}

struct groups {
  RELOCO_UNSAFE("spec") room all = nullptr;
  unsigned size = 0;
  unsigned used = 0;
};

// case: bad size_noted_early
bool size_noted_early(groups &g) {
  RELOCO_UNSAFE("spec") {
    g.size *= 2; // expect: reloco-surprise
    auto *p = static_cast<room>(std::realloc(g.all, g.size));
    if (!p)
      return false;
    g.all = p;
    return true;
  }
}
// case: bad size_noted_in_the_call
bool size_noted_in_the_call(groups &g) {
  RELOCO_UNSAFE("spec") {
    auto *p = static_cast<room>(std::realloc(g.all, g.size += 64)); // expect: reloco-surprise
    if (p == nullptr)
      return false;
    g.all = p;
    return true;
  }
}
// case: good size_noted_afterwards
bool size_noted_afterwards(groups &g) {
  RELOCO_UNSAFE("spec") {
    const unsigned size = g.size * 2;
    auto *p = static_cast<room>(std::realloc(g.all, size));
    if (!p)
      return false;
    g.all = p;
    g.size = size;
    return true;
  }
}
// case: good size_taken_back
bool size_taken_back(groups &g) {
  RELOCO_UNSAFE("spec") {
    g.size *= 2;
    auto *p = static_cast<room>(std::realloc(g.all, g.size));
    if (!p) {
      g.size /= 2;
      return false;
    }
    g.all = p;
    return true;
  }
}
// case: good nobody_else_sees_it
room nobody_else_sees_it(unsigned size) {
  RELOCO_UNSAFE("spec") {
    groups g;
    g.size = size * 2;
    auto *p = static_cast<room>(std::malloc(g.size));
    if (!p)
      return nullptr;
    return p;
  }
}

// case: bad length_from_before
void length_from_before(room b, std::size_t size, text prefix, text name) {
  RELOCO_UNSAFE("spec") {
    const std::size_t n = std::strlen(b);
    if (size - n < 64)
      return;
    if (prefix != nullptr) {
      std::strcat(b, prefix);
    }
    if (size - n < std::strlen(name) + 1) // expect: reloco-surprise
      return;
    std::strcat(b, name);
  }
}
// case: good length_asked_again
void length_asked_again(room b, std::size_t size, text prefix, text name) {
  RELOCO_UNSAFE("spec") {
    std::size_t n = std::strlen(b);
    if (size - n < 64)
      return;
    std::strcat(b, prefix);
    n = std::strlen(b);
    if (size - n < std::strlen(name) + 1)
      return;
    std::strcat(b, name);
  }
}
// case: good one_or_the_other
void one_or_the_other(room b, std::size_t size, text prefix, text name) {
  RELOCO_UNSAFE("spec") {
    const std::size_t n = std::strlen(b);
    if (prefix != nullptr) {
      std::strcat(b, prefix);
      return;
    }
    if (name == nullptr)
      std::strcat(b, "-");
    else if (size - n > std::strlen(name))
      std::strcat(b, name);
  }
}
// case: good from_the_old_end_on
std::size_t from_the_old_end_on(room b, text more) {
  RELOCO_UNSAFE("spec") {
    const std::size_t n = std::strlen(b);
    std::strcat(b, more);
    return std::strlen(b + n);
  }
}

constexpr unsigned char lengths[4] = {0, 1, 2, 3};
constexpr unsigned char steps[4] = {1, 1, 2, 3};

// case: bad step_from_a_table
std::size_t step_from_a_table(bytes s, std::size_t size) {
  std::size_t n = 0;
  RELOCO_UNSAFE("spec") {
    for (std::size_t at = 0; at < size; ++n)
      at += lengths[s[at] >> 6U]; // expect: reloco-surprise
  }
  return n;
}
// case: bad step_without_a_branch
std::size_t step_without_a_branch(bytes s, std::size_t size) {
  std::size_t n = 0;
  std::size_t at = 0;
  RELOCO_UNSAFE("spec") {
    while (at < size) {
      std::size_t step = 0;
      if (s[at] < 0x80)
        step = 1;
      else if (s[at] >= 0xC0)
        step = 2;
      at += step; // expect: reloco-surprise
      ++n;
    }
  }
  return n;
}
// case: good step_of_one_at_least
std::size_t step_of_one_at_least(bytes s, std::size_t size) {
  std::size_t n = 0;
  RELOCO_UNSAFE("spec") {
    for (std::size_t at = 0; at < size; ++n)
      at += steps[s[at] >> 6U];
  }
  return n;
}
// case: good every_branch_steps
std::size_t every_branch_steps(bytes s, std::size_t size) {
  std::size_t n = 0;
  std::size_t at = 0;
  RELOCO_UNSAFE("spec") {
    while (at < size) {
      std::size_t step = 0;
      if (s[at] < 0x80)
        step = 1;
      else if (s[at] >= 0xC0)
        step = 2;
      else
        return 0;
      at += step;
      ++n;
    }
  }
  return n;
}
// case: good step_is_asked
std::size_t step_is_asked(bytes s, std::size_t size) {
  std::size_t at = 0;
  RELOCO_UNSAFE("spec") {
    while (at < size) {
      const std::size_t step = lengths[s[at] >> 6U];
      if (step == 0)
        break;
      at += step;
    }
  }
  return at;
}

// case: bad lengths_as_int
room lengths_as_int(room memory, int size, text prefix, text name) {
  RELOCO_UNSAFE("spec") {
    const int n = static_cast<int>(std::strlen(name));
    const int p = static_cast<int>(std::strlen(prefix));
    if (size < n + p + 2) // expect: reloco-surprise
      return nullptr;
    std::strcpy(memory, prefix);
    return memory;
  }
}
// case: good lengths_as_size
room lengths_as_size(room memory, std::size_t size, text prefix, text name) {
  RELOCO_UNSAFE("spec") {
    if (size < std::strlen(name) + std::strlen(prefix) + 2)
      return nullptr;
    std::strcpy(memory, prefix);
    return memory;
  }
}
// case: good short_ones
bool short_ones(int size, text prefix, text name) {
  RELOCO_UNSAFE("spec") {
    const int n = static_cast<int>(std::strlen(name));
    const int p = static_cast<int>(std::strlen(prefix));
    if (n < 0 || n > 100 || p < 0 || p > 100)
      return false;
    return size > n + p + 2;
  }
}

#if defined(__linux__)
// case: bad zero_is_good
bool zero_is_good(room to, std::size_t n) {
  RELOCO_UNSAFE("spec") {
    if (getentropy(to, n)) // expect: reloco-surprise
      return true;
    return false;
  }
}
// case: bad not_zero_is_bad
bool not_zero_is_bad(room to, std::size_t n) {
  RELOCO_UNSAFE("spec") {
    if (!getentropy(to, n)) { // expect: reloco-surprise
      return false;
    }
    return true;
  }
}
// case: good compared_with_zero
bool compared_with_zero(room to, std::size_t n) {
  RELOCO_UNSAFE("spec") {
    if (getentropy(to, n) != 0)
      return false;
    return true;
  }
}
#endif

} // namespace p10
