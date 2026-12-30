// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file plugin.hpp
 * @brief Plugins: finds them, loads what they depend on, starts them in the right order, and lets them offer services
 * to the program and to each other. In memory of the caller, without an operating system.
 *
 * @code
 * // what both sides know
 * struct codec {
 *   virtual reloco::result<std::size_t> decode(reloco::span<const std::byte> in, reloco::span<std::byte> out) const
 *       noexcept = 0;
 * protected:
 *   ~codec() = default;
 * };
 * RELOCO_PLUGIN_INTERFACE(codec, "acme::codec", "1.2.0");
 *
 * // the plugin
 * class flac : public codec {
 * public:
 *   static reloco::result<flac> start(const reloco::plugin_host &host) noexcept;
 *   ...
 * };
 * static constexpr reloco::array<reloco_plugin_service, 1> offers{{reloco::plugin_offer<flac, codec>()}};
 * RELOCO_PLUGIN(reloco::plugin_descriptor<flac>("flac", "1.0.3", {}, offers.as_span()));
 *
 * // the program; the loader is that of plugin_directory.hpp, or one that the system defines
 * reloco::array<reloco::plugin_slot<reloco::plugin_directory_tag>, 32> memory;
 * reloco::plugin_manager<reloco::plugin_directory_tag> plugins(directories, memory.as_span());
 * auto id = plugins.load("flac", "^1.0");                  // and all that it depends on
 * if (auto c = plugins.interface_of<codec>()) c->decode(in, out);
 * plugins.unload(*id);                                     // `busy` as long as another plugin needs it
 * @endcode
 *
 * - What a plugin offers borrows the manager, so that reloco-tidy reports what is used after a plugin may be gone.
 * - A C++ interface is found by its type, without RTTI: by the name and version that `RELOCO_PLUGIN_INTERFACE` gives
 *   it, and only if both sides lay out classes in the same way. A table of C functions is found by its name; what type
 *   it has is up to the caller, so that is unsafe.
 * - Dependencies are plugins by name, with the versions that will do. A plugin finds only services of the program and
 *   of plugins it depends on, as these outlive it.
 * - If anything fails while plugins are loaded, those that came with this call are stopped and unloaded again, and
 *   `last_failure()` says which plugin was the reason.
 *
 * How modules are loaded is up to `plugin_loader_traits<Tag>`, which the system or the program defines; see there.
 */

#include "allocator.hpp"
#include "array.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "inline_string.hpp"
#include "lifetime.hpp"
#include "mem.hpp"
#include "optional.hpp"
#include "phantom_borrow.hpp"
#include "plugin_abi.h"
#include "semver.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "type_id.hpp"
#include "value_ref.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

/**
 * @def RELOCO_PLUGIN_ABI_SALT
 * @brief A number that the program and its plugins have to agree on before they exchange C++ interfaces. Give it
 * another value whenever types that such interfaces pass change, for example with each release of your program.
 */
#ifndef RELOCO_PLUGIN_ABI_SALT
#define RELOCO_PLUGIN_ABI_SALT 0
#endif

namespace reloco {

/** @brief A name of a plugin that stays when the plugin is gone. */
using plugin_name = inline_string<RELOCO_PLUGIN_NAME_MAX>;

/** @brief What a loader is asked for: the plugin @p name, in a version that `version_requirement` finds good. */
struct RELOCO_POINTER plugin_request {
  string_view name;
  string_view version;
};

/** @brief A plugin, as seen from outside. */
struct RELOCO_POINTER plugin_info {
  string_view name;
  semantic_version version;
  bool requested{false}; ///< By `load`, not only by other plugins.
};

/**
 * @brief How a system loads plugins: specialize it for a tag of yours. It is an unsafe trait, as the manager believes
 * the descriptors and calls what is in them.
 *
 * @code
 * template <> struct RELOCO_UNSAFE("modules are signed, and mapped until unload") plugin_loader_traits<my_kernel> {
 *   using context_type = module_area;             // what the functions work with
 *   using module_type = module_handle;            // a loaded module: movable, and default construction is not needed
 *   static result<module_type> try_load(value_ref<context_type>, const plugin_request &) noexcept;
 *   static result<const reloco_plugin_descriptor &> descriptor(value_ref<context_type>, const module_type &) noexcept;
 *   static void unload(value_ref<context_type>, module_type) noexcept;
 *
 *   // each of these only if the system needs it
 *   static result<bool> next(value_ref<context_type>, string_view after, plugin_name &) noexcept;
 *   static result<void> approve(value_ref<context_type>, const module_type &, const plugin_info &) noexcept;
 *   static std::int32_t start(value_ref<context_type>, const module_type &, const reloco_plugin_descriptor &,
 *                             const reloco_plugin_host &, void *&state) noexcept;
 *   static void stop(value_ref<context_type>, const module_type &, const reloco_plugin_descriptor &, void *state)
 *       noexcept;
 *   static bool may_unload(value_ref<context_type>, const module_type &) noexcept;
 * };
 * @endcode
 *
 * - `try_load`: `not_found` if there is no such plugin; that is no failure if it is optional. A module that does not
 *   have a version that was asked for is found out by the manager.
 * - `unload` may wait until nobody runs code of the module any more (a grace period).
 * - `next`, for `load_all`: the first name in the order of `string_view` that comes after @p after; false if none does.
 * - `approve` can refuse a plugin before any of its functions is called.
 * - `start` and `stop` call the functions of the descriptor, in a way of the system: on another stack, in another
 *   protection domain, with a watchdog. They have to treat a null function as one that succeeds.
 * - `may_unload`: false if the system knows of users that the manager does not.
 */
template <typename Tag> struct plugin_loader_traits;

template <typename Tag> class plugin_manager;

/** @brief What went wrong. */
enum class plugin_problem : std::uint8_t {
  none,
  not_found,
  bad_descriptor, ///< Not a plugin, or one that says nonsense about itself.
  wrong_version,
  circular, ///< Plugins that need each other.
  no_room,  ///< More plugins than slots.
  refused,  ///< By the system (`approve`).
  start_failed,
  load_failed,
};
[[nodiscard]] constexpr string_view to_string_view(plugin_problem p) noexcept {
  switch (p) {
  case plugin_problem::none:
    return "none";
  case plugin_problem::not_found:
    return "not found";
  case plugin_problem::bad_descriptor:
    return "bad descriptor";
  case plugin_problem::wrong_version:
    return "wrong version";
  case plugin_problem::circular:
    return "circular dependency";
  case plugin_problem::no_room:
    return "too many plugins";
  case plugin_problem::refused:
    return "refused";
  case plugin_problem::start_failed:
    return "start failed";
  case plugin_problem::load_failed:
    return "load failed";
  }
  return "unknown";
}

/** @brief Why plugins were not loaded. */
struct plugin_failure {
  plugin_problem problem{plugin_problem::none};
  plugin_name plugin{};
  plugin_name needed_by{}; ///< The plugin that depends on it, if one does.
  std::int32_t code{0};    ///< What `start` returned.
};

/** @brief A loaded plugin. It names no other one once that plugin is unloaded. */
struct plugin_id {
  std::uint32_t slot;
  std::uint32_t generation;
  friend constexpr bool operator==(plugin_id a, plugin_id b) noexcept {
    return a.slot == b.slot && a.generation == b.generation;
  }
  friend constexpr bool operator!=(plugin_id a, plugin_id b) noexcept { return !(a == b); }
};

/** @brief The name and version of a C++ interface; `RELOCO_PLUGIN_INTERFACE` defines it. */
template <typename T> struct plugin_interface;

/**
 * @def RELOCO_PLUGIN_INTERFACE(T, name, version)
 * @brief Makes the class @p T an interface that plugins can offer, under a name that means this type everywhere (use
 * a qualified one). Who asks for it gets one of the same version or a later compatible one (`^version`). At global
 * scope, in the header that declares T; it also gives T its name for `type_id`.
 *
 * Functions may only be added after all others, with a new minor version, and nothing else may change without a new
 * major one.
 */
#define RELOCO_PLUGIN_INTERFACE(T, name_text, version_text)                                                            \
  RELOCO_TYPE_ID_NAME(T, name_text);                                                                                   \
  template <> struct reloco::plugin_interface<T> {                                                                     \
    static constexpr const char *RELOCO_STATIC_STR name = name_text;                                                   \
    static constexpr const char *RELOCO_STATIC_STR version = version_text;                                             \
    static constexpr const char *RELOCO_STATIC_STR requirement = "^" version_text;                                     \
  }

namespace detail::plugin {

/** @brief Nobody has so many, but nonsense in a descriptor might say so. */
inline constexpr std::size_t most_entries = 256;
inline constexpr std::size_t longest_text = 255;

/** @brief What the layout of C++ interfaces depends on; not 0. */
[[nodiscard]] constexpr std::uint64_t abi() noexcept {
  std::uint64_t h = 0xcbf29ce484222325U;
  auto mix = [&h](std::uint64_t v) noexcept { h = (h ^ v) * 0x100000001b3U; };
#if defined(_MSC_VER)
  mix(1);
#else
  mix(2); // Itanium C++ ABI
#endif
  mix(sizeof(void *));
  mix(sizeof(long));
  mix(sizeof(wchar_t));
  mix(sizeof(string_view));
  mix(sizeof(span<const std::byte>));
  mix(sizeof(optional<std::uint32_t>));
  mix(sizeof(result<std::uint32_t>));
  mix(sizeof(allocator_ref));
  mix(RELOCO_TYPE_ID_BY_NAME);
  mix(RELOCO_PLUGIN_ABI_SALT);
  return h != 0 ? h : 1;
}

/** @brief The text of a C string that is not too long. */
RELOCO_UNSAFE("callers pass null or a C string that lives as long as the plugin it is from")
[[nodiscard]] inline optional<string_view> text_of(const char *text) noexcept {
  RELOCO_UNSAFE("this function's contract; it reads no further than the terminator") {
    if (text == nullptr) {
      return nullopt;
    }
    std::size_t n = 0;
    while (n <= longest_text && text[n] != '\0') {
      ++n;
    }
    return n <= longest_text ? optional<string_view>(string_view(text, n)) : nullopt;
  }
}
/** @brief As above; any version will do if there is none. */
RELOCO_UNSAFE("callers pass null or a C string that lives as long as the plugin it is from")
[[nodiscard]] inline result<version_requirement> requirement_of(const char *text) noexcept {
  RELOCO_UNSAFE("this function's contract") {
    if (text == nullptr) {
      return version_requirement{};
    }
    const auto t = text_of(text);
    if (!t) {
      return reloco::unexpected(error::invalid_argument);
    }
    return version_requirement::parse(*t);
  }
}

/** @brief Names become names of files: nothing in them leads to another directory. */
[[nodiscard]] constexpr bool is_name(string_view name) noexcept {
  if (name.empty() || name.size() > RELOCO_PLUGIN_NAME_MAX || name[0] == '.') {
    return false;
  }
  for (const char c : name) {
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
          c == '.')) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] inline span<const reloco_plugin_dependency>
dependencies_of(const reloco_plugin_descriptor &d RELOCO_LIFETIMEBOUND) noexcept {
  RELOCO_UNSAFE("a descriptor's pointers go with their counts") { return {d.dependencies, d.dependency_count}; }
}
[[nodiscard]] inline span<const reloco_plugin_service>
services_of(const reloco_plugin_descriptor &d RELOCO_LIFETIMEBOUND) noexcept {
  RELOCO_UNSAFE("a descriptor's pointers go with their counts") { return {d.services, d.service_count}; }
}

struct RELOCO_POINTER identity {
  string_view name;
  semantic_version version;
};

/** @brief The name and version of a plugin, if all that its descriptor says makes sense: from then on, the names and
 * versions in it are known to be good. */
[[nodiscard]] RELOCO_NOINLINE inline result<identity>
check(const reloco_plugin_descriptor &d RELOCO_LIFETIMEBOUND) noexcept {
  const auto bad = reloco::unexpected(error::bad_message);
  if (d.magic != RELOCO_PLUGIN_MAGIC || d.size < sizeof(reloco_plugin_descriptor) ||
      d.dependency_count > most_entries || d.service_count > most_entries) {
    return bad;
  }
  RELOCO_UNSAFE("the texts of a descriptor are C strings, and its pointers go with their counts") {
    if ((d.dependency_count != 0 && d.dependencies == nullptr) || (d.service_count != 0 && d.services == nullptr)) {
      return bad;
    }
    for (const reloco_plugin_dependency &x : dependencies_of(d)) {
      const auto name = text_of(x.name);
      if (!name || !is_name(*name) || !requirement_of(x.version)) {
        return bad;
      }
    }
    for (const reloco_plugin_service &s : services_of(d)) {
      const auto name = text_of(s.name);
      const auto version = text_of(s.version);
      if (!name || name->empty() || !version || !semantic_version::parse(*version) ||
          (s.abi == 0 ? s.table == nullptr : s.object == nullptr)) {
        return bad;
      }
    }
    const auto name = text_of(d.name);
    const auto version = text_of(d.version);
    if (!name || !is_name(*name) || !version) {
      return bad;
    }
    const auto v = semantic_version::parse(*version);
    if (!v) {
      return bad;
    }
    return identity{*name, *v};
  }
}

/** @brief Which service somebody looks for. */
struct RELOCO_POINTER wanted {
  string_view name;
  version_requirement version;
  std::uint64_t abi;
  std::size_t size;
};
/** @brief The version of @p s if it is what @p w asks for. */
[[nodiscard]] inline optional<semantic_version> match(const reloco_plugin_service &s RELOCO_LIFETIMEBOUND,
                                                      const wanted &w) noexcept {
  RELOCO_UNSAFE("the texts of a service are C strings") {
    const auto name = text_of(s.name);
    const auto text = text_of(s.version);
    // A table may have more functions than the caller knows of; a class has to be the same.
    if (!name || !text || *name != w.name || s.abi != w.abi || (w.abi == 0 ? s.size < w.size : s.size != w.size)) {
      return nullopt;
    }
    const auto version = semantic_version::parse(*text);
    return version && w.version.matches(*version) ? optional<semantic_version>(*version) : nullopt;
  }
}

template <typename Traits, typename = void> struct can_list : std::false_type {};
template <typename Traits> struct can_list<Traits, std::void_t<decltype(&Traits::next)>> : std::true_type {};
template <typename Traits, typename = void> struct can_approve : std::false_type {};
template <typename Traits> struct can_approve<Traits, std::void_t<decltype(&Traits::approve)>> : std::true_type {};
template <typename Traits, typename = void> struct can_start : std::false_type {};
template <typename Traits> struct can_start<Traits, std::void_t<decltype(&Traits::start)>> : std::true_type {};
template <typename Traits, typename = void> struct can_stop : std::false_type {};
template <typename Traits> struct can_stop<Traits, std::void_t<decltype(&Traits::stop)>> : std::true_type {};
template <typename Traits, typename = void> struct can_refuse_unload : std::false_type {};
template <typename Traits>
struct can_refuse_unload<Traits, std::void_t<decltype(&Traits::may_unload)>> : std::true_type {};

[[nodiscard]] inline const void *itself(void *state RELOCO_LIFETIMEBOUND) noexcept { return state; }

} // namespace detail::plugin

/** @brief A table of C functions that a plugin or the program offers, with what they work on. */
template <typename Table> class RELOCO_POINTER plugin_table {
public:
  /** @brief Calls `(table.*function)(state, arguments...)`. */
  template <typename Function, typename... Args>
  decltype(auto) call(Function Table::*function, Args &&...args) const noexcept {
    return ((*table_).*function)(state_, std::forward<Args>(args)...);
  }
  [[nodiscard]] const Table &operator*() const noexcept { return *table_; }
  [[nodiscard]] const Table *operator->() const noexcept { return table_.pointer().get(); }
  /** @brief What the functions of the table get first. */
  [[nodiscard]] void *state() const noexcept { return state_; }

private:
  template <typename Tag> friend class plugin_manager;
  friend class plugin_host;
  plugin_table(const Table &table RELOCO_LIFETIMEBOUND, void *state RELOCO_LIFETIMEBOUND) noexcept
      : table_(table), state_(state) {}
  value_ref<const Table> table_;
  void *state_;
};

/** @brief What the program itself offers to all plugins. */
class RELOCO_POINTER plugin_host_service {
public:
  /** @brief The C++ interface @p object. */
  template <typename Interface>
  [[nodiscard]] static plugin_host_service of(const Interface &object RELOCO_LIFETIMEBOUND) noexcept {
    using known = plugin_interface<Interface>;
    plugin_host_service s;
    RELOCO_UNSAFE("plugins get the object as const again") {
      s.service_ = {known::name,       known::version, detail::plugin::abi(),
                    sizeof(Interface), nullptr,        &detail::plugin::itself};
      s.state_ = const_cast<void *>(static_cast<const void *>(std::addressof(object)));
    }
    return s;
  }
  /** @brief A table of C functions, which get @p state first. */
  template <typename Table>
  RELOCO_UNSAFE("callers pass a state that the functions of the table can work with, from any plugin that finds it")
  [[nodiscard]] static plugin_host_service
      table(const char *RELOCO_STATIC_STR name, const char *RELOCO_STATIC_STR version,
            const Table &functions RELOCO_LIFETIMEBOUND, void *state) noexcept {
    plugin_host_service s;
    s.service_ = {name, version, 0, sizeof(Table), std::addressof(functions), nullptr};
    s.state_ = state;
    return s;
  }

private:
  template <typename Tag> friend class plugin_manager;
  plugin_host_service() noexcept = default;
  reloco_plugin_service service_{};
  void *state_{nullptr};
};

/** @brief What a plugin in C++ gets when it starts. What it finds here may be kept until it stops. */
class RELOCO_POINTER plugin_host {
public:
  explicit plugin_host(const reloco_plugin_host &host RELOCO_LIFETIMEBOUND) noexcept : host_(host) {}

  /** @brief The C++ interface of the program, or of a plugin that this one depends on. */
  template <typename Interface>
  [[nodiscard]] result<const Interface &> interface_of() const noexcept RELOCO_LIFETIMEBOUND {
    using known = plugin_interface<Interface>;
    reloco_plugin_found found{};
    RELOCO_UNSAFE("the host fills found, and has compared the name, version and layout of the interface") {
      if (host_->find(host_.pointer().get(), known::name, known::requirement, detail::plugin::abi(), sizeof(Interface),
                      &found) != 0) {
        return reloco::unexpected(error::not_found);
      }
      return *static_cast<const Interface *>(found.object);
    }
  }
  /** @brief A table of C functions of the program, or of a plugin that this one depends on. */
  template <typename Table>
  RELOCO_UNSAFE("callers know that the service of this name has a table of type Table in these versions")
  [[nodiscard]] result<plugin_table<Table>> table(
      const char *RELOCO_STATIC_STR name, const char *RELOCO_STATIC_STR version) const noexcept RELOCO_LIFETIMEBOUND {
    reloco_plugin_found found{};
    RELOCO_UNSAFE("the host fills found; callers know the type of the table") {
      if (host_->find(host_.pointer().get(), name, version, 0, sizeof(Table), &found) != 0) {
        return reloco::unexpected(error::not_found);
      }
      return plugin_table<Table>(*static_cast<const Table *>(found.object), found.state);
    }
  }

private:
  value_ref<const reloco_plugin_host> host_;
};

/** @brief The memory for one plugin of a `plugin_manager`. */
template <typename Tag> class plugin_slot {
public:
  plugin_slot() noexcept = default;

private:
  friend class plugin_manager<Tag>;
  enum class phase : std::uint8_t { empty, loaded, resolved, placed, running };

  optional<typename plugin_loader_traits<Tag>::module_type> module_{};
  const reloco_plugin_descriptor *descriptor_{nullptr}; // of module_, unless empty
  void *state_{nullptr};
  detail::plugin::identity identity_{}; // of descriptor_
  std::uint64_t order_{0};              // a plugin has a greater one than all it depends on; 0: none yet
  std::uint32_t generation_{0};
  phase phase_{phase::empty};
  bool requested_{false};
};

/** @brief All plugins of a program, or of one part of it; see the file comment. It is not made for several threads at
 * once: keep it in a `guarded_mutex` if there are. */
template <typename Tag> class RELOCO_POINTER plugin_manager {
  using traits = plugin_loader_traits<Tag>;
  using slot = plugin_slot<Tag>;
  using phase = typename slot::phase;

public:
  using context_type = typename traits::context_type;

  /** @brief Has room for as many plugins as there are @p slots, which no other manager uses. All plugins can use
   * @p services. */
  plugin_manager(context_type &loader RELOCO_LIFETIMEBOUND, span<slot> slots RELOCO_LIFETIMEBOUND,
                 span<const plugin_host_service> services RELOCO_LIFETIMEBOUND = {}) noexcept
      : loader_(loader), slots_(slots), services_(services) {}
  plugin_manager(const plugin_manager &) = delete;
  plugin_manager &operator=(const plugin_manager &) = delete;
  /** @brief Stops and unloads all plugins, those last that others need. */
  ~plugin_manager() { unload_all(); }

  /**
   * @brief Loads the plugin @p name and all that it depends on, and starts them. If it runs already, it is only marked
   * as `requested`. `invalid_state` if it, or something it depends on, is there in another version, or if plugins
   * depend on each other; `capacity_exceeded` if there are too few slots; `bad_message` for a module that is no plugin;
   * `not_initialized` if one did not start; or an error of the loader.
   */
  [[nodiscard]] result<plugin_id> load(string_view name, string_view version = "*") noexcept {
    failure_ = plugin_failure{};
    const auto good = version_requirement::parse(version);
    if (!good || !detail::plugin::is_name(name)) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (const auto at = index_of(name)) {
      if (!good->matches(slots_[*at].identity_.version)) {
        return fail(plugin_problem::wrong_version, name, {}, error::invalid_state);
      }
      slots_[*at].requested_ = true;
      return id_of(*at);
    }
    const std::uint64_t before = last_order_;
    const auto at = add(plugin_request{name, version}, {});
    result<void> r = at ? resolve() : result<void>(reloco::unexpected(at.error()));
    if (r) {
      r = place();
    }
    if (r) {
      r = start(before);
    }
    if (!r) {
      drop_since(before);
      return reloco::unexpected(r.error());
    }
    slots_[*at].requested_ = true;
    return id_of(*at);
  }

  /** @brief Loads all plugins that the loader knows of, in the order of their names. Those that fail are left out, and
   * reported to @p failed: a function that takes a `const plugin_failure &`. Returns how many run then that did not
   * before. */
  template <typename Failed> [[nodiscard]] result<std::size_t> load_all(Failed &&failed) noexcept {
    static_assert(detail::plugin::can_list<traits>::value, "load_all needs plugin_loader_traits<Tag>::next");
    const std::size_t before = size();
    plugin_name last;
    for (;;) {
      plugin_name name;
      const auto more = traits::next(loader_, last.view(), name);
      if (!more) {
        return reloco::unexpected(more.error());
      }
      if (!*more) {
        return size() - before;
      }
      if (!(last.view() < name.view())) { // a loader that goes round in circles
        return reloco::unexpected(error::invalid_state);
      }
      if (!load(name.view())) {
        failed(static_cast<const plugin_failure &>(failure_));
      }
      last = name;
    }
  }
  [[nodiscard]] result<std::size_t> load_all() noexcept {
    return load_all([](const plugin_failure &) noexcept {});
  }

  /** @brief Stops and unloads one plugin; what it depends on stays. `busy` if a running plugin depends on it, or the
   * system still uses it; `not_found` if it is gone already. */
  [[nodiscard]] result<void> unload(plugin_id id) noexcept {
    if (!is_live(id)) {
      return reloco::unexpected(error::not_found);
    }
    if (has_users(id.slot) || !may_unload(id.slot)) {
      return reloco::unexpected(error::busy);
    }
    remove(id.slot);
    return {};
  }
  /** @brief Unloads the plugins that came only as dependencies and that none needs any more. Returns how many. */
  std::size_t unload_unused() noexcept {
    std::size_t n = 0;
    std::uint64_t below = last_order_ + 1;
    while (const auto at = latest(0, below)) { // users come before what they use
      below = slots_[*at].order_;
      if (!slots_[*at].requested_ && !has_users(*at) && may_unload(*at)) {
        remove(*at);
        ++n;
      }
    }
    return n;
  }
  /** @brief Stops and unloads all plugins, whatever the system says to it. */
  void unload_all() noexcept { drop_since(0); }

  /** @brief How many plugins run. */
  [[nodiscard]] std::size_t size() const noexcept {
    std::size_t n = 0;
    for (const slot &s : slots_) {
      n += s.phase_ == phase::running ? 1U : 0U;
    }
    return n;
  }
  [[nodiscard]] optional<plugin_id> find(string_view name) const noexcept {
    const auto at = index_of(name);
    return at ? optional<plugin_id>(id_of(*at)) : nullopt;
  }
  [[nodiscard]] optional<plugin_info> info(plugin_id id) const noexcept RELOCO_LIFETIMEBOUND {
    return is_live(id) ? optional<plugin_info>(info_of(id.slot)) : nullopt;
  }
  /** @brief Calls `visit(plugin_id, const plugin_info &)` for each plugin. */
  template <typename Visit> void for_each(Visit &&visit) const noexcept {
    for (std::size_t i = 0; i < slots_.size(); ++i) {
      if (slots_[i].phase_ == phase::running) {
        visit(id_of(i), info_of(i));
      }
    }
  }
  /** @brief Whether @p user needs @p used itself, not only by way of others. */
  [[nodiscard]] bool depends_on(plugin_id user, plugin_id used) const noexcept {
    return is_live(user) && is_live(used) && uses(user.slot, used.slot);
  }
  /** @brief Why the last `load` failed. */
  [[nodiscard]] const plugin_failure &last_failure() const noexcept RELOCO_LIFETIMEBOUND { return failure_; }

  /** @brief The C++ interface @p Interface, from the plugin that has the newest version of it. */
  template <typename Interface>
  [[nodiscard]] result<const Interface &> interface_of() const noexcept RELOCO_LIFETIMEBOUND {
    return typed<Interface>(nullopt);
  }
  /** @brief As above, from the plugin @p id only. */
  template <typename Interface>
  [[nodiscard]] result<const Interface &> interface_of(plugin_id id) const noexcept RELOCO_LIFETIMEBOUND {
    return is_live(id) ? typed<Interface>(id.slot) : result<const Interface &>(reloco::unexpected(error::not_found));
  }
  /** @brief Calls `visit(plugin_id, const Interface &)` for each plugin that offers the interface. */
  template <typename Interface, typename Visit> void for_each_interface(Visit &&visit) const noexcept {
    for (std::size_t i = 0; i < slots_.size(); ++i) {
      if (slots_[i].phase_ == phase::running) {
        if (const auto found = typed<Interface>(i)) {
          visit(id_of(i), *found);
        }
      }
    }
  }

  /** @brief The table of C functions called @p name, from the plugin that has the newest version of it. */
  template <typename Table>
  RELOCO_UNSAFE("callers know that the service of this name has a table of type Table in these versions")
  [[nodiscard]] result<plugin_table<Table>> table(string_view name,
                                                  string_view version = "*") const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("callers know the type of the table") { return raw_table<Table>(name, version, nullopt); }
  }
  /** @brief As above, from the plugin @p id only. */
  template <typename Table>
  RELOCO_UNSAFE("callers know that the service of this name has a table of type Table in these versions")
  [[nodiscard]] result<plugin_table<Table>> table(plugin_id id, string_view name,
                                                  string_view version = "*") const noexcept RELOCO_LIFETIMEBOUND {
    if (!is_live(id)) {
      return reloco::unexpected(error::not_found);
    }
    RELOCO_UNSAFE("callers know the type of the table") { return raw_table<Table>(name, version, id.slot); }
  }

private:
  /** @brief The best service so far. */
  struct RELOCO_POINTER candidate {
    reloco_plugin_found found{};
    semantic_version version{};
    bool any{false};
  };

  [[nodiscard]] const reloco_plugin_descriptor &descriptor(std::size_t i) const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(slots_[i].descriptor_ != nullptr, "plugin_manager: an empty slot has no descriptor");
    RELOCO_UNSAFE("it is not null, and the module it is in is loaded as long as the slot is not empty") {
      return *slots_[i].descriptor_;
    }
  }
  [[nodiscard]] plugin_id id_of(std::size_t i) const noexcept {
    return {static_cast<std::uint32_t>(i), slots_[i].generation_};
  }
  [[nodiscard]] plugin_info info_of(std::size_t i) const noexcept RELOCO_LIFETIMEBOUND {
    return {slots_[i].identity_.name, slots_[i].identity_.version, slots_[i].requested_};
  }
  [[nodiscard]] bool is_live(plugin_id id) const noexcept {
    return id.slot < slots_.size() && slots_[id.slot].generation_ == id.generation &&
           slots_[id.slot].phase_ == phase::running;
  }
  [[nodiscard]] optional<std::size_t> index_of(string_view name) const noexcept {
    for (std::size_t i = 0; i < slots_.size(); ++i) {
      if (slots_[i].phase_ != phase::empty && slots_[i].identity_.name == name) {
        return i;
      }
    }
    return nullopt;
  }
  [[nodiscard]] static string_view name_in(const reloco_plugin_dependency &d RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("the texts of a descriptor are C strings") {
      return detail::plugin::text_of(d.name).value_or(string_view());
    }
  }
  [[nodiscard]] static string_view version_in(const reloco_plugin_dependency &d RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("the texts of a descriptor are C strings") {
      return detail::plugin::text_of(d.version).value_or(string_view("*"));
    }
  }
  /** @brief An optional dependency that came later is not one: the user has started without it. */
  [[nodiscard]] bool uses(std::size_t user, std::size_t used) const noexcept {
    if (slots_[user].phase_ != phase::running || slots_[used].order_ >= slots_[user].order_) {
      return false;
    }
    for (const reloco_plugin_dependency &d : detail::plugin::dependencies_of(descriptor(user))) {
      if (name_in(d) == slots_[used].identity_.name) {
        return true;
      }
    }
    return false;
  }
  [[nodiscard]] bool has_users(std::size_t used) const noexcept {
    for (std::size_t i = 0; i < slots_.size(); ++i) {
      if (uses(i, used)) {
        return true;
      }
    }
    return false;
  }

  reloco::unexpected<error> fail(plugin_problem problem, string_view plugin, string_view needed_by, error e,
                                 std::int32_t code = 0) noexcept {
    failure_.problem = problem;
    (void)failure_.plugin.try_assign(plugin.substr(0, std::min(plugin.size(), failure_.plugin.max_size())));
    (void)failure_.needed_by.try_assign(needed_by);
    failure_.code = code;
    return reloco::unexpected(e);
  }

  /** @brief Loads one module into an empty slot, and sees whether it is what was asked for. */
  [[nodiscard]] RELOCO_NOINLINE result<std::size_t> add(const plugin_request &r, string_view needed_by) noexcept {
    std::size_t at = 0;
    while (at < slots_.size() && slots_[at].phase_ != phase::empty) {
      ++at;
    }
    if (at == slots_.size()) {
      return fail(plugin_problem::no_room, r.name, needed_by, error::capacity_exceeded);
    }
    auto module = traits::try_load(loader_, r);
    if (!module) {
      return fail(module.error() == error::not_found ? plugin_problem::not_found : plugin_problem::load_failed, r.name,
                  needed_by, module.error());
    }
    const auto described = describe(at, std::move(*module));
    const auto good = version_requirement::parse(r.version);
    if (!described || slots_[at].identity_.name != r.name) {
      remove(at);
      return fail(plugin_problem::bad_descriptor, r.name, needed_by, error::bad_message);
    }
    if (!good || !good->matches(slots_[at].identity_.version)) {
      remove(at);
      return fail(plugin_problem::wrong_version, r.name, needed_by, error::invalid_state);
    }
    return at;
  }
  [[nodiscard]] result<void> describe(std::size_t at, typename traits::module_type module) noexcept {
    slot &s = slots_[at];
    s.phase_ = phase::loaded;
    s.order_ = 0;
    s.requested_ = false;
    const typename traits::module_type &held = s.module_.emplace(std::move(module));
    const auto d = traits::descriptor(loader_, held);
    if (!d) {
      return reloco::unexpected(d.error());
    }
    RELOCO_UNSAFE("the descriptor stays where it is as long as the module is loaded, and the slot forgets it first") {
      const auto known = detail::plugin::check(*d);
      if (!known) {
        return reloco::unexpected(known.error());
      }
      s.descriptor_ = std::addressof(*d);
      s.identity_ = *known;
    }
    return {};
  }

  /** @brief Loads what the new plugins depend on, and what that depends on. */
  [[nodiscard]] result<void> resolve() noexcept {
    for (bool more = true; more;) {
      more = false;
      for (std::size_t i = 0; i < slots_.size(); ++i) {
        if (slots_[i].phase_ != phase::loaded) {
          continue;
        }
        more = true;
        slots_[i].phase_ = phase::resolved;
        if (const auto r = resolve(i); !r) {
          return r;
        }
      }
    }
    return {};
  }
  [[nodiscard]] result<void> resolve(std::size_t user) noexcept {
    const std::size_t count = descriptor(user).dependency_count;
    for (std::size_t n = 0; n < count; ++n) {
      const reloco_plugin_dependency d = detail::plugin::dependencies_of(descriptor(user))[n];
      const plugin_request r{name_in(d), version_in(d)};
      const string_view needed_by = slots_[user].identity_.name;
      if (const auto at = index_of(r.name)) {
        const auto good = version_requirement::parse(r.version);
        if (!good || !good->matches(slots_[*at].identity_.version)) {
          return fail(plugin_problem::wrong_version, r.name, needed_by, error::invalid_state);
        }
        continue;
      }
      if (const auto at = add(r, needed_by); !at) {
        if (d.optional != 0 && failure_.problem == plugin_problem::not_found) {
          failure_ = plugin_failure{};
          continue;
        }
        return reloco::unexpected(at.error());
      }
    }
    return {};
  }

  /** @brief Gives each new plugin its place in the order: after all that it depends on. */
  [[nodiscard]] result<void> place() noexcept {
    for (;;) {
      bool placed = false;
      optional<std::size_t> waiting;
      for (std::size_t i = 0; i < slots_.size(); ++i) {
        if (slots_[i].phase_ != phase::resolved) {
          continue;
        }
        if (is_ready(i)) {
          slots_[i].order_ = ++last_order_;
          slots_[i].phase_ = phase::placed;
          placed = true;
        } else if (!waiting) {
          waiting = i;
        }
      }
      if (!waiting) {
        return {};
      }
      if (!placed) {
        return fail_circular(*waiting);
      }
    }
  }
  [[nodiscard]] bool is_ready(std::size_t user) const noexcept { return !unplaced_need(user); }
  /** @brief What @p user depends on and that has no place yet. */
  [[nodiscard]] optional<std::size_t> unplaced_need(std::size_t user) const noexcept {
    for (const reloco_plugin_dependency &d : detail::plugin::dependencies_of(descriptor(user))) {
      if (const auto at = index_of(name_in(d)); at && slots_[*at].order_ == 0) {
        return at;
      }
    }
    return nullopt;
  }
  /** @brief Names two plugins of the circle that @p at is part of, or only waits for. */
  reloco::unexpected<error> fail_circular(std::size_t at) noexcept {
    std::size_t before = at;
    for (std::size_t n = 0; n <= slots_.size(); ++n) { // after so many steps it goes round
      before = at;
      at = unplaced_need(at).value_or(at);
    }
    return fail(plugin_problem::circular, slots_[at].identity_.name, slots_[before].identity_.name,
                error::invalid_state);
  }

  /** @brief Starts the plugins that were placed after @p before, in their order. */
  [[nodiscard]] result<void> start(std::uint64_t before) noexcept {
    for (std::uint64_t order = before + 1; order <= last_order_; ++order) {
      for (std::size_t i = 0; i < slots_.size(); ++i) {
        if (slots_[i].phase_ == phase::placed && slots_[i].order_ == order) {
          if (const auto r = start_one(i); !r) {
            return r;
          }
          break;
        }
      }
    }
    return {};
  }
  [[nodiscard]] result<void> start_one(std::size_t i) noexcept {
    if constexpr (detail::plugin::can_approve<traits>::value) {
      if (const auto r = traits::approve(loader_, *slots_[i].module_, info_of(i)); !r) {
        return fail(plugin_problem::refused, slots_[i].identity_.name, {}, r.error());
      }
    }
    void *state = nullptr;
    std::int32_t code = 0;
    RELOCO_UNSAFE("the plugin gets the manager only until its start returns, and only to look services up; the loader "
                  "vouches for the functions in the descriptor") {
      const starting call{this, i};
      const reloco_plugin_host host{sizeof(reloco_plugin_host), &call, &find_for_plugin};
      const reloco_plugin_descriptor &d = descriptor(i);
      if constexpr (detail::plugin::can_start<traits>::value) {
        code = traits::start(loader_, *slots_[i].module_, d, host, state);
      } else if (d.start != nullptr) {
        code = d.start(&host, &state);
      }
    }
    if (code != 0) {
      return fail(plugin_problem::start_failed, slots_[i].identity_.name, {}, error::not_initialized, code);
    }
    slots_[i].state_ = state;
    slots_[i].phase_ = phase::running;
    return {};
  }

  [[nodiscard]] bool may_unload(std::size_t i) const noexcept {
    if constexpr (detail::plugin::can_refuse_unload<traits>::value) {
      return traits::may_unload(loader_, *slots_[i].module_);
    } else {
      (void)i;
      return true;
    }
  }
  /** @brief The slot with the greatest order between @p above and @p below. */
  [[nodiscard]] optional<std::size_t> latest(std::uint64_t above, std::uint64_t below) const noexcept {
    optional<std::size_t> best;
    for (std::size_t i = 0; i < slots_.size(); ++i) {
      const std::uint64_t order = slots_[i].order_;
      if (slots_[i].phase_ != phase::empty && order > above && order < below &&
          (!best || order > slots_[*best].order_)) {
        best = i;
      }
    }
    return best;
  }
  /** @brief Unloads everything that came after @p before, the last one first. */
  void drop_since(std::uint64_t before) noexcept {
    for (std::size_t i = 0; i < slots_.size(); ++i) {
      if (slots_[i].phase_ != phase::empty && slots_[i].order_ == 0) { // it never got that far
        remove(i);
      }
    }
    while (const auto at = latest(before, last_order_ + 1)) {
      remove(*at);
    }
  }
  void remove(std::size_t i) noexcept {
    slot &s = slots_[i];
    RELOCO_UNSAFE("the plugin runs and has no users: its stop gets the state that its start gave, once") {
      if (s.phase_ == phase::running) {
        const reloco_plugin_descriptor &d = descriptor(i);
        if constexpr (detail::plugin::can_stop<traits>::value) {
          traits::stop(loader_, *s.module_, d, s.state_);
        } else if (d.stop != nullptr) {
          d.stop(s.state_);
        }
      }
    }
    // Nothing of the slot refers to the module when that goes.
    s.phase_ = phase::empty;
    s.descriptor_ = nullptr;
    s.state_ = nullptr;
    s.identity_ = detail::plugin::identity{};
    s.order_ = 0;
    s.requested_ = false;
    ++s.generation_;
    if (auto module = s.module_.take()) {
      traits::unload(loader_, std::move(*module));
    }
  }

  static void take_better(candidate &best, const reloco_plugin_service &s RELOCO_LIFETIME_CAPTURE_BY(best),
                          void *state RELOCO_LIFETIME_CAPTURE_BY(best), const detail::plugin::wanted &w) noexcept {
    const auto version = detail::plugin::match(s, w);
    if (!version || (best.any && *version <= best.version)) {
      return;
    }
    RELOCO_UNSAFE("a service with a layout has a function that finds its object in the state of its plugin; texts and "
                  "objects live as long as the plugin, which outlives the search") {
      best.found = {s.abi == 0 ? s.table : s.object(state), state};
      best.version = *version;
      best.any = true;
    }
  }
  /** @brief The newest service that will do: of the plugin @p only, or of all. */
  [[nodiscard]] candidate search(const detail::plugin::wanted &w, optional<std::size_t> only) const noexcept {
    candidate best;
    for (std::size_t i = 0; i < slots_.size(); ++i) {
      if (slots_[i].phase_ == phase::running && (!only || *only == i)) {
        for (const reloco_plugin_service &s : detail::plugin::services_of(descriptor(i))) {
          take_better(best, s, slots_[i].state_, w);
        }
      }
    }
    return best;
  }
  template <typename Interface>
  [[nodiscard]] result<const Interface &> typed(optional<std::size_t> only) const noexcept RELOCO_LIFETIMEBOUND {
    using known = plugin_interface<Interface>;
    RELOCO_UNSAFE("the name, version and layout of the interface were compared, and it lives until its plugin is "
                  "unloaded, which changes the manager") {
      const auto version = detail::plugin::requirement_of(known::requirement);
      if (!version) {
        return reloco::unexpected(error::invalid_argument);
      }
      const candidate c =
          search({*detail::plugin::text_of(known::name), *version, detail::plugin::abi(), sizeof(Interface)}, only);
      if (!c.any || c.found.object == nullptr) {
        return reloco::unexpected(error::not_found);
      }
      return *static_cast<const Interface *>(c.found.object);
    }
  }
  template <typename Table>
  RELOCO_UNSAFE("callers know that the service of this name has a table of type Table in these versions")
  [[nodiscard]] result<plugin_table<Table>> raw_table(string_view name, string_view version,
                                                      optional<std::size_t> only) const noexcept RELOCO_LIFETIMEBOUND {
    const auto good = version_requirement::parse(version);
    if (!good) {
      return reloco::unexpected(good.error());
    }
    const candidate c = search({name, *good, 0, sizeof(Table)}, only);
    if (!c.any) {
      return reloco::unexpected(error::not_found);
    }
    RELOCO_UNSAFE("callers know the type of the table, which is at least as large as theirs") {
      return plugin_table<Table>(*static_cast<const Table *>(c.found.object), c.found.state);
    }
  }

  struct starting {
    const plugin_manager *manager;
    std::size_t plugin;
  };
  /** @brief `reloco_plugin_host::find`. */
  static std::int32_t find_for_plugin(const reloco_plugin_host *host, const char *name, const char *version,
                                      std::uint64_t abi, std::size_t size, reloco_plugin_found *found) noexcept {
    constexpr std::int32_t missing = 1;
    RELOCO_UNSAFE("a plugin calls this from its start, with the host it got, C strings, and room for the result") {
      if (host == nullptr || found == nullptr) {
        return missing;
      }
      const auto &call = *static_cast<const starting *>(host->context);
      const auto text = detail::plugin::text_of(name);
      const auto good = detail::plugin::requirement_of(version);
      if (!text || !good) {
        return missing;
      }
      const candidate c = call.manager->search_for({*text, *good, abi, size}, call.plugin);
      if (!c.any || c.found.object == nullptr) {
        return missing;
      }
      *found = c.found;
      return 0;
    }
  }
  /** @brief What the starting plugin @p user may use: it stops before all of this goes away. */
  [[nodiscard]] candidate search_for(const detail::plugin::wanted &w, std::size_t user) const noexcept {
    candidate best;
    for (const plugin_host_service &s : services_) {
      take_better(best, s.service_, s.state_, w);
    }
    for (const reloco_plugin_dependency &d : detail::plugin::dependencies_of(descriptor(user))) {
      const auto at = index_of(name_in(d));
      if (at && slots_[*at].phase_ == phase::running) {
        for (const reloco_plugin_service &s : detail::plugin::services_of(descriptor(*at))) {
          take_better(best, s, slots_[*at].state_, w);
        }
      }
    }
    return best;
  }

  value_ref<context_type> loader_;
  span<slot> slots_;
  span<const plugin_host_service> services_;
  std::uint64_t last_order_{0};
  plugin_failure failure_{};
};

// ---- writing plugins in C++

namespace detail::plugin {

/** @brief The one object of a plugin's class, in the plugin's own memory. */
template <typename T> class instance {
public:
  static std::int32_t start(const reloco_plugin_host *host, void **state) noexcept {
    static_assert(std::is_nothrow_move_constructible_v<T>, "a plugin's class has to be movable without exceptions");
    if (used_.exchange(true, std::memory_order_acquire)) { // two managers in one program
      return static_cast<std::int32_t>(error::already_exists);
    }
    RELOCO_UNSAFE("the manager passes a host and room for the state; the memory is free, as used_ was false; what the "
                  "object keeps of the host lives until the plugin has stopped") {
      const plugin_host view(*host);
      auto made = T::start(*unsafe_unbound(&view));
      if (!made) {
        used_.store(false, std::memory_order_release);
        return static_cast<std::int32_t>(made.error());
      }
      *state = ::new (static_cast<void *>(memory_)) T(std::move(*made));
    }
    return 0;
  }
  static void stop(void *state) noexcept {
    RELOCO_UNSAFE("the manager passes what start gave it, once") { std::destroy_at(static_cast<T *>(state)); }
    used_.store(false, std::memory_order_release);
  }

private:
  RELOCO_UNSAFE("only used between start and stop, by the manager's thread")
  alignas(T) static inline unsigned char memory_[sizeof(T)]{};
  static inline std::atomic<bool> used_{false};
};

template <typename T, typename Interface>
[[nodiscard]] const void *object_of(void *state RELOCO_LIFETIMEBOUND) noexcept {
  RELOCO_UNSAFE("the state of a running plugin of class T is its T") {
    return static_cast<const Interface *>(static_cast<const T *>(state));
  }
}

template <auto Method> struct method;
template <typename T, typename R, typename... Args, R (T::*Method)(Args...) const noexcept> struct method<Method> {
  static R call(void *state, Args... args) noexcept {
    RELOCO_UNSAFE("the state of a running plugin of class T is its T") {
      return (static_cast<const T *>(state)->*Method)(static_cast<Args &&>(args)...);
    }
  }
};

} // namespace detail::plugin

/** @brief Says that a plugin needs the plugin @p name, in versions such as "^1.4", or can make use of it. */
[[nodiscard]] constexpr reloco_plugin_dependency plugin_needs(const char *RELOCO_STATIC_STR name,
                                                              const char *RELOCO_STATIC_STR version = "*",
                                                              bool optional = false) noexcept {
  RELOCO_UNSAFE("the texts are literals") { return {name, version, optional ? 1U : 0U}; }
}
/** @brief Offers the C++ interface @p Interface, which the plugin's class @p T derives from. */
template <typename T, typename Interface> [[nodiscard]] constexpr reloco_plugin_service plugin_offer() noexcept {
  static_assert(std::is_base_of_v<Interface, T>, "a plugin offers an interface that its class derives from");
  using known = plugin_interface<Interface>;
  RELOCO_UNSAFE("the texts are literals, and the function gets the state of a T") {
    return {known::name,       known::version, detail::plugin::abi(),
            sizeof(Interface), nullptr,        &detail::plugin::object_of<T, Interface>};
  }
}
/** @brief Offers a table of C functions, which get the plugin's state first; `plugin_function` makes them of methods.
 */
template <typename Table>
[[nodiscard]] constexpr reloco_plugin_service plugin_offer(const char *RELOCO_STATIC_STR name,
                                                           const char *RELOCO_STATIC_STR version,
                                                           const Table &functions RELOCO_LIFETIMEBOUND) noexcept {
  RELOCO_UNSAFE("the texts are literals, and the size is that of the table") {
    return {name, version, 0, sizeof(Table), std::addressof(functions), nullptr};
  }
}
/** @brief A `const noexcept` method of a plugin's class as a function for a table: `R(void *state, Args...)`. */
template <auto Method> inline constexpr auto plugin_function = &detail::plugin::method<Method>::call;

/**
 * @brief The descriptor of a plugin whose object is a @p T. `T::start(const plugin_host &)` makes it and returns a
 * `result<T>`; it is destroyed when the plugin stops. The lists and texts have to be constants.
 */
template <typename T>
[[nodiscard]] constexpr reloco_plugin_descriptor
plugin_descriptor(const char *RELOCO_STATIC_STR name, const char *RELOCO_STATIC_STR version,
                  span<const reloco_plugin_dependency> dependencies RELOCO_LIFETIMEBOUND = {},
                  span<const reloco_plugin_service> services RELOCO_LIFETIMEBOUND = {}) noexcept {
  RELOCO_UNSAFE("the texts are literals, the pointers go with their counts, and both functions are for a T") {
    return {RELOCO_PLUGIN_MAGIC,
            sizeof(reloco_plugin_descriptor),
            name,
            version,
            dependencies.data(),
            dependencies.size(),
            services.data(),
            services.size(),
            &detail::plugin::instance<T>::start,
            &detail::plugin::instance<T>::stop};
  }
}

/** @def RELOCO_PLUGIN(...)
 * @brief Makes this module the plugin with the given descriptor. Once, at global scope. */
#define RELOCO_PLUGIN(...)                                                                                             \
  RELOCO_UNSAFE_ATTR("a module is one plugin, and this is the name that loaders look for")                             \
  RELOCO_PLUGIN_EXPORT const reloco_plugin_descriptor reloco_plugin_entry = __VA_ARGS__

// ---- plugins that are linked into the program

/** @brief The loader for plugins that are part of the program. */
struct static_plugin_tag {};

/** @brief All plugins that are part of the program. Of several with one name, the newest version that will do is
 * taken. */
class RELOCO_POINTER static_plugins {
public:
  explicit static_plugins(span<const value_ref<const reloco_plugin_descriptor>> all RELOCO_LIFETIMEBOUND) noexcept
      : all_(all) {}

private:
  friend struct plugin_loader_traits<static_plugin_tag>;
  span<const value_ref<const reloco_plugin_descriptor>> all_;
};

template <>
struct RELOCO_UNSAFE("the descriptors are borrowed, and part of the program") plugin_loader_traits<static_plugin_tag> {
  using context_type = static_plugins;
  using module_type = value_ref<const reloco_plugin_descriptor>;

  [[nodiscard]] static result<module_type> try_load(value_ref<context_type> context, const plugin_request &r) noexcept {
    const auto good = version_requirement::parse(r.version);
    if (!good) {
      return reloco::unexpected(good.error());
    }
    optional<std::size_t> best;
    semantic_version newest;
    bool fits = false;
    for (std::size_t i = 0; i < context->all_.size(); ++i) {
      const auto known = detail::plugin::check(*context->all_[i]);
      if (!known || known->name != r.name) {
        continue;
      }
      // One that does not fit is better than none: it says why there is no plugin.
      const bool this_fits = good->matches(known->version);
      if (!best || (this_fits && !fits) || (this_fits == fits && known->version > newest)) {
        best = i;
        newest = known->version;
        fits = this_fits;
      }
    }
    if (!best) {
      return reloco::unexpected(error::not_found);
    }
    return context->all_[*best];
  }
  [[nodiscard]] static result<const reloco_plugin_descriptor &> descriptor(value_ref<context_type>,
                                                                           const module_type &module) noexcept {
    return *module;
  }
  static void unload(value_ref<context_type>, module_type) noexcept {}

  [[nodiscard]] static result<bool> next(value_ref<context_type> context, string_view after,
                                         plugin_name &name) noexcept {
    bool any = false;
    for (const auto &d : context->all_) {
      const auto known = detail::plugin::check(*d);
      if (known && after < known->name && (!any || known->name < name.view())) {
        if (const auto r = name.try_assign(known->name); !r) {
          return reloco::unexpected(r.error());
        }
        any = true;
      }
    }
    return any;
  }
};

} // namespace reloco
