// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file wasm.hpp
 * @brief Runs plugins that others wrote, in any language that compiles to WebAssembly, without trusting them: in a
 * program, a kernel or a small device, with memory that you give and steps that you count.
 *
 * @code
 * // clang --target=wasm32 -Os -nostdlib -Wl,--no-entry,--export=blend,-z,stack-size=1024 plugin.c -o plugin.wasm
 * namespace wasm = reloco::wasm;
 *
 * auto plugin = wasm::program::load(bytes, words);              // expected<program, problem>: looks at all of it
 * if (!plugin) log(plugin.error().at, plugin.error().what);
 *
 * enum : std::uint32_t { log_text };
 * const reloco::array<wasm::host_function, 1> mine{{{"env", "log", "ii>", log_text}}};  // two i32, and no result
 * auto run = wasm::instance::make(*plugin, {mine}, more_words, memory);
 *
 * const auto blend = plugin->find_function("blend");           // result<function_id>
 * (void)run->begin(*blend, 3, 4);
 * const auto how = run->finish(1'000'000, [&](std::uint32_t, wasm::instance &i) {       // for each call of yours
 *   const auto text = i.bytes(i.argument<std::uint32_t>(0), i.argument<std::uint32_t>(1)); // or an error: refused
 *   if (text) log(*text);
 *   return text && i.give();
 * });
 * if (how == wasm::stop::done) use(run->returned<std::int32_t>().value_or(0));         // else run->why()
 * @endcode
 *
 * - **What a plugin can do**: calculate, use its own memory, and call the functions that you give it. It has no
 *   addresses of this program, and each access is checked. What goes wrong is a `trap`, and ends only the plugin.
 * - **What it can cost**: the memory and the words that you give, and the steps that you allow. Nothing is allocated,
 *   and nothing recurses. To check a module takes a small number of steps for each of its bytes.
 * - `run` does a number of steps and comes back; call it again to go on. So a plugin that never ends stops nothing, and
 *   a function of yours may take as long as it likes: until you `give` its results, the plugin waits. `finish` does
 *   both for functions that answer at once.
 * - The bytes of the module are used as they are, and can stay in flash. They must not change. Beside them there is a
 *   word of 8 bytes for each jump, and two for each function.
 * - Arguments from a plugin are not to be trusted either. Its addresses are good only after `bytes` has found them so.
 * - A module can have several instances, each with its own memory.
 * - **Saved and continued**: `save` writes down an instance at any pause, even within a function, and `restore` goes on
 *   from there: after a restart, or on another computer with another processor.
 * - **Floats** work everywhere. Unless `RELOCO_ENABLE_FLOAT` is defined (the same in every translation unit) they are
 *   calculated with integers, and no register for floats is touched; each result has the same bits. This program passes
 *   them on as `fixed_point` then: `value::f32(x)`, and `as<fixed_point<...>>()`.
 * - **Small memory**: a page has 64 KiB, and a module has at least one. With `-Wl,--page-size=1` (LLVM 21 or newer) it
 *   has the bytes that it needs, and no more.
 * - It is WebAssembly 2.0 but for vectors: what compilers make unless they are told otherwise. Not here: threads,
 *   exceptions, garbage collection, 64-bit addresses, tail calls, and modules that use each other's things.
 *   Programs that were compiled for WASI run with `wasm_wasi.hpp`.
 *   Limits: functions of 1 MiB with 16383 locals and as many values at once, and 255 parameters or results.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "detail/wasm_check.hpp"
#include "detail/wasm_code.hpp"
#include "detail/wasm_float.hpp"
#include "detail/wasm_run.hpp"
#include "detail/wasm_soft_float.hpp"
#include "detail/wasm_state.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "fixed_point.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "xxhash.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco::wasm {

/** @brief The number of a function in a module. */
enum class function_id : std::uint32_t {};
/** @brief The number of a global value in a module. */
enum class global_id : std::uint32_t {};

/** @brief A value with its type. Numbers become one by themselves: those of 32 bits an `i32`, whether signed or not. */
class value {
public:
  constexpr value() noexcept = default;
  constexpr value(wasm::type kind, std::uint64_t bits) noexcept : kind_(kind), bits_(bits) {}
  template <typename I, std::enable_if_t<std::is_integral_v<I> && (sizeof(I) == 4 || sizeof(I) == 8), int> = 0>
  constexpr value(I v) noexcept // NOLINT(google-explicit-constructor)
      : kind_(sizeof(I) == 4 ? wasm::type::i32 : wasm::type::i64), bits_(static_cast<std::make_unsigned_t<I>>(v)) {}
#if defined(RELOCO_ENABLE_FLOAT)
  value(float v) noexcept
      : kind_(wasm::type::f32), bits_(detail::from_float(v)) {} // NOLINT(google-explicit-constructor)
  value(double v) noexcept
      : kind_(wasm::type::f64), bits_(detail::from_float(v)) {} // NOLINT(google-explicit-constructor)
#endif
  /** @brief The f32 that is nearest to a `fixed_point`. */
  template <typename Rep, unsigned Fraction>
  [[nodiscard]] static constexpr value f32(fixed_point<Rep, Fraction> v) noexcept {
    return {wasm::type::f32, detail::soft_float<detail::binary32>::from_integer(v.raw(), -static_cast<int>(Fraction))};
  }
  template <typename Rep, unsigned Fraction>
  [[nodiscard]] static constexpr value f64(fixed_point<Rep, Fraction> v) noexcept {
    return {wasm::type::f64, detail::soft_float<detail::binary64>::from_integer(v.raw(), -static_cast<int>(Fraction))};
  }
  /** @brief A number that the module can keep and give back, but not look at. */
  [[nodiscard]] static constexpr value external(std::uint32_t number) noexcept {
    return {wasm::type::external, std::uint64_t{number} + 1U};
  }
  [[nodiscard]] static constexpr value reference(function_id f) noexcept {
    return {wasm::type::function, std::uint64_t{static_cast<std::uint32_t>(f)} + 1U};
  }

  [[nodiscard]] constexpr wasm::type kind() const noexcept { return kind_; }
  /** @brief As the module has them: of a float those of IEEE 754, and of a reference 1 more than the number, or 0. */
  [[nodiscard]] constexpr std::uint64_t bits() const noexcept { return bits_; }
  /** @brief It as a @p T, or `invalid_argument` if it has another type. An `i32` is signed or not, as you like.
   * A `fixed_point` is made from both sizes of floats, without what comes after its last bit; `out_of_range` if it has
   * no such number. */
  template <typename T> [[nodiscard]] result<T> as() const noexcept {
    if constexpr (is_fixed<T>::value) {
      return fixed<T>();
    } else {
      return plain<T>();
    }
  }
  /** @brief The number of `external`, or nothing. */
  [[nodiscard]] constexpr optional<std::uint32_t> external_number() const noexcept {
    return kind_ == wasm::type::external && bits_ != 0 ? optional<std::uint32_t>(static_cast<std::uint32_t>(bits_ - 1U))
                                                       : nullopt;
  }

private:
  template <typename T> struct is_fixed : std::false_type {};
  template <typename Rep, unsigned Fraction> struct is_fixed<fixed_point<Rep, Fraction>> : std::true_type {};

  template <typename T> [[nodiscard]] result<T> plain() const noexcept {
    if (kind_ != kind_of<T>()) {
      return reloco::unexpected(error::invalid_argument);
    }
    if constexpr (std::is_integral_v<T>) {
      return static_cast<T>(bits_);
#if defined(RELOCO_ENABLE_FLOAT)
    } else {
      return detail::to_float<T>(bits_);
#endif
    }
  }
  template <typename T> [[nodiscard]] result<T> fixed() const noexcept {
    if (kind_ == wasm::type::f32) {
      return fixed_from<T, detail::binary32>();
    }
    return kind_ == wasm::type::f64 ? fixed_from<T, detail::binary64>() : reloco::unexpected(error::invalid_argument);
  }
  template <typename T, typename F> [[nodiscard]] result<T> fixed_from() const noexcept {
    using soft = detail::soft_float<F>;
    using rep = typename T::rep_type;
    const auto i = soft::template to_integer<rep>(static_cast<typename F::bits>(bits_), static_cast<int>(T::frac_bits));
    if (i.is != soft::integer::state::good) {
      return reloco::unexpected(error::out_of_range);
    }
    return T::from_raw(static_cast<rep>(i.value));
  }
  template <typename T> [[nodiscard]] static constexpr wasm::type kind_of() noexcept {
    if constexpr (std::is_integral_v<T>) {
      static_assert(sizeof(T) == 4 || sizeof(T) == 8, "wasm: integers have 32 or 64 bits");
      return sizeof(T) == 4 ? wasm::type::i32 : wasm::type::i64;
    } else {
#if defined(RELOCO_ENABLE_FLOAT)
      static_assert(std::is_same_v<T, float> || std::is_same_v<T, double>, "wasm: it has no such type");
      return sizeof(T) == 4 ? wasm::type::f32 : wasm::type::f64;
#else
      static_assert(std::is_integral_v<T>,
                    "wasm: it has no such type; for float and double define RELOCO_ENABLE_FLOAT, or use a fixed_point");
      return wasm::type::i32;
#endif
    }
  }

  wasm::type kind_{wasm::type::i32};
  std::uint64_t bits_{0};
};

/** @brief A function that you give. In @p signature there is a letter for each parameter, then `>`, and one for each
 * result: `i` is an i32, `I` an i64, `f` an f32, `F` an f64, `r` a reference to a function and `x` one of yours. */
struct host_function {
  string_view module{};
  string_view name{};
  string_view signature{};
  std::uint32_t id{0}; ///< What you get when it is called.
};
/** @brief A value that you give. If the module can change it, it changes only its own. */
struct host_global {
  string_view module{};
  string_view name{};
  wasm::value value{};
};
/** @brief All that a plugin gets. What it does not ask for does no harm. */
struct RELOCO_POINTER host {
  span<const host_function> functions{};
  span<const host_global> globals{};
};

/** @brief The types of parameters or of results. */
class RELOCO_POINTER type_row {
public:
  explicit type_row(span<const std::byte> types RELOCO_LIFETIMEBOUND) noexcept : types_(types) {}
  [[nodiscard]] std::size_t size() const noexcept { return types_.size(); }
  [[nodiscard]] type operator[](std::size_t i) const noexcept { return static_cast<type>(types_[i]); }

private:
  span<const std::byte> types_;
};

/** @brief What a module asks for. */
struct RELOCO_POINTER wanted {
  enum class kind : std::uint8_t { function, table, memory, global };
  string_view module{};
  string_view name{};
  kind what{kind::function};
  std::size_t at{0}; ///< Where it stands in the module, as in `problem`.
};

/** @brief A module that was looked at, and is good. It refers to the bytes, and to the words where it notes more. */
class RELOCO_POINTER program {
public:
  /** @brief Looks at all of @p code, and takes the words that it needs, `words_used`, from the front of @p words. If
   * there are not enough, `problem::code` is `no_space`: try again with more. Two for each byte, and 17000 besides,
   * always are. */
  [[nodiscard]] static expected<program, problem> load(span<const std::byte> code RELOCO_LIFETIMEBOUND,
                                                       span<std::uint64_t> words RELOCO_LIFETIMEBOUND) noexcept {
    detail::checker c(code, words);
    if (!c.run()) {
      return reloco::unexpected(c.why());
    }
    return program(code, words.first(c.found().used), c.found());
  }

  [[nodiscard]] std::size_t words_used() const noexcept { return where_.used; }
  /** @brief The words for an instance with @p stack words for its calls. Tables can grow by @p table_room, if the
   * module has instructions for it. */
  [[nodiscard]] std::uint64_t words_for(std::uint32_t stack, std::uint32_t table_room = 0) const noexcept {
    std::uint64_t all = 0;
    for (std::uint32_t i = 0; i < where_.tables.count; ++i) {
      all += room_of(i, table_room);
    }
    return all + stack + detail::machine::fixed_words(where_);
  }
  /** @brief The bytes of memory that an instance has at the beginning, and so needs at least. */
  [[nodiscard]] std::uint64_t memory_size() const noexcept {
    return where_.memory ? std::uint64_t{where_.memory->least} << where_.memory->shift : 0;
  }
  /** @brief The most that it can ever use. */
  [[nodiscard]] std::uint64_t most_memory() const noexcept {
    return where_.memory ? std::uint64_t{where_.memory->most} << where_.memory->shift : 0;
  }

  /** @brief A function that the module exports; `not_found` if it does not. */
  [[nodiscard]] result<function_id> find_function(string_view name) const noexcept {
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t i, find(name, detail::extern_kind::function));
    return function_id{i};
  }
  [[nodiscard]] result<global_id> find_global(string_view name) const noexcept {
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t i, find(name, detail::extern_kind::global));
    return global_id{i};
  }
  /** @brief How many functions there are, with those of the host, which come first: all `function_id`s are below. */
  [[nodiscard]] std::uint32_t functions() const noexcept { return where_.functions.count; }
  [[nodiscard]] type_row parameters(function_id f) const noexcept { return row(signature_of(f).parameters()); }
  [[nodiscard]] type_row results(function_id f) const noexcept { return row(signature_of(f).results()); }

  /** @brief Calls @p f with each `wanted`: to tell a person what a plugin wants before it runs. */
  template <typename F> void for_each_import(F &&f) const {
    detail::reader r(code_, static_cast<std::uint32_t>(where_.imports.first));
    for (std::uint32_t i = 0; i < where_.imports.count; ++i) {
      f(read_import(r).what);
    }
  }

private:
  friend class instance;
  struct RELOCO_POINTER found_import {
    wanted what{};
    detail::global_entry global{};
  };

  program(span<const std::byte> code RELOCO_LIFETIMEBOUND, span<const std::uint64_t> words RELOCO_LIFETIMEBOUND,
          const detail::layout &where) noexcept
      : code_(code), words_(words), where_(where) {}

  [[nodiscard]] type_row row(const detail::type_list &l) const noexcept {
    return type_row(code_.subspan(l.at, l.count));
  }
  [[nodiscard]] detail::signature signature_of(function_id f) const noexcept {
    const auto i = static_cast<std::uint32_t>(f);
    RELOCO_ASSERT(i < where_.functions.count, "wasm: a function of another module");
    const std::size_t at = where_.functions.first + detail::function_entry::words * i;
    const auto e = detail::function_entry::from(words_[at], words_[at + 1U]);
    return detail::signature::from(words_[where_.types.first + e.type]);
  }
  [[nodiscard]] std::uint32_t room_of(std::uint32_t table, std::uint32_t more) const noexcept {
    const std::size_t at = where_.tables.first + detail::table_entry::words * table;
    const auto t = detail::table_entry::from(words_[at], words_[at + 1U]);
    return where_.grows_tables ? t.least + std::min(more, t.most - t.least) : t.least;
  }
  [[nodiscard]] static string_view text(detail::reader &r) noexcept {
    const std::uint32_t size = r.u32();
    return string_view::from_bytes(r.bytes(size));
  }
  /** @brief The next import; they were all found good. */
  [[nodiscard]] static found_import read_import(detail::reader &r) noexcept {
    found_import e;
    e.what.at = r.at();
    e.what.module = text(r);
    e.what.name = text(r);
    e.what.what = static_cast<wanted::kind>(r.byte());
    switch (e.what.what) {
    case wanted::kind::function:
      (void)r.u32();
      break;
    case wanted::kind::global:
      e.global.kind = static_cast<type>(r.byte());
      e.global.changes = r.byte() != 0;
      break;
    default: {
      if (e.what.what == wanted::kind::table) {
        (void)r.byte();
      }
      const std::uint32_t flags = r.u32();
      (void)r.u32();
      for (std::uint32_t more = (flags & 1U) + (flags >> 3U & 1U); more > 0; --more) {
        (void)r.u32();
      }
      break;
    }
    }
    return e;
  }
  [[nodiscard]] result<std::uint32_t> find(string_view name, detail::extern_kind kind) const noexcept {
    const auto all = words_.subspan(where_.exports.first, where_.exports.count);
    std::size_t from = 0;
    std::size_t end = all.size();
    while (from < end) {
      const std::size_t middle = from + (end - from) / 2;
      detail::reader r(code_, static_cast<std::uint32_t>(all[middle]));
      const string_view is = text(r);
      if (is == name) {
        const bool right = static_cast<detail::extern_kind>(r.byte()) == kind;
        return right ? result<std::uint32_t>(r.u32()) : reloco::unexpected(error::not_found);
      }
      if (is < name) {
        from = middle + 1U;
      } else {
        end = middle;
      }
    }
    return reloco::unexpected(error::not_found);
  }

  span<const std::byte> code_;
  span<const std::uint64_t> words_;
  detail::layout where_;
};

/** @brief A module with its memory and its values, that can run. One function runs at a time. */
class RELOCO_POINTER instance {
public:
  /**
   * @brief Makes an instance with what the host gives it. @p words: as `program::words_for` says; what is more than
   * that is for the stack. @p memory: at least `program::memory_size` bytes, and it can grow as long as there are more.
   *
   * If the module has a function that runs first, it is as if that was called with `begin`: call `run` or `finish`.
   *
   * `problem::code`: `not_found`, the module asks for something that is not in @p given; `invalid_argument`, or has
   * another type there; `no_space`, too few words or bytes; `out_of_bounds`, its data do not fit into its memory.
   */
  [[nodiscard]] static expected<instance, problem> make(const program &m, const host &given,
                                                        span<std::uint64_t> words RELOCO_LIFETIMEBOUND,
                                                        span<std::byte> memory RELOCO_LIFETIMEBOUND,
                                                        std::uint32_t table_room = 0) noexcept {
    instance i(m, words, memory);
    if (const auto wrong = i.prepare(given, table_room)) {
      return reloco::unexpected(*wrong);
    }
    return i;
  }

  [[nodiscard]] const program &of() const noexcept RELOCO_LIFETIMEBOUND { return program_; }

  // ---- Calling a function of the module
  // ------------------------------------------------------------------------------

  /** @brief Calls a function, which `run` then goes through. `invalid_argument`: it has other parameters. `busy`: one
   * is running; `abandon` it first. `no_space`: the stack is too small for it. */
  [[nodiscard]] result<void> begin(function_id f, span<const value> arguments) noexcept {
    if (runs_) {
      return reloco::unexpected(error::busy);
    }
    const detail::signature s = program_.signature_of(f);
    if (!are(arguments, s.parameters())) {
      return reloco::unexpected(error::invalid_argument);
    }
    return begin_at(static_cast<std::uint32_t>(f), arguments);
  }
  template <typename... T> [[nodiscard]] result<void> begin(function_id f, T... arguments) noexcept {
    const array<value, sizeof...(T) + 1U> all{{value(arguments)..., value()}};
    return begin(f, all.as_span().first(sizeof...(T)));
  }
  /** @brief Goes on for at most @p steps instructions. Those for many bytes at once count as more, but are done whole.
   */
  [[nodiscard]] stop run(std::uint64_t steps) noexcept { return go_on(steps); }
  /** @brief Goes on to the end, or for @p steps. @p answer is called with the `id` of each function of yours and this
   * instance, and says whether it has called `give`; if not, the plugin is over. */
  template <typename F> [[nodiscard]] stop finish(std::uint64_t steps, F &&answer) {
    for (;;) {
      const stop s = go_on(steps);
      if (s != stop::host_call) {
        return s;
      }
      if (!answer(host_id(), *this) || waits_) {
        return refuse();
      }
    }
  }
  /** @brief Forgets the function that is running. The memory stays as it is. */
  void abandon() noexcept {
    runs_ = false;
    waits_ = false;
  }
  [[nodiscard]] bool is_running() const noexcept { return runs_; }
  /** @brief How many steps all calls together have taken so far: what the plugin has cost. */
  [[nodiscard]] std::uint64_t steps_taken() const noexcept { return taken_; }
  /** @brief Why it was stopped, after `stop::trap`. */
  [[nodiscard]] trap why() const noexcept { return refused_ ? trap::refused : machine_.why(); }
  /** @brief The place in the module right after the last instruction that it began: `llvm-objdump` and others show it.
   */
  [[nodiscard]] std::size_t where() const noexcept { return machine_.state().pc; }

  /** @brief How many results the last function gave: none unless `run` or `finish` said `stop::done`. */
  [[nodiscard]] std::size_t results() const noexcept { return done_ ? given_.count : 0; }
  /** @brief One of them. */
  [[nodiscard]] value returned_value(std::size_t i = 0) const noexcept {
    RELOCO_ASSERT(i < results(), "wasm: no such result");
    return {detail::type_at(program_.code_, given_, static_cast<std::uint32_t>(i)), machine_.stack()[i]};
  }
  /** @brief One of them as a @p T. `invalid_argument`: it has another type, or there are not so many; that is for the
   * module to decide. Nor are there any after a trap. */
  template <typename T> [[nodiscard]] result<T> returned(std::size_t i = 0) const noexcept {
    if (i >= results()) {
      return reloco::unexpected(error::invalid_argument);
    }
    return returned_value(i).template as<T>();
  }

  // ---- Answering a call of a function of the host, after `stop::host_call`
  // -------------------------------------------

  /** @brief `host_function::id`. */
  [[nodiscard]] std::uint32_t host_id() const noexcept {
    return static_cast<std::uint32_t>(machine_.host_function(machine_.called()));
  }
  [[nodiscard]] value argument_value(std::size_t i) const noexcept {
    const detail::type_list all = called_signature().parameters();
    RELOCO_ASSERT(waits_ && i < all.count, "wasm: no such argument");
    return {detail::type_at(program_.code_, all, static_cast<std::uint32_t>(i)),
            machine_.stack()[machine_.state().top - all.count + i]};
  }
  /** @brief An argument. Its type is that of `host_function::signature`, so another one is a mistake of the host. */
  template <typename T> [[nodiscard]] T argument(std::size_t i) const noexcept {
    const result<T> v = argument_value(i).template as<T>();
    RELOCO_ASSERT(v.has_value(), "wasm: the signature of the function has another type there");
    return *v;
  }
  /** @brief Gives the results, which have to be as in `host_function::signature`: else `invalid_argument`. */
  [[nodiscard]] result<void> give(span<const value> results) noexcept {
    const detail::signature s = called_signature();
    if (!waits_ || !are(results, s.results())) {
      return reloco::unexpected(error::invalid_argument);
    }
    const std::size_t at = machine_.state().top - s.takes;
    put(results, at);
    machine_.state().top = at + s.gives;
    waits_ = false;
    return {};
  }
  template <typename... T> [[nodiscard]] result<void> give(T... results) noexcept {
    const array<value, sizeof...(T) + 1U> all{{value(results)..., value()}};
    return give(all.as_span().first(sizeof...(T)));
  }
  /** @brief Ends the plugin instead. */
  stop refuse() noexcept {
    abandon();
    refused_ = true;
    return stop::trap;
  }

  // ---- Saving it, and going on later or elsewhere
  // --------------------------------------------------------------------

  /**
   * @brief Writes down all that it has and how far it is: its memory without what is 0, tables, values, and the calls
   * that are running. Possible at any time between two `run`s, and while it waits for the host. Results of a function
   * that is done are not kept, nor values that never change, which are those of the `host`.
   *
   * @p write gets a `span<const std::byte>` several times, and returns `result<void>`; the first error ends it. The
   * bytes are the same on all processors.
   */
  template <typename F> [[nodiscard]] result<void> save_with(F &&write) const noexcept {
    detail::state_writer<std::remove_reference_t<F>> w(write);
    write_state(w);
    return w.finish();
  }
  /** @brief The same into @p out: how many bytes it has used, or `no_space`. */
  [[nodiscard]] result<std::size_t> save(span<std::byte> out) const noexcept {
    std::size_t used = 0;
    RELOCO_RETURN_IF_ERROR(save_with([out, &used](span<const std::byte> b) noexcept -> result<void> {
      if (b.size() > out.size() - used) {
        return reloco::unexpected(error::no_space);
      }
      out.subspan(used, b.size()).copy_from(b);
      used += b.size();
      return {};
    }));
    return used;
  }
  /**
   * @brief Becomes what was saved, and can go on from there. It has to be an instance of the same module; its words
   * and its memory may have other sizes, if there is enough room. Functions of the host keep no state here: what they
   * know, such as open files, is for you to save.
   *
   * What is read may come from anybody: a state that the module could not be in is refused, so it is no more dangerous
   * than the module itself. But it can have any values in it, as if the module had calculated them.
   *
   * @p read fills a `span<std::byte>`, and returns `result<void>`. @p work: as many words as `program::load` needed,
   * and two for each call that is running; none if no function was. They are free again afterwards.
   *
   * `invalid_argument`: of another module. `bad_message`: damaged, or not possible. `no_space`: too few words or bytes
   * of memory. After an error, nothing runs, and its memory and values are partly those that were read.
   */
  template <typename F> [[nodiscard]] result<void> restore_with(F &&read, span<std::uint64_t> work) noexcept {
    detail::state_reader<std::remove_reference_t<F>> r(read);
    abandon();
    first_ = nullopt;
    done_ = false;
    refused_ = false;
    return read_state(r, work);
  }
  /** @brief The same from @p in, all of which has to be the state. */
  [[nodiscard]] result<void> restore(span<const std::byte> in, span<std::uint64_t> work) noexcept {
    span<const std::byte> rest = in;
    RELOCO_RETURN_IF_ERROR(restore_with(
        [&rest](span<std::byte> out) noexcept -> result<void> {
          if (out.size() > rest.size()) {
            return reloco::unexpected(error::bad_message);
          }
          out.copy_from(rest.first(out.size()));
          rest = rest.subspan(out.size());
          return {};
        },
        work));
    if (!rest.empty()) {
      abandon();
      return reloco::unexpected(error::bad_message);
    }
    return {};
  }

  // ---- What the module has
  // -------------------------------------------------------------------------------------------

  /** @brief All of its memory. It can have moved its things, and the memory can have grown, after each `run`. */
  [[nodiscard]] span<std::byte> memory() noexcept RELOCO_LIFETIMEBOUND { return machine_.memory(); }
  /** @brief The @p size bytes at @p address of the module, if it has them: else `out_of_bounds`. */
  [[nodiscard]] result<span<std::byte>> bytes(std::uint32_t address, std::uint32_t size) noexcept RELOCO_LIFETIMEBOUND {
    const auto all = machine_.memory();
    if (address > all.size() || size > all.size() - address) {
      return reloco::unexpected(error::out_of_bounds);
    }
    return all.subspan(address, size);
  }
  [[nodiscard]] value global(global_id g) const noexcept {
    const std::uint32_t i = checked(g);
    return {machine_.global(i).kind, machine_.value_of_global(i)};
  }
  /** @brief Changes a global value: `invalid_argument` if it has another type, or never changes. */
  [[nodiscard]] result<void> set_global(global_id g, value v) noexcept {
    const std::uint32_t i = checked(g);
    if (!machine_.global(i).changes || machine_.global(i).kind != v.kind() || !is_possible(v)) {
      return reloco::unexpected(error::invalid_argument);
    }
    machine_.value_of_global(i) = v.bits();
    return {};
  }

private:
  instance(const program &m, span<std::uint64_t> words RELOCO_LIFETIMEBOUND,
           span<std::byte> memory RELOCO_LIFETIMEBOUND) noexcept
      : program_(m), machine_(m.code_, m.words_, m.where_, words, memory), words_(words), room_(memory.size()) {}

  [[nodiscard]] std::uint32_t checked(global_id g) const noexcept {
    const auto i = static_cast<std::uint32_t>(g);
    RELOCO_ASSERT(i < program_.where_.globals.count, "wasm: a global of another module");
    return i;
  }
  [[nodiscard]] detail::signature called_signature() const noexcept {
    return program_.signature_of(function_id{machine_.called()});
  }
  /** @brief Whether a reference to a function is one of the module. */
  [[nodiscard]] bool is_possible(const value &v) const noexcept {
    return v.kind() != type::function || v.bits() <= program_.where_.functions.count;
  }
  [[nodiscard]] bool are(span<const value> values, const detail::type_list &types) const noexcept {
    bool right = values.size() == types.count;
    for (std::uint32_t i = 0; right && i < types.count; ++i) {
      right = values[i].kind() == detail::type_at(program_.code_, types, i) && is_possible(values[i]);
    }
    return right;
  }
  void put(span<const value> values, std::size_t at) const noexcept {
    for (const value &v : values) {
      machine_.stack()[at++] = v.bits();
    }
  }
  [[nodiscard]] result<void> begin_at(std::uint32_t f, span<const value> arguments) noexcept {
    const bool mine = f >= program_.where_.imported_functions;
    const detail::signature s = program_.signature_of(function_id{f});
    const auto stack = machine_.stack();
    detail::registers r;
    if (stack.size() < std::max(s.takes, s.gives)) {
      return reloco::unexpected(error::no_space);
    }
    put(arguments, 0);
    r.top = s.takes;
    if (mine && !machine_.enter(r, f)) {
      return reloco::unexpected(error::no_space);
    }
    machine_.state() = r;
    first_ = mine ? nullopt : optional<std::uint32_t>(f); // it only passes on one of the host
    given_ = s.results();
    runs_ = true;
    done_ = false;
    refused_ = false;
    return {};
  }
  [[nodiscard]] stop go_on(std::uint64_t &steps) noexcept {
    if (!runs_) {
      return stop::done;
    }
    if (waits_) {
      return stop::host_call;
    }
    stop s = stop::done;
    if (first_) {
      machine_.call_host(*first_);
      first_ = nullopt;
      s = stop::host_call;
    } else {
      const std::uint64_t had = steps;
      s = machine_.run(steps);
      taken_ += had - steps;
    }
    waits_ = s == stop::host_call;
    runs_ = s == stop::host_call || s == stop::out_of_steps;
    done_ = s == stop::done;
    return s;
  }

  /** @brief Whether @p types are those that the letters stand for. */
  [[nodiscard]] static bool reads(string_view letters, const type_row &types) noexcept {
    bool same = letters.size() == types.size();
    for (std::size_t i = 0; same && i < types.size(); ++i) {
      constexpr string_view all = "iIfFrx";
      constexpr array<type, 6> kinds{{type::i32, type::i64, type::f32, type::f64, type::function, type::external}};
      const auto at = all.find(letters[i]);
      same = at < kinds.size() && kinds[at] == types[i];
    }
    return same;
  }
  [[nodiscard]] static bool fits(const host_function &h, const type_row &takes, const type_row &gives) noexcept {
    const auto at = h.signature.find('>');
    return at < h.signature.size() && reads(h.signature.substr(0, at), takes) &&
           reads(h.signature.substr(at + 1U), gives);
  }
  /** @brief Finds what the module asks for. */
  [[nodiscard]] optional<problem> bind(const host &given) noexcept {
    detail::reader r(program_.code_, static_cast<std::uint32_t>(program_.where_.imports.first));
    std::uint32_t functions = 0;
    std::uint32_t globals = 0;
    for (std::uint32_t i = 0; i < program_.where_.imports.count; ++i) {
      const auto e = program::read_import(r);
      const auto named = [&e](const auto &h) noexcept { return h.module == e.what.module && h.name == e.what.name; };
      if (e.what.what == wanted::kind::function) {
        const auto h = std::find_if(given.functions.begin(), given.functions.end(), named);
        if (h == given.functions.end()) {
          return problem{error::not_found, e.what.at, "the host has no such function"};
        }
        const function_id f{functions};
        if (!fits(*h, program_.parameters(f), program_.results(f))) {
          return problem{error::invalid_argument, e.what.at, "the function of the host has other types"};
        }
        machine_.host_function(functions++) = h->id;
      } else if (e.what.what == wanted::kind::global) {
        const auto h = std::find_if(given.globals.begin(), given.globals.end(), named);
        if (h == given.globals.end()) {
          return problem{error::not_found, e.what.at, "the host has no such value"};
        }
        if (h->value.kind() != e.global.kind || !is_possible(h->value)) {
          return problem{error::invalid_argument, e.what.at, "the value of the host has another type"};
        }
        machine_.value_of_global(globals++) = h->value.bits();
      }
    }
    return nullopt;
  }
  [[nodiscard]] optional<problem> prepare(const host &given, std::uint32_t table_room) noexcept {
    const detail::layout w = program_.where_;
    const std::uint64_t need = program_.words_for(0, table_room);
    if (need > words_.size() || need >= 0xFFFFFFFFU) {
      return problem{error::no_space, 0, "it needs more words"};
    }
    if (program_.memory_size() > room_) {
      return problem{error::no_space, 0, "it needs more memory"};
    }
    const auto stack = static_cast<std::uint32_t>(need);
    words_.first(stack).fill(0);
    machine_.set_stack(stack);
    if (w.memory) {
      machine_.set_pages(w.memory->least);
      machine_.memory().fill(std::byte{0});
    }
    if (const auto wrong = bind(given)) {
      return wrong;
    }
    for (std::uint32_t i = w.imported_globals; i < w.globals.count; ++i) {
      machine_.value_of_global(i) = machine_.constant(machine_.global(i).at);
    }
    for (std::uint32_t i = 0; i < w.tables.count; ++i) {
      machine_.table_word(i) = detail::table_head{machine_.table(i).least, program_.room_of(i, table_room)}.packed();
    }
    for (std::uint32_t i = 0; i < w.elements.count; ++i) {
      const auto s = machine_.segment(w.elements, i);
      if (s.mode == detail::segment_mode::active) {
        const auto all = machine_.references(s.table);
        const auto to = static_cast<std::uint32_t>(machine_.constant(s.offset));
        if (to > all.size() || s.count > all.size() - to) {
          return problem{error::out_of_bounds, s.offset, "its elements do not fit into its table"};
        }
        machine_.copy_elements(s, 0, all.subspan(to, s.count));
      }
      if (s.mode != detail::segment_mode::passive) {
        machine_.set_gone(true, i);
      }
    }
    for (std::uint32_t i = 0; i < w.data.count; ++i) {
      const auto s = machine_.segment(w.data, i);
      if (s.mode == detail::segment_mode::active) {
        const auto all = machine_.memory();
        const auto to = static_cast<std::uint32_t>(machine_.constant(s.offset));
        if (to > all.size() || s.count > all.size() - to) {
          return problem{error::out_of_bounds, s.offset, "its data do not fit into its memory"};
        }
        if (s.count != 0) {
          all.subspan(to, s.count).copy_from(program_.code_.subspan(s.at, s.count));
        }
        machine_.set_gone(false, i);
      }
    }
    if (w.start && !begin_at(*w.start, {})) {
      return problem{error::no_space, 0, "its first function needs more words for the stack"};
    }
    return nullopt;
  }

  // Saving and restoring.

  [[nodiscard]] static std::uint64_t sum_of(span<const std::byte> code) noexcept {
    xxh64_hasher h;
    h.write(code);
    return h.finish();
  }
  [[nodiscard]] detail::activity doing() const noexcept {
    using detail::activity;
    if (!runs_) {
      return activity::nothing;
    }
    if (first_) {
      return activity::first;
    }
    if (waits_) {
      return activity::waiting;
    }
    return machine_.state().function == 0 ? activity::answered : activity::running;
  }
  template <typename W> void write_state(W &w) const noexcept {
    const detail::layout &m = program_.where_;
    w.number(detail::state_magic);
    w.fixed(sum_of(program_.code_));
    w.number(taken_);
    for (std::uint32_t i = 0; i < m.globals.count; ++i) {
      if (machine_.global(i).changes) {
        w.number(machine_.value_of_global(i));
      }
    }
    for (std::uint32_t i = 0; i < m.tables.count; ++i) {
      const auto all = machine_.references(i);
      w.number(all.size());
      for (const std::uint64_t v : all) {
        w.number(v);
      }
    }
    for (const bool element : {true, false}) {
      const std::uint32_t count = element ? m.elements.count : m.data.count;
      for (std::uint32_t i = 0; i < count; ++i) {
        w.number(machine_.is_gone(element, i) ? 1U : 0U);
      }
    }
    w.number(machine_.pages());
    write_memory(w);
    const detail::activity now = doing();
    w.number(static_cast<std::uint8_t>(now));
    if (now == detail::activity::nothing) {
      return;
    }
    if (now != detail::activity::running) {
      w.number(first_.value_or(machine_.called()));
    }
    const detail::registers &r = machine_.state();
    w.number(r.function);
    w.number(r.pc);
    w.number(r.locals);
    w.number(r.top);
    for (const std::uint64_t v : machine_.stack().first(r.top)) {
      w.number(v);
    }
  }
  /** @brief How many blocks of the memory from @p from on are all 0, or are not. */
  [[nodiscard]] static std::size_t blocks_from(span<const std::byte> all, std::size_t from, bool empty) noexcept {
    std::size_t n = 0;
    for (auto rest = all.subspan(from); !rest.empty(); ++n) {
      const auto block = rest.first(std::min(rest.size(), detail::state_block));
      const bool zeros =
          std::all_of(block.begin(), block.end(), [](std::byte b) noexcept { return b == std::byte{0}; });
      if (zeros != empty) {
        break;
      }
      rest = rest.subspan(block.size());
    }
    return n;
  }
  /** @brief In turns: how many blocks are 0, how many are not, and those. */
  template <typename W> void write_memory(W &w) const noexcept {
    const span<const std::byte> all = machine_.memory();
    for (std::size_t at = 0; at < all.size() && w.is_good();) {
      const std::size_t zeros = blocks_from(all, at, true);
      w.number(zeros);
      at += std::min(all.size() - at, zeros * detail::state_block);
      const std::size_t others = blocks_from(all, at, false);
      w.number(others);
      const std::size_t size = std::min(all.size() - at, others * detail::state_block);
      w.bytes(all.subspan(at, size));
      at += size;
    }
  }
  template <typename R> void read_memory(R &r) noexcept {
    const auto all = machine_.memory();
    for (std::size_t at = 0; at < all.size() && r.is_good();) {
      for (const bool empty : {true, false}) {
        const std::uint64_t left = all.size() - at;
        const std::uint64_t most = left / detail::state_block + (left % detail::state_block != 0 ? 1U : 0U);
        const std::uint64_t blocks = r.number(most);
        const auto part = all.subspan(at, static_cast<std::size_t>(std::min(left, blocks * detail::state_block)));
        if (empty) {
          part.fill(std::byte{0});
        } else {
          r.bytes(part);
          if (part.empty() && at != all.size()) {
            r.refuse(); // it would never end
          }
        }
        at += part.size();
      }
    }
  }
  template <typename R> [[nodiscard]] static std::uint64_t read_value(R &r, type t, std::uint32_t functions) noexcept {
    const std::uint64_t v = r.number();
    const bool right = detail::is_possible(t, v, functions);
    if (!right) {
      r.refuse();
    }
    return right ? v : 0;
  }
  template <typename R> [[nodiscard]] result<void> read_state(R &r, span<std::uint64_t> work) noexcept {
    const detail::layout m = program_.where_;
    const std::uint32_t functions = m.functions.count;
    if (r.number() != detail::state_magic) {
      r.refuse();
    }
    const std::uint64_t sum = r.fixed();
    if (r.is_good() && sum != sum_of(program_.code_)) {
      return reloco::unexpected(error::invalid_argument);
    }
    const std::uint64_t taken = r.number();
    for (std::uint32_t i = 0; i < m.globals.count; ++i) {
      if (const auto g = machine_.global(i); g.changes) {
        machine_.value_of_global(i) = read_value(r, g.kind, functions);
      }
    }
    for (std::uint32_t i = 0; i < m.tables.count; ++i) {
      const auto t = machine_.table(i);
      auto h = detail::table_head::from(machine_.table_word(i));
      const auto size = static_cast<std::uint32_t>(r.number(t.most));
      if (size < t.least) {
        r.refuse();
      }
      if (!r.is_good()) {
        return reloco::unexpected(r.why());
      }
      if (size > h.room) {
        return reloco::unexpected(error::no_space);
      }
      h.size = size;
      machine_.table_word(i) = h.packed();
      for (std::uint64_t &v : machine_.references(i)) {
        v = read_value(r, t.kind, functions);
      }
    }
    for (const bool element : {true, false}) {
      const std::uint32_t count = element ? m.elements.count : m.data.count;
      for (std::uint32_t i = 0; i < count; ++i) {
        machine_.set_gone(element, i, r.number(1) != 0);
      }
    }
    const detail::memory_entry limits = m.memory.value_or(detail::memory_entry{});
    const std::uint64_t pages = r.number(limits.most);
    if (pages < limits.least) {
      r.refuse();
    }
    if (!r.is_good()) {
      return reloco::unexpected(r.why());
    }
    if (pages > std::uint64_t{room_} >> limits.shift) {
      return reloco::unexpected(error::no_space);
    }
    machine_.set_pages(static_cast<std::uint32_t>(pages));
    read_memory(r);
    const auto was = static_cast<detail::activity>(r.number(static_cast<std::uint8_t>(detail::activity::answered)));
    detail::registers now;
    optional<std::uint32_t> host;
    if (was != detail::activity::nothing) {
      if (was != detail::activity::running) {
        host = static_cast<std::uint32_t>(r.number(functions));
      }
      now.function = static_cast<std::uint32_t>(r.number(functions));
      now.pc = static_cast<std::uint32_t>(r.number(0xFFFFFFFFU));
      now.locals = static_cast<std::size_t>(r.number(0xFFFFFFFFU));
      const std::uint64_t top = r.number(0xFFFFFFFFU);
      const auto stack = machine_.stack();
      if (r.is_good() && top > stack.size()) {
        return reloco::unexpected(error::no_space);
      }
      now.top = static_cast<std::size_t>(top);
      for (std::uint64_t &v : stack.first(now.top)) {
        v = r.number();
      }
    }
    r.finish();
    if (!r.is_good()) {
      return reloco::unexpected(r.why());
    }
    machine_.state() = now;
    RELOCO_RETURN_IF_ERROR(go_back_to(was, host, work));
    taken_ = taken;
    return {};
  }
  /** @brief Shows that the state of the machine is possible, and then is in it. */
  [[nodiscard]] result<void> go_back_to(detail::activity was, optional<std::uint32_t> host,
                                        span<std::uint64_t> work) noexcept {
    using detail::activity;
    if (was == activity::nothing) {
      return {};
    }
    if (host && *host >= program_.where_.imported_functions) {
      return reloco::unexpected(error::bad_message);
    }
    std::uint32_t begun = host.value_or(0);
    if (machine_.state().function != 0) {
      if (was != activity::running && was != activity::waiting) {
        return reloco::unexpected(error::bad_message);
      }
      RELOCO_ASSIGN_OR_RETURN(begun, prove(host, work));
      machine_.be_back();
    } else if (!host || !is_of_host(was, *host)) {
      return reloco::unexpected(error::bad_message);
    }
    if (host) {
      machine_.call_host(*host);
    }
    if (was == activity::first) {
      first_ = host;
    }
    given_ = program_.signature_of(function_id{begun}).results();
    waits_ = was == activity::waiting;
    runs_ = true;
    return {};
  }
  /** @brief Whether the stack has just what the function @p f of the host takes, or has given. */
  [[nodiscard]] bool is_of_host(detail::activity was, std::uint32_t f) const noexcept {
    const detail::signature s = program_.signature_of(function_id{f});
    const detail::type_list all = was == detail::activity::answered ? s.results() : s.parameters();
    const detail::registers &r = machine_.state();
    bool right = r.top == all.count && r.pc == 0 && r.locals == 0 && machine_.stack().size() >= s.gives;
    for (std::uint32_t i = 0; right && i < all.count; ++i) {
      right = detail::is_possible(detail::type_at(program_.code_, all, i), machine_.stack()[i],
                                  program_.where_.functions.count);
    }
    return right;
  }
  /** @brief Goes through the module once more, to see that its calls can be as they are: gives the first one. */
  [[nodiscard]] result<std::uint32_t> prove(optional<std::uint32_t> host, span<std::uint64_t> work) noexcept {
    detail::proof p(machine_, program_.where_.functions.count, program_.where_.imported_functions, host);
    RELOCO_RETURN_IF_ERROR(p.find_calls());
    const std::size_t calls = p.calls();
    if (work.size() / 2U < calls) {
      return reloco::unexpected(error::no_space);
    }
    const auto [for_checker, for_calls] = work.split_at(work.size() - 2U * calls);
    p.sort_calls(for_calls);
    detail::checker c(program_.code_, for_checker);
    if (!c.run(p)) {
      return reloco::unexpected(c.why().code);
    }
    if (!p.is_done()) {
      return reloco::unexpected(error::bad_message);
    }
    return p.outermost();
  }

  program program_;
  detail::machine machine_;
  span<std::uint64_t> words_;
  std::size_t room_;
  detail::type_list given_{};
  optional<std::uint32_t> first_{};
  bool runs_{false};
  bool done_{false}; // it came to its end, so there are results
  std::uint64_t taken_{0};
  bool waits_{false};
  bool refused_{false};
};

} // namespace reloco::wasm
