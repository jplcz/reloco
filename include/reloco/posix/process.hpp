// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file process.hpp
 * @brief Child processes, after Rust's `std::process`: `command` starts one with `posix_spawnp`, `child` waits for it
 * or kills it. Empty unless `RELOCO_HAS_POSIX_OS`.
 *
 * @code
 * auto cmd = reloco::posix::command::create("sort");
 * cmd->set_input(reloco::posix::child_stdio::piped());
 * auto child = cmd->spawn();
 * auto input = child->take_input();
 * auto ok = input->borrow().write_all("b\na\n");
 * (void)input->close(); // sort sees the end of its input
 * auto status = child->wait();
 * @endcode
 *
 * The child gets descriptors 0, 1 and 2, and any other that is not close-on-exec; all that reloco opens are. It
 * inherits the signal mask and ignored signals: nothing here changes them, so a program that ignores `SIGPIPE` starts
 * children that ignore it too.
 */

#include "pipe.hpp"
#include "syscall.hpp"

#if RELOCO_HAS_POSIX_OS

#include "../allocator.hpp"
#include "../array.hpp"
#include "../default_allocator.hpp"
#include "../optional.hpp"
#include "../vector.hpp"
#include <csignal>
#include <cstddef>
#include <cstring>
#include <poll.h>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <utility>
#if defined(__APPLE__)
#include <Availability.h>
#include <crt_externs.h>
#else
extern "C" char **environ; // POSIX leaves declaring it to the program
#endif

/** @brief `1` where `command::set_directory` exists: glibc 2.29, musl, macOS, FreeBSD 13.1. */
#if defined(__GLIBC__)
#if __GLIBC_PREREQ(2, 29)
#define RELOCO_HAS_SPAWN_CHDIR 1
#endif
#elif defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
#define RELOCO_HAS_SPAWN_CHDIR 1
#elif defined(__FreeBSD__)
#if __FreeBSD__ > 13 || __FreeBSD_version >= 1301000
#define RELOCO_HAS_SPAWN_CHDIR 1
#endif
#endif
#ifndef RELOCO_HAS_SPAWN_CHDIR
#define RELOCO_HAS_SPAWN_CHDIR 0
#endif

namespace reloco::posix {

/** @brief How a child ended: it exited with a code, or a signal ended it. */
class exit_status {
public:
  /** @brief Whether it exited with code 0. */
  [[nodiscard]] bool success() const noexcept {
    int raw = raw_; // a copy: macOS's macros cast away const
    return WIFEXITED(raw) && WEXITSTATUS(raw) == 0;
  }
  /** @brief The exit code (0 to 255), unless a signal ended it. 127 also means the program could not be started, on
   * systems where `spawn` cannot tell. */
  [[nodiscard]] optional<int> code() const noexcept {
    int raw = raw_;
    return WIFEXITED(raw) ? optional<int>(WEXITSTATUS(raw)) : optional<int>();
  }
  /** @brief The signal that ended it, if one did. */
  [[nodiscard]] optional<int> signal() const noexcept {
    int raw = raw_;
    return WIFSIGNALED(raw) ? optional<int>(WTERMSIG(raw)) : optional<int>();
  }

private:
  friend class child;
  explicit exit_status(int raw) noexcept : raw_(raw) {}

  int raw_;
};

/** @brief What one of a child's standard descriptors is, matching Rust's `Stdio`. */
class child_stdio {
public:
  /** @brief The same as this process's. */
  [[nodiscard]] static child_stdio inherit() noexcept { return child_stdio(source::inherit, nullopt); }
  /** @brief `/dev/null`. */
  [[nodiscard]] static child_stdio null() noexcept { return child_stdio(source::null, nullopt); }
  /** @brief A new pipe; `child::take_input` and the like give its other end. */
  [[nodiscard]] static child_stdio piped() noexcept { return child_stdio(source::pipe, nullopt); }
  /** @brief @p file, which stays open until the `command` is gone. */
  [[nodiscard]] static child_stdio from(owned_c_fd file) noexcept {
    return child_stdio(source::file, optional<owned_c_fd>(std::move(file)));
  }

private:
  friend class command;
  enum class source : unsigned char { inherit, null, pipe, file };
  child_stdio(source from, optional<owned_c_fd> file) noexcept : from_(from), file_(std::move(file)) {}

  source from_;
  optional<owned_c_fd> file_;
};

/** @brief What `child::wait_with_output` collected. */
struct child_output {
  exit_status status;
  vector<std::byte> output;
  vector<std::byte> error_output;
};

/**
 * @brief A started child process, matching Rust's `Child`. Move-only.
 *
 * A child that ended stays a zombie until it is waited for, so call `wait`. The destructor does not wait for a child
 * that is still running, unless `command::kill_on_drop` was set. The process id is only used until the child was waited
 * for, after which the system may give it to another process; do not collect its status by other means.
 */
class child {
public:
  child(child &&other) noexcept
      : pid_(std::exchange(other.pid_, -1)), status_(other.status_), kill_on_drop_(other.kill_on_drop_),
        input_(std::exchange(other.input_, nullopt)), output_(std::exchange(other.output_, nullopt)),
        error_output_(std::exchange(other.error_output_, nullopt)) {}
  child &operator=(child &&) = delete;
  child(const child &) = delete;
  child &operator=(const child &) = delete;
  ~child() {
    if (!running()) {
      return;
    }
    if (kill_on_drop_) {
      (void)kill();
      (void)reap(0);
    } else {
      (void)reap(WNOHANG);
    }
  }

  /** @brief The process id, also after it ended. */
  [[nodiscard]] pid_t id() const noexcept { return pid_; }

  /** @brief This process's end of a `piped` standard input; closing it is the end of the child's input. Once only. */
  [[nodiscard]] optional<owned_c_fd> take_input() noexcept { return std::exchange(input_, nullopt); }
  /** @brief This process's end of a `piped` standard output. Once only. */
  [[nodiscard]] optional<owned_c_fd> take_output() noexcept { return std::exchange(output_, nullopt); }
  /** @brief This process's end of a `piped` standard error. Once only. */
  [[nodiscard]] optional<owned_c_fd> take_error_output() noexcept { return std::exchange(error_output_, nullopt); }

  /**
   * @brief Waits until the child ends; its status again if it already did. Closes the input pipe first, unless taken,
   * so that a child reading it does not wait forever. One that fills an output pipe nobody reads does: see
   * `wait_with_output`.
   */
  result<exit_status> wait() noexcept {
    input_ = nullopt;
    const result<bool> ended = reap(0);
    if (!ended) {
      return reloco::unexpected(ended.error());
    }
    return *status_;
  }

  /** @brief The status if the child has ended, without waiting. */
  [[nodiscard]] result<optional<exit_status>> try_wait() noexcept {
    const result<bool> ended = reap(WNOHANG);
    if (!ended) {
      return reloco::unexpected(ended.error());
    }
    return status_;
  }

  /** @brief Reads the piped outputs to their ends, both at once so that neither blocks the child, then waits.
   * They are kept in memory of @p alloc. */
  [[nodiscard]] result<child_output>
  wait_with_output(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) && noexcept {
    input_ = nullopt;
    vector<std::byte> output(alloc);
    vector<std::byte> error_output(alloc);
    while (output_ || error_output_) {
      array<struct pollfd, 2> ready{};
      ready[0].fd = output_ ? output_->borrow().as_raw() : -1; // poll skips negative descriptors
      ready[1].fd = error_output_ ? error_output_->borrow().as_raw() : -1;
      ready[0].events = POLLIN;
      ready[1].events = POLLIN;
      int r = 0;
      RELOCO_UNSAFE("poll reads and writes the two elements of ready") { r = ::poll(ready.data(), 2, -1); }
      if (r < 0 && errno == EINTR) {
        continue;
      }
      if (const result<void> polled = detail::check(r); !polled) {
        return reloco::unexpected(polled.error());
      }
      if (ready[0].revents != 0) {
        if (const result<void> taken = read_some(output_, output); !taken) {
          return reloco::unexpected(taken.error());
        }
      }
      if (ready[1].revents != 0) {
        if (const result<void> taken = read_some(error_output_, error_output); !taken) {
          return reloco::unexpected(taken.error());
        }
      }
    }
    const result<exit_status> status = wait();
    if (!status) {
      return reloco::unexpected(status.error());
    }
    return child_output{*status, std::move(output), std::move(error_output)};
  }

  /** @brief Ends the child with `SIGKILL`; still `wait` for it. Does nothing once it was waited for. */
  result<void> kill() noexcept { return send_signal(SIGKILL); }

  /** @brief Sends @p signal, such as `SIGTERM`. Does nothing once the child was waited for. */
  result<void> send_signal(int signal) noexcept {
    if (!running()) {
      return {};
    }
    return detail::check(::kill(pid_, signal));
  }

private:
  friend class command;
  child(pid_t pid, bool kill_on_drop, optional<owned_c_fd> input, optional<owned_c_fd> output,
        optional<owned_c_fd> error_output) noexcept
      : pid_(pid), kill_on_drop_(kill_on_drop), input_(std::move(input)), output_(std::move(output)),
        error_output_(std::move(error_output)) {}

  // Whether pid_ still names our child: it was not waited for, and this object was not moved from.
  [[nodiscard]] bool running() const noexcept { return pid_ > 0 && !status_; }

  // Collects the status; whether the child has ended.
  result<bool> reap(int options) noexcept {
    if (status_) {
      return true;
    }
    if (pid_ <= 0) {
      return reloco::unexpected(error::no_child_process);
    }
    int raw = 0;
    const pid_t r = detail::retry([&]() noexcept {
      RELOCO_UNSAFE("waitpid writes raw") { return ::waitpid(pid_, &raw, options); }
    });
    if (r < 0) {
      const error e = from_errno(errno);
      if (e == error::no_child_process) {
        pid_ = -1; // someone else collected it, so the id may be another process's by now
      }
      return reloco::unexpected(e);
    }
    if (r == 0) {
      return false;
    }
    status_ = exit_status(raw);
    return true;
  }

  // Appends what is there to out; closes the pipe at its end.
  static result<void> read_some(optional<owned_c_fd> &pipe, vector<std::byte> &out) noexcept {
    constexpr std::size_t chunk = 4096;
    const std::size_t before = out.size();
    if (const result<void> grown = out.try_resize(before + chunk); !grown) {
      return grown;
    }
    const result<std::size_t> n = pipe->borrow().read(span<std::byte>(out).subspan(before));
    if (const result<void> cut = out.try_resize(before + (n ? std::min(*n, chunk) : 0)); !cut) {
      return cut;
    }
    if (!n) {
      return n.error() == error::interrupted ? result<void>() : result<void>(reloco::unexpected(n.error()));
    }
    if (*n == 0) {
      pipe = nullopt;
    }
    return {};
  }

  pid_t pid_;                    // -1 once moved from or lost
  optional<exit_status> status_; // set once waited for
  bool kill_on_drop_;
  optional<owned_c_fd> input_;
  optional<owned_c_fd> output_;
  optional<owned_c_fd> error_output_;
};

/**
 * @brief Describes a process to start, matching Rust's `Command`; `spawn` may be called more than once.
 *
 * There is no shell in between, so arguments need no quoting. Texts holding a NUL give `error::invalid_argument`.
 */
class command {
public:
  /** @brief Will run @p program, looked up in `PATH` unless it holds a `/`; it is also argument 0. All
   * memory comes from @p alloc. */
  [[nodiscard]] static result<command> create(string_view program,
                                              allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    if (!detail::is_c_text(program)) {
      return reloco::unexpected(error::invalid_argument);
    }
    command c(alloc);
    if (const result<void> added = c.add(c.arguments_, program); !added) {
      return reloco::unexpected(added.error());
    }
    return c;
  }

  /** @brief Adds one argument, which may be empty. */
  [[nodiscard]] result<void> arg(string_view argument) noexcept {
    if (!argument.empty() && !detail::is_c_text(argument)) {
      return reloco::unexpected(error::invalid_argument);
    }
    return add(arguments_, argument);
  }

  /** @brief Sets an environment variable for the child; the last value set for a name counts. */
  [[nodiscard]] result<void> env(string_view name, string_view value) noexcept {
    if (!detail::is_c_text(name) || name.contains('=') || (!value.empty() && !detail::is_c_text(value))) {
      return reloco::unexpected(error::invalid_argument);
    }
    result<string> entry = string::try_allocate_concat(arguments_.get_allocator(), name, string_view("="), value);
    if (!entry) {
      return reloco::unexpected(entry.error());
    }
    for (string &old : environment_) {
      if (same_name(old.view(), entry->view())) {
        old = std::move(*entry);
        return {};
      }
    }
    if (const auto r = environment_.try_push_back(std::move(*entry)); !r) {
      return reloco::unexpected(r.error());
    }
    return {};
  }

  /** @brief Gives the child only the variables set with `env`, before or after this, and not this process's. */
  void clear_env() noexcept { inherit_environment_ = false; }

#if RELOCO_HAS_SPAWN_CHDIR
  /**
   * @brief Starts the child in the directory @p path. If it does not exist, `spawn` fails with `error::not_found`.
   * Whether a relative path to the program starts from here or there depends on the system, so give an absolute one.
   */
  [[nodiscard]] result<void> set_directory(string_view path) noexcept {
    if (!detail::is_c_text(path)) {
      return reloco::unexpected(error::invalid_argument);
    }
    result<string> copy = string::try_allocate(arguments_.get_allocator(), path);
    if (!copy) {
      return reloco::unexpected(copy.error());
    }
    directory_ = std::move(*copy);
    return {};
  }
#endif

  void set_input(child_stdio input) noexcept { input_ = std::move(input); }
  void set_output(child_stdio output) noexcept { output_ = std::move(output); }
  void set_error_output(child_stdio error_output) noexcept { error_output_ = std::move(error_output); }

  /** @brief Whether destroying a `child` that was not waited for kills it, and waits for that. Off by default. */
  void kill_on_drop(bool kill) noexcept { kill_on_drop_ = kill; }

  /**
   * @brief Starts the process. `error::not_found` if there is no such program, or on systems that cannot tell
   * (OpenBSD), a child that exits with code 127.
   *
   * It reads this process's environment, unless `clear_env` was called: as with `getenv`, no other thread may call
   * `setenv` or the like meanwhile.
   */
  [[nodiscard]] result<child> spawn() const noexcept {
    stdio_ends input;
    if (const result<void> r = open_ends(input_, true, arguments_.get_allocator(), input); !r) {
      return reloco::unexpected(r.error());
    }
    stdio_ends output;
    if (const result<void> r = open_ends(output_, false, arguments_.get_allocator(), output); !r) {
      return reloco::unexpected(r.error());
    }
    stdio_ends error_output;
    if (const result<void> r = open_ends(error_output_, false, arguments_.get_allocator(), error_output); !r) {
      return reloco::unexpected(r.error());
    }

    file_actions actions;
    if (const result<void> r = actions.assign(0, input.childs); !r) {
      return reloco::unexpected(r.error());
    }
    if (const result<void> r = actions.assign(1, output.childs); !r) {
      return reloco::unexpected(r.error());
    }
    if (const result<void> r = actions.assign(2, error_output.childs); !r) {
      return reloco::unexpected(r.error());
    }

#if RELOCO_HAS_SPAWN_CHDIR
    if (directory_) {
      if (const result<void> r = actions.change_directory(*directory_); !r) {
        return reloco::unexpected(r.error());
      }
    }
#endif

    RELOCO_FAULT_FAIL(fault::process_start, error::resource_exhausted);
    pid_t pid = -1;
    RELOCO_UNSAFE("the pointers are to NUL-terminated strings of this object and of the environment, which outlive the "
                  "call; posix_spawnp does not write to them, and both arrays end with a null pointer") {
      vector<char *> argv(arguments_.get_allocator());
      for (const string &argument : arguments_) {
        if (const result<void> r = argv.try_push_back(const_cast<char *>(argument.unsafe_c_str())); !r) {
          return reloco::unexpected(r.error());
        }
      }
      if (const result<void> r = argv.try_push_back(nullptr); !r) {
        return reloco::unexpected(r.error());
      }

      vector<char *> envp(arguments_.get_allocator());
      if (inherit_environment_) {
        for (char **entry = current_environment(); entry != nullptr && *entry != nullptr; ++entry) {
          if (!overrides(string_view(*entry, std::strlen(*entry)))) {
            if (const result<void> r = envp.try_push_back(*entry); !r) {
              return reloco::unexpected(r.error());
            }
          }
        }
      }
      for (const string &entry : environment_) {
        if (const result<void> r = envp.try_push_back(const_cast<char *>(entry.unsafe_c_str())); !r) {
          return reloco::unexpected(r.error());
        }
      }
      if (const result<void> r = envp.try_push_back(nullptr); !r) {
        return reloco::unexpected(r.error());
      }

      const int e = ::posix_spawnp(&pid, argv[0], actions.get(), nullptr, argv.data(), envp.data());
      if (e != 0) {
        return reloco::unexpected(from_errno(e));
      }
    }
    return child(pid, kill_on_drop_, std::move(input.ours), std::move(output.ours), std::move(error_output.ours));
  }

private:
  // The two ends of one standard descriptor. childs is empty to inherit, and ours is set only for a pipe.
  struct stdio_ends {
    optional<owned_c_fd> childs;
    optional<owned_c_fd> ours;
  };

  // posix_spawn_file_actions_t, destroyed when done.
  class file_actions {
  public:
    file_actions() noexcept {
      RELOCO_UNSAFE("init makes actions_ valid, which it stays unless this fails") {
        error_ = ::posix_spawn_file_actions_init(&actions_);
      }
    }
    file_actions(const file_actions &) = delete;
    file_actions &operator=(const file_actions &) = delete;
    ~file_actions() {
      if (error_ == 0) {
        RELOCO_UNSAFE("init succeeded") { (void)::posix_spawn_file_actions_destroy(&actions_); }
      }
    }

    // Makes the child's descriptor number target a copy of from, which must be 3 or higher.
    result<void> assign(int target, const optional<owned_c_fd> &from) noexcept {
      int e = error_;
      if (e == 0 && from) {
        RELOCO_UNSAFE("init succeeded") {
          e = ::posix_spawn_file_actions_adddup2(&actions_, from->borrow().as_raw(), target);
        }
      }
      if (e != 0) {
        return reloco::unexpected(from_errno(e));
      }
      return {};
    }

#if RELOCO_HAS_SPAWN_CHDIR
    // Only after assign succeeded.
    result<void> change_directory(const string &path) noexcept {
      int e = 0;
      RELOCO_UNSAFE("init succeeded, and the path is NUL-terminated; it is copied") {
#if defined(__MAC_OS_X_VERSION_MIN_REQUIRED) && __MAC_OS_X_VERSION_MIN_REQUIRED >= 260000
        e = ::posix_spawn_file_actions_addchdir(&actions_, path.unsafe_c_str());
#else
        e = ::posix_spawn_file_actions_addchdir_np(&actions_, path.unsafe_c_str());
#endif
      }
      if (e != 0) {
        return reloco::unexpected(from_errno(e));
      }
      return {};
    }
#endif

    RELOCO_UNSAFE("callers use it while this object lives, after assign succeeded")
    [[nodiscard]] const posix_spawn_file_actions_t *get() const noexcept RELOCO_LIFETIMEBOUND { return &actions_; }

  private:
    posix_spawn_file_actions_t actions_{};
    int error_ = 0;
  };

  explicit command(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : arguments_(alloc), environment_(alloc) {}

  static result<void> add(vector<string> &to, string_view text) noexcept {
    result<string> copy = string::try_allocate(to.get_allocator(), text);
    if (!copy) {
      return reloco::unexpected(copy.error());
    }
    if (const auto r = to.try_push_back(std::move(*copy)); !r) {
      return reloco::unexpected(r.error());
    }
    return {};
  }

  // Whether two NAME=value texts have the same name.
  [[nodiscard]] static bool same_name(string_view a, string_view b) noexcept {
    const std::size_t end = a.find('=');
    return end != string_view::npos && b.starts_with(a.substr(0, end + 1));
  }

  [[nodiscard]] bool overrides(string_view entry) const noexcept {
    for (const string &own : environment_) {
      if (same_name(own.view(), entry)) {
        return true;
      }
    }
    return false;
  }

  RELOCO_UNSAFE("callers ensure no thread changes the environment while they use it")
  [[nodiscard]] static char **current_environment() noexcept {
    RELOCO_UNSAFE("this function's contract: callers ensure no thread changes the environment while they use it") {
#if defined(__APPLE__)
      return *::_NSGetEnviron();
#else
      return ::environ;
#endif
    }
  }

  // The child's end is always 3 or higher: were it 0, 1 or 2, setting up another standard descriptor could replace it.
  static result<void> open_ends(const child_stdio &stdio, bool is_input, allocator_ref alloc,
                                stdio_ends &ends) noexcept {
    switch (stdio.from_) {
    case child_stdio::source::inherit:
      break;
    case child_stdio::source::null: {
      result<string> path = string::try_allocate(alloc, "/dev/null");
      if (!path) {
        return reloco::unexpected(path.error());
      }
      fd_open_options options;
      options.read = is_input;
      options.write = !is_input;
      result<owned_c_fd> file = owned_c_fd::open(*path, options);
      if (!file) {
        return reloco::unexpected(file.error());
      }
      if (const result<void> r = lend(ends.childs, *file); !r) {
        return reloco::unexpected(r.error());
      }
      break;
    }
    case child_stdio::source::pipe: {
      result<pipe_ends> pipe = make_pipe();
      if (!pipe) {
        return reloco::unexpected(pipe.error());
      }
      if (const result<void> r = lend(ends.childs, is_input ? pipe->reader : pipe->writer); !r) {
        return reloco::unexpected(r.error());
      }
      ends.ours = is_input ? std::move(pipe->writer) : std::move(pipe->reader);
      break;
    }
    case child_stdio::source::file:
      if (const result<void> r = lend(ends.childs, *stdio.file_); !r) {
        return reloco::unexpected(r.error());
      }
      break;
    }
    return {};
  }

  static result<void> lend(optional<owned_c_fd> &to, const owned_c_fd &file) noexcept {
    result<owned_c_fd> copy = file.borrow().try_clone(); // 3 or higher
    if (!copy) {
      return reloco::unexpected(copy.error());
    }
    to = std::move(*copy);
    return {};
  }

  vector<string> arguments_;
  vector<string> environment_; // NAME=value
  optional<string> directory_;
  bool inherit_environment_ = true;
  bool kill_on_drop_ = false;
  child_stdio input_ = child_stdio::inherit();
  child_stdio output_ = child_stdio::inherit();
  child_stdio error_output_ = child_stdio::inherit();
};

} // namespace reloco::posix

#endif // RELOCO_HAS_POSIX_OS
