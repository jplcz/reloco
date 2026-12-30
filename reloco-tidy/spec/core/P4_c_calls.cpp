// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause
// Rule P4: a number from a C function means what its manual says. C has no result type: an error is a number of the
// same type as an answer, and each function has its own. RELOCO_UNSAFE does not hide these, as that is where C is called.
//
//  * An error taken for an answer: -1 of read() as a length or an index, `!fd`, mmap() that is compared with null,
//    `pthread_mutex_lock(&m) < 0`, fork() given to kill(), setuid() that nobody asks.
//  * One byte too many: `b[n] = 0` after read(fd, b, sizeof(b)), malloc(strlen(s)), strncat with the size of the buffer,
//    strncpy that fills it, `line[strlen(line) - 1]` of an empty line, the length of snprintf that did not fit.
//  * A comparison of too little or too much: memcmp by the length of one side only, and of structs with padding.
//  * Known by name: access() and then open(), tmpnam, gets, `%s` of scanf.
//
// Rust:      `io::Result<usize>`, `Option`, slices with a length, `==` of slices that compares the lengths.
// Prevents:  CWE-125, CWE-131, CWE-187, CWE-193, CWE-252, CWE-253, CWE-367, CWE-377, CWE-787.
// Derived:   from the functions named, the comparisons before the use, and the size that was given.
// checks: reloco-surprise
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <string_view>
#include <sys/mman.h>
#include <unistd.h>

namespace p4 {
void use(const char *);
void put(std::size_t);

// case: bad map_failed_is_not_null
bool map_failed_is_not_null(int fd) {
  void *p = mmap(nullptr, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
  return p == nullptr; // expect: reloco-surprise
}
// case: good map_failed
bool map_failed(int fd) { return mmap(nullptr, 4096, PROT_READ, MAP_PRIVATE, fd, 0) == MAP_FAILED; }

// case: bad descriptor_asked_for_being_true
int descriptor_asked_for_being_true(const char *name) {
  const int fd = open(name, O_RDONLY);
  if (!fd) // expect: reloco-surprise
    return -1;
  return fd;
}
// case: good descriptor_below_zero
int descriptor_below_zero(const char *name) {
  const int fd = open(name, O_RDONLY);
  return fd < 0 ? -1 : fd;
}

// case: bad error_as_length
void error_as_length(int fd, char *b) {
  const std::size_t n = read(fd, b, 10); // expect: reloco-surprise
  put(n);
}
// case: bad error_added_up
void error_added_up(int fd, char *b) {
  std::size_t at = 0;
  while (at < 10)
    at += read(fd, b + at, 10 - at); // expect: reloco-surprise
}
// case: good error_compared_first
void error_compared_first(int fd, char *b) {
  const ssize_t n = read(fd, b, 10);
  if (n < 0)
    return;
  put(static_cast<std::size_t>(n));
}
// case: bad error_as_index
void error_as_index(int fd) {
  char b[64];
  const ssize_t n = read(fd, b, sizeof(b) - 1);
  b[n] = 0; // expect: reloco-surprise
  use(b);
}
// case: bad no_room_for_the_end
void no_room_for_the_end(const char *name) {
  char b[64];
  const ssize_t n = readlink(name, b, sizeof(b));
  if (n < 0)
    return;
  b[n] = 0; // expect: reloco-surprise
  use(b);
}
// case: good room_for_the_end
void room_for_the_end(const char *name) {
  char b[64];
  const ssize_t n = readlink(name, b, sizeof(b) - 1);
  if (n < 0)
    return;
  b[n] = 0;
  use(b);
}
// case: bad length_that_did_not_fit
void length_that_did_not_fit(int x) {
  char b[4];
  const int n = std::snprintf(b, sizeof(b), "%d", x);
  put(static_cast<std::size_t>(n)); // expect: reloco-surprise
}
// case: good length_that_fits
void length_that_fits(int x) {
  char b[4];
  const int n = std::snprintf(b, sizeof(b), "%d", x);
  if (n >= 0 && n < 4)
    put(static_cast<std::size_t>(n));
}
// case: bad last_of_an_empty_line
void last_of_an_empty_line(char *line) {
  line[std::strlen(line) - 1] = 0; // expect: reloco-surprise
}
// case: good last_of_a_line
void last_of_a_line(char *line) {
  const std::size_t n = std::strlen(line);
  if (n != 0)
    line[n - 1] = 0;
}

// case: bad thread_error_below_zero
bool thread_error_below_zero(pthread_mutex_t *m) {
  return pthread_mutex_lock(m) < 0; // expect: reloco-surprise
}
// case: good thread_error
bool thread_error(pthread_mutex_t *m) { return pthread_mutex_lock(m) != 0; }
// case: bad rights_kept
void rights_kept() {
  setuid(1000); // expect: reloco-surprise
}
// case: good rights_given_up
void rights_given_up() {
  if (setuid(1000) != 0)
    std::abort();
}
// case: bad every_process
void every_process() {
  const pid_t child = fork();
  kill(child, SIGTERM); // expect: reloco-surprise
}

// case: bad no_room_for_the_zero
char *no_room_for_the_zero(const char *s) {
  return static_cast<char *>(std::malloc(std::strlen(s))); // expect: reloco-surprise
}
// case: bad size_of_the_pointer
struct point {
  int x[8];
};
point *size_of_the_pointer() {
  point *p = static_cast<point *>(std::malloc(sizeof(p))); // expect: reloco-surprise
  return p;
}
// case: good sizes
point *sizes() {
  point *p = static_cast<point *>(std::malloc(sizeof(*p)));
  return p;
}
// case: bad adds_the_size_of_the_buffer
void adds_the_size_of_the_buffer(const char *s) {
  char b[16] = "a";
  std::strncat(b, s, sizeof(b)); // expect: reloco-surprise
  use(b);
}
// case: bad no_zero_at_the_end
void no_zero_at_the_end(const char *s) {
  char b[16];
  std::strncpy(b, s, sizeof(b)); // expect: reloco-surprise
  use(b);
}

// case: bad equal_to_the_empty_answer
bool equal_to_the_empty_answer(const char *answer, const char *secret) {
  return std::strncmp(answer, secret, std::strlen(answer)) == 0; // expect: reloco-surprise
}
// case: bad bytes_of_one_side
bool bytes_of_one_side(std::string_view answer, std::string_view secret) {
  return std::memcmp(answer.data(), secret.data(), answer.size()) == 0; // expect: reloco-surprise
}
// case: good both_lengths
bool both_lengths(std::string_view answer, std::string_view secret) {
  return answer.size() == secret.size() && std::memcmp(answer.data(), secret.data(), answer.size()) == 0;
}
// case: bad padding_compared
struct padded {
  char c;
  int i;
};
bool padding_compared(const padded &a, const padded &b) {
  return std::memcmp(&a, &b, sizeof(a)) == 0; // expect: reloco-surprise
}

// case: bad another_file_by_then
int another_file_by_then(const char *name) {
  if (access(name, R_OK) == 0)
    return open(name, O_RDONLY); // expect: reloco-surprise
  return -1;
}
// case: bad text_of_any_length
void text_of_any_length() {
  char b[8];
  if (std::scanf("%s", b) == 1) // expect: reloco-surprise
    use(b);
}
// case: good text_of_seven
void text_of_seven() {
  char b[8];
  if (std::scanf("%7s", b) == 1)
    use(b);
}
} // namespace p4
