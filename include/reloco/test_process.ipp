// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_process.ipp
 * @brief The bodies of test_process.hpp: how a program of tests starts itself again. Included by test_process.hpp only,
 * see RELOCO_SHARED_PROVIDE_DEFINITIONS in detail/compat.hpp.
 */

#include "c_file.hpp"
#include "instant.hpp"
#include "sync_atomic.hpp"
#include "text_diff.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdlib>

#if defined(_WIN32)
#include "windows/dynamic_library.hpp"
#include "windows/error.hpp"
#if defined(_MSC_VER)
#include <crtdbg.h>
#endif
#elif RELOCO_TEST_HAS_PROCESSES
#include "posix/filesystem.hpp"
#include "posix/process.hpp"
#include <poll.h>
#include <sys/resource.h>
#if defined(__linux__)
#include <sys/prctl.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#else
#include <sys/sysctl.h>
#endif
#endif

namespace reloco::test::detail {

/** @brief What the process for a RELOCO_CHECK_STOPS says just before the statement, so that the other one knows that it
 * came there. */
inline constexpr string_view stops_here{"reloco-test: here it has to stop\n"};

/** @brief How many processes ago somebody started this program: 1 in one for `--each-alone`, 2 in one that this starts
 * for a RELOCO_CHECK_STOPS. That one starts no more, or a mistake could fill the computer with them. */
inline sync_atomic<std::uint32_t> generation{0};
inline constexpr std::uint32_t last_generation = 2;

/** @brief The arguments for this program in another process. */
class RELOCO_OWNER arguments_again {
public:
  explicit arguments_again(allocator_ref memory RELOCO_LIFETIMEBOUND) noexcept : words_(memory) {
    add_number("--child", std::uint64_t{generation.load(std::memory_order_relaxed)} + 1);
  }

  /** @brief Adds a word; what @p write writes. */
  template <typename Write> void add(const Write &write) noexcept {
    string word(words_.get_allocator());
    auto append = [&](string_view s) noexcept { complete_ = word.try_append(s).has_value() && complete_; };
    write(output(append));
    complete_ = words_.try_push_back(std::move(word)).has_value() && complete_;
  }
  void add_text(string_view text) noexcept {
    add([text](const output &out) noexcept { out.text(text); });
  }
  void add_number(string_view option, std::uint64_t value) noexcept {
    add_text(option);
    add([value](const output &out) noexcept { out.number(value); });
  }
  /** @brief Chooses a test and its seed. */
  void add_test(const test_case &test, optional<std::size_t> row, std::uint64_t seed) noexcept {
    add_text("--only");
    add([&](const output &out) noexcept { test.write_name(out, row); });
    add_number("--seed", seed);
  }
  void add_numbers(string_view option, span<const std::uint64_t> values) noexcept {
    add_text(option);
    add([values](const output &out) noexcept { write_numbers(out, values); });
  }
  void add_fault(fault_range failing) noexcept {
    add_text("--fault");
    add([failing](const output &out) noexcept {
      out.number(failing.first);
      out.text(failing.count == 1 ? string_view() : string_view("-"));
    });
  }
  [[nodiscard]] result<child_end> run(std::uint32_t seconds) const noexcept {
    if (generation.load(std::memory_order_relaxed) >= last_generation) {
      return unexpected(error::capacity_exceeded);
    }
    return complete_ ? run_again(words_, seconds, words_.get_allocator())
                     : result<child_end>(unexpected(error::allocation_failed));
  }

private:
  vector<string> words_;
  bool complete_{true};
};

#if RELOCO_TEST_HAS_PROCESSES

/** @brief How long a process may still take. */
class time_left {
public:
  explicit time_left(std::uint32_t seconds) noexcept : start_(instant::now()), all_(duration::from_secs(seconds)) {}
  [[nodiscard]] bool is_over() const noexcept { return start_.elapsed() >= all_; }

private:
  instant start_;
  duration all_;
};

#if defined(_WIN32)

/** @brief A handle of Windows that closes itself. */
class RELOCO_OWNER own_handle {
public:
  own_handle() noexcept = default;
  RELOCO_UNSAFE("adopts the handle: nothing else closes it")
  explicit own_handle(HANDLE handle) noexcept : handle_(handle) {}
  own_handle(own_handle &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
  own_handle &operator=(own_handle &&other) noexcept {
    if (this != &other) {
      close();
      handle_ = std::exchange(other.handle_, nullptr);
    }
    return *this;
  }
  own_handle(const own_handle &) = delete;
  own_handle &operator=(const own_handle &) = delete;
  ~own_handle() { close(); }

  void close() noexcept {
    RELOCO_UNSAFE("the handle is this object's, and is closed once") {
      if (handle_ != nullptr) {
        (void)::CloseHandle(std::exchange(handle_, nullptr));
      }
    }
  }
  RELOCO_UNSAFE("callers use it while this object is there, and do not close it")
  [[nodiscard]] HANDLE get() const noexcept { return handle_; }

private:
  HANDLE handle_{nullptr};
};

/** @brief Whether the last call of the system worked. */
inline result<void> worked(BOOL done) noexcept {
  return done != FALSE ? result<void>() : result<void>(unexpected(windows::from_code(::GetLastError())));
}

/** @brief The path of this program. */
inline result<vector<wchar_t>> own_path(allocator_ref memory RELOCO_LIFETIMEBOUND) noexcept {
  constexpr std::size_t longest = 32768;
  vector<wchar_t> path(memory);
  for (std::size_t size = 512; size <= longest; size *= 2) {
    RELOCO_RETURN_IF_ERROR(path.try_resize(size));
    DWORD length = 0;
    RELOCO_UNSAFE("the buffer has that size") {
      length = ::GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(size));
    }
    if (length == 0) {
      return unexpected(windows::from_code(::GetLastError()));
    }
    if (length < size) {
      return path; // it has an end
    }
  }
  return unexpected(error::capacity_exceeded);
}

/** @brief All arguments in one text, as Windows has it. They are names and numbers, so nothing in the quotes needs a
 * sign of its own. */
inline result<vector<wchar_t>> one_line(span<const string> arguments,
                                        allocator_ref memory RELOCO_LIFETIMEBOUND) noexcept {
  string line(memory);
  RELOCO_RETURN_IF_ERROR(line.try_append(string_view("\"reloco-test\"")));
  for (const string &word : arguments) {
    if (word.view().find_first_of("\"\\") != string_view::npos) {
      return unexpected(error::invalid_argument);
    }
    RELOCO_RETURN_IF_ERROR(line.try_append_all(string_view(" \""), word.view(), string_view("\"")));
  }
  return windows::detail::wide_path(line.view());
}

/** @brief Adds what is in the pipe now to @p said, and says whether there was anything. */
inline result<bool> read_pipe(const own_handle &pipe, string &said) noexcept {
  array<char, 4096> room{};
  DWORD there = 0;
  DWORD got = 0;
  RELOCO_UNSAFE("the pipe is open, and the buffer goes with its size") {
    if (::PeekNamedPipe(pipe.get(), nullptr, 0, nullptr, &there, nullptr) == FALSE || there == 0) {
      return false; // also when the other end is closed
    }
    if (::ReadFile(pipe.get(), room.data(), static_cast<DWORD>(room.size()), &got, nullptr) == FALSE) {
      return false;
    }
  }
  string_view rest(room.as_span().first(got));
  while (!rest.empty()) { // lines end with \r\n in a pipe; here only with \n
    const auto at = rest.find('\r');
    const string_view piece = rest.substr(0, at == string_view::npos ? rest.size() : at);
    RELOCO_RETURN_IF_ERROR(said.try_append(piece));
    rest = rest.substr(at == string_view::npos ? rest.size() : at + 1);
  }
  return true;
}

/**
 * @brief Starts this program with its output in a pipe, and reads until it ends.
 *
 * A pipe of Windows cannot be waited for together with a process, so it looks into the pipe every few milliseconds. The
 * child inherits the end of the pipe into which it writes, and nothing else of this function.
 */
RELOCO_API result<child_end> run_again(span<const string> arguments, std::uint32_t seconds,
                                       allocator_ref memory) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const auto path, own_path(memory));
  RELOCO_ASSIGN_OR_RETURN(auto line, one_line(arguments, memory));
  own_handle reader;
  own_handle process;
  {
    own_handle writer;
    own_handle nothing;
    own_handle thread;
    RELOCO_UNSAFE("each call gets objects that live longer than it, and each new handle gets its owner at once") {
      SECURITY_ATTRIBUTES inherited{};
      inherited.nLength = sizeof(inherited);
      inherited.bInheritHandle = TRUE;
      HANDLE from = nullptr;
      HANDLE to = nullptr;
      RELOCO_RETURN_IF_ERROR(worked(::CreatePipe(&from, &to, &inherited, 0)));
      reader = own_handle(from);
      writer = own_handle(to);
      RELOCO_RETURN_IF_ERROR(worked(::SetHandleInformation(reader.get(), HANDLE_FLAG_INHERIT, 0)));
      HANDLE input = ::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherited, OPEN_EXISTING,
                                   0, nullptr);
      RELOCO_RETURN_IF_ERROR(worked(input != INVALID_HANDLE_VALUE ? TRUE : FALSE));
      nothing = own_handle(input);
      STARTUPINFOW how{};
      how.cb = sizeof(how);
      how.dwFlags = STARTF_USESTDHANDLES;
      how.hStdInput = nothing.get();
      how.hStdOutput = writer.get();
      how.hStdError = writer.get();
      PROCESS_INFORMATION started{};
      RELOCO_RETURN_IF_ERROR(worked(::CreateProcessW(path.data(), line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                                     nullptr, nullptr, &how, &started)));
      process = own_handle(started.hProcess);
      thread = own_handle(started.hThread);
    }
  }

  child_end end{string(memory)};
  const time_left time(seconds);
  for (bool ended = false; !ended;) {
    RELOCO_UNSAFE("the handle of the process is open") {
      ended = ::WaitForSingleObject(process.get(), 2) == WAIT_OBJECT_0;
      if (!ended && time.is_over()) {
        end.too_slow = true;
        (void)::TerminateProcess(process.get(), 1);
        ended = ::WaitForSingleObject(process.get(), INFINITE) == WAIT_OBJECT_0;
      }
    }
    for (;;) { // after the end, too: what it wrote is still there
      RELOCO_ASSIGN_OR_RETURN(const bool any, read_pipe(reader, end.said));
      if (!any) {
        break;
      }
    }
  }
  DWORD code = 0;
  RELOCO_UNSAFE("the handle of the process is open") {
    RELOCO_RETURN_IF_ERROR(worked(::GetExitCodeProcess(process.get(), &code)));
  }
  end.code = static_cast<std::int64_t>(code);
  return end;
}

/** @brief No window asks about the end of this process, which would have to wait for somebody, and no debugger starts.
 */
inline void ask_nobody() noexcept {
  RELOCO_UNSAFE("these set only how this process ends") {
    (void)::SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#if defined(_MSC_VER) || defined(_UCRT)
    (void)::_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
#if defined(_MSC_VER) && defined(_DEBUG)
    for (const int kind : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) { // macros, so without ::
      (void)_CrtSetReportMode(kind, _CRTDBG_MODE_FILE);
      (void)_CrtSetReportFile(kind, _CRTDBG_FILE_STDERR);
    }
#endif
  }
}

inline void leave_no_core() noexcept {}

#else

/** @brief The path of this program: of its file, not as somebody called it. */
inline result<string> own_path(allocator_ref memory RELOCO_LIFETIMEBOUND) noexcept {
  string path(memory);
#if defined(__linux__)
  RELOCO_RETURN_IF_ERROR(path.try_append(string_view("/proc/self/exe")));
#elif defined(__APPLE__)
  vector<char> room(memory);
  std::uint32_t size = 0;
  RELOCO_UNSAFE("with no room it only writes the size") { (void)::_NSGetExecutablePath(nullptr, &size); }
  RELOCO_RETURN_IF_ERROR(room.try_resize(size));
  RELOCO_UNSAFE("the buffer has that size, and the text in it an end") {
    if (::_NSGetExecutablePath(room.data(), &size) != 0) {
      return unexpected(error::not_found);
    }
    RELOCO_RETURN_IF_ERROR(path.try_append(string_view(room.data())));
  }
#else
  array<int, 4> name{{CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1}};
  array<char, 1024> room{};
  std::size_t size = room.size();
  RELOCO_UNSAFE("both buffers go with their sizes, and the text has an end") {
    if (::sysctl(name.data(), 4, room.data(), &size, nullptr, 0) != 0) {
      return unexpected(from_errno(errno));
    }
    RELOCO_RETURN_IF_ERROR(path.try_append(string_view(room.data())));
  }
#endif
  return path;
}

/** @brief The child with its output and its errors in one pipe, which this process reads. */
struct RELOCO_OWNER started_again {
  posix::child child;
  owned_c_fd reader;
};
inline result<started_again> start_again(span<const string> arguments, allocator_ref memory) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const auto path, own_path(memory));
  RELOCO_ASSIGN_OR_RETURN(auto command, posix::command::create(path.view(), memory));
  for (const string &word : arguments) {
    RELOCO_RETURN_IF_ERROR(command.arg(word.view()));
  }
  RELOCO_ASSIGN_OR_RETURN(auto pipe, posix::make_pipe());
  RELOCO_ASSIGN_OR_RETURN(auto writer, pipe.writer.borrow().try_clone());
  command.set_input(posix::child_stdio::null());
  command.set_output(posix::child_stdio::from(std::move(writer)));
  command.set_error_output(posix::child_stdio::from(std::move(pipe.writer)));
  command.kill_on_drop(true);
  RELOCO_ASSIGN_OR_RETURN(auto child, command.spawn());
  return started_again{std::move(child), std::move(pipe.reader)};
}

/** @brief Waits up to 20 ms for more in the pipe, and adds it to @p said. False if there is none, and never will be. */
inline result<bool> read_pipe(const owned_c_fd &pipe, string &said, bool &any) noexcept {
  any = false;
  struct pollfd ready{};
  ready.fd = pipe.borrow().as_raw();
  ready.events = POLLIN;
  int n = 0;
  RELOCO_UNSAFE("poll reads and writes this one element") { n = ::poll(&ready, 1, 20); }
  if (n <= 0) {
    return n == 0 || errno == EINTR ? result<bool>(true) : result<bool>(unexpected(from_errno(errno)));
  }
  array<char, 4096> room{};
  const auto got = pipe.borrow().read(room.as_span().as_writable_bytes());
  if (!got) {
    return got.error() == error::interrupted ? result<bool>(true) : result<bool>(unexpected(got.error()));
  }
  any = *got != 0;
  RELOCO_RETURN_IF_ERROR(said.try_append(string_view(room.as_span().first(*got))));
  return any;
}

/**
 * @brief Starts this program with its output in a pipe, and reads until it ends.
 *
 * The end of the pipe is usually the end of the child, but not if the child has started a process that is still there
 * and has the pipe, too. So it also asks whether the child has ended, whenever there is nothing to read.
 */
RELOCO_API result<child_end> run_again(span<const string> arguments, std::uint32_t seconds,
                                       allocator_ref memory) noexcept {
  RELOCO_ASSIGN_OR_RETURN(auto started, start_again(arguments, memory));
  child_end end{string(memory)};
  const time_left time(seconds);
  for (bool open = true; open;) {
    bool any = false;
    RELOCO_ASSIGN_OR_RETURN(open, read_pipe(started.reader, end.said, any));
    if (!any) {
      RELOCO_ASSIGN_OR_RETURN(const auto status, started.child.try_wait());
      open = open && !status.has_value();
    }
    if (open && time.is_over()) {
      end.too_slow = true;
      RELOCO_RETURN_IF_ERROR(started.child.kill());
      break;
    }
  }
  RELOCO_ASSIGN_OR_RETURN(const auto status, started.child.wait());
  if (const auto code = status.code()) {
    end.code = std::int64_t{*code};
  }
  if (const auto signal = status.signal()) {
    end.signal = std::int64_t{*signal};
  }
  return end;
}

inline void ask_nobody() noexcept {}

/** @brief Nothing writes the memory of this process to a file when it ends. */
inline void leave_no_core() noexcept {
  RELOCO_UNSAFE("these set only how this process ends") {
    const struct rlimit none{};
    (void)::setrlimit(RLIMIT_CORE, &none);
#if defined(__linux__)
    (void)::prctl(PR_SET_DUMPABLE, 0, 0, 0, 0); // a program that takes the dumps ignores the limit
#endif
  }
}

#endif

#else

RELOCO_API result<child_end> run_again(span<const string>, std::uint32_t, allocator_ref) noexcept {
  return unexpected(error::unsupported_operation);
}
inline void ask_nobody() noexcept {}
inline void leave_no_core() noexcept {}

#endif

/** @brief Does @p statement in the process that is there for it. If it returns, the process says so with a 0. */
[[noreturn]] inline void do_and_end(const context &t, function_ref<void()> statement) noexcept {
  leave_no_core();
  {
    const auto calm = t.faults().pause();
    (void)c_file::out().write(stops_here);
    (void)c_file::out().flush();
  }
  statement();
  std::_Exit(0);
}

/** @brief Writes how a process ended. */
inline void write_end(const output &out, const child_end &end, std::uint32_t seconds) noexcept {
  if (end.too_slow) {
    out.text("it was ended after ");
    out.number(std::uint64_t{seconds});
    out.text(" seconds (--limit)");
  } else if (end.signal.has_value()) {
    out.text("the signal ");
    out.number(*end.signal);
    out.text(" ended it");
  } else {
    out.text("it returned ");
    if (end.code.value_or(0) > 255) {
      out.hex(static_cast<std::uint64_t>(*end.code)); // a crash on Windows
    } else {
      out.number(end.code.value_or(0));
    }
  }
}

/** @brief The last lines of @p text, each on a line of its own and moved to the right. */
inline void write_last_lines(const output &out, string_view text) noexcept {
  constexpr std::size_t most = 12;
  std::size_t lines = 0;
  for (string_view rest = text; !rest.empty(); ++lines) {
    (void)::reloco::detail::take_line(rest);
  }
  for (std::size_t n = 0; !text.empty(); ++n) {
    string_view line = ::reloco::detail::take_line(text);
    while (line.ends_with("\n") || line.ends_with("\r")) {
      line = line.substr(0, line.size() - 1);
    }
    if (lines - n <= most) {
      out.text("\n      ");
      out.text(line);
    }
  }
}

/**
 * @brief Whether the statement ends the program.
 *
 * All `RELOCO_CHECK_STOPS` of a round have a number, in the order in which the test comes to them. The process that is
 * started gets the test, the round and the number (`--stops-at`). It runs the test from its begin, skips those with
 * another number, as they have a process of their own, and does the one with this number. The process writes a line
 * before it, as otherwise an end that came too early would count.
 */
RELOCO_API bool check_stops(const context &t, place where, string_view text, function_ref<void()> statement) noexcept {
  if (t.which().rounds() == test_rounds::random) {
    const auto nothing = [](const output &) noexcept {};
    t.fail_with(where, " cannot be in a random test: each input would need a process", nothing);
    return false;
  }
  const std::size_t number = t.next_stop();
  const child_plan &again = t.round().again;
  if (again.is_child) {
    if (again.stops_at.has_value() && *again.stops_at == number) {
      do_and_end(t, statement);
    }
    return true;
  }
  if (!again.possible) {
    t.not_checked(where, "this program cannot start itself again");
    return true;
  }
  const auto calm = t.faults().pause(); // also the system has to start this process
  arguments_again arguments(t.calm_allocator());
  arguments.add_test(t.which(), t.round().row, t.round().seed);
  arguments.add_number("--stops-at", static_cast<std::uint64_t>(number));
  if (t.round().failing.count != 0) {
    arguments.add_fault(t.round().failing);
  }
  if (t.round().variant.has_value()) {
    arguments.add_number("--round", std::uint64_t{*t.round().variant} + 1);
  }
  const auto end = arguments.run(again.seconds);
  if (!end) {
    where.said = "starting this program again";
    return t.ok<plain_printer>(where, end);
  }
  const string_view all = end->said.view();
  const auto here = all.find(stops_here);
  const string_view rest = here == string_view::npos ? all : all.substr(here + stops_here.size());
  const auto last_lines = [rest](const output &out) noexcept { write_last_lines(out, rest); };
  if (here == string_view::npos) {
    t.fail_with(where, " was not reached when the test ran again, but it has to do the same each time:", last_lines);
    return false;
  }
  if (end->too_slow) {
    t.fail_with(where, " did not end in time (--limit):", last_lines);
    return false;
  }
  if (end->code == std::int64_t{0}) {
    t.fail_with(where, " did not stop", last_lines);
    return false;
  }
  if (!rest.contains(text)) {
    const auto why = [&](const output &out) noexcept {
      out.quoted(text);
      out.text(" but:");
      last_lines(out);
    };
    t.fail_with(where, " stopped, but did not say ", why);
    return false;
  }
  return true;
}

/** @brief Runs a test in another process and passes on what it says, without its last line, which counts the tests. */
RELOCO_API outcome run_alone(const test_case &test, optional<std::size_t> row, const run_options &options,
                             const output &out) noexcept {
  const auto begin_failure = [&]() noexcept {
    out.text("FAILED ");
    test.write_name(out, row);
    out.text("\n");
  };
  arguments_again arguments(options.allocator);
  arguments.add_test(test, row, options.seed);
  arguments.add_number("--rounds", options.most_rounds);
  // Shorter than its own: a RELOCO_CHECK_STOPS in it that never ends shall end before, or nobody would end that
  // process.
  const std::uint64_t limit{options.again.seconds};
  arguments.add_number("--limit", limit - limit / 4 - (limit == 2 || limit == 3 ? 1U : 0U));
  if (!options.choices.empty()) {
    arguments.add_numbers("--choices", options.choices);
  }
  if (options.fault.has_value()) {
    arguments.add_fault(*options.fault);
  }
  if (options.round.has_value()) {
    arguments.add_number("--round", *options.round);
  }
  if (options.update) {
    arguments.add_text("--update");
  }
  if (options.verbose) {
    arguments.add_text("--verbose");
  }
  const auto end = arguments.run(options.again.seconds);
  if (!end) {
    begin_failure();
    out.text("  cannot start this program again: ");
    out.text(error_name(end.error()));
    out.text("\n");
    return outcome::failed;
  }
  string_view said = end->said.view();
  const auto last = said.rfind("reloco-test: ");
  const bool has_counted = last != string_view::npos && (end->code == std::int64_t{0} || end->code == std::int64_t{1});
  const string_view counted = has_counted ? said.substr(last) : string_view();
  out.text(has_counted ? said.substr(0, last) : said);
  if (has_counted) {
    return end->code != std::int64_t{0}     ? outcome::failed
           : counted.contains(" 1 skipped") ? outcome::skipped
                                            : outcome::passed;
  }
  out.text(said.empty() || said.ends_with("\n") ? string_view() : string_view("\n"));
  if (!said.contains("FAILED ")) { // an assertion has said it already
    begin_failure();
  }
  out.text("  ");
  write_end(out, *end, options.again.seconds);
  out.text("\n");
  return outcome::failed;
}

} // namespace reloco::test::detail
