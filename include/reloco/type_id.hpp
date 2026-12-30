// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file type_id.hpp
 * @brief `reloco::type_id`, a process-wide type identity established
 * without RTTI, matching Rust's `std::any::TypeId`.
 *
 * Rust's `TypeId::of::<T>()` hands back an opaque, `'static`, `Copy` +
 * `Eq` + `Hash` value that uniquely identifies `T` for the lifetime of the
 * process, without needing anything like C++'s `typeid`/`<typeinfo>`.
 * `reloco::type_id` reproduces that without RTTI, using the same trick
 * `any.hpp` used internally before this was pulled out into its own
 * public, reusable header: `type_id::of<T>()` returns the address of a
 * per-instantiation static data member (`type_id_tag<T>::tag`). Every
 * translation unit that instantiates `type_id_tag<T>` for the same `T`
 * refers to the same (implicitly `inline`, since C++17) symbol, so its
 * address is a stable, process-wide, per-type identity that two `type_id`
 * values can compare by pointer equality -- no type name string, no hash
 * of a mangled name, and no runtime registration involved.
 *
 * `type_id` is a small, trivially-copyable value type (two pointers; under
 * `RELOCO_TYPE_ID_BY_NAME` also a base-name pointer, a 64-bit key and the
 * qualifier chain): copy
 * it, store it, compare it, hash it. A default-constructed `type_id` is a
 * distinct "no type" sentinel (`operator bool()` is `false`), never equal
 * to `type_id::of<T>()` for any `T`; this is what a type-erased container
 * like `any` returns for its own `type_id()` accessor when empty, since --
 * unlike Rust's `dyn Any`, which is never "empty" -- a `reloco::any` can be.
 *
 * Rust's own `TypeId` implements only `Eq`/`Hash` (deliberately not `Ord`,
 * since a stable cross-compilation ordering isn't guaranteed). reloco adds
 * `operator<`/`operator<=`/`operator>`/`operator>=` (via `std::less<const
 * void *>`, so the order is at least well-defined and total within a
 * single process even though pointer relational operators alone would not
 * guarantee that across unrelated objects) so a `type_id` can be used as
 * a `flat_set<type_id>`/`flat_map<type_id, V>` key directly; `std::hash`
 * is specialized too, for interop with `std::unordered_map`/`unordered_set`.
 *
 * `type_id_tag<T>` is deliberately public (unlike most of reloco's
 * implementation details, which live under `reloco::detail`), because it
 * doubles as an optional customization point for a human-readable debug
 * name, in the same non-RTTI, opt-in-registration style game engines (e.g.
 * Unreal, EnTT) use to give a type-erased identity a friendly name for
 * logging/debugging: `type_id_tag<T>::name()` returns `nullptr` unless a
 * `T` has one explicitly registered, via a full specialization of
 * `type_id_tag<T>` (see `RELOCO_TYPE_ID_NAME` below), and `type_id::name()`
 * surfaces it. Registering, or not registering, a name never changes
 * `type_id` equality/ordering/hashing -- those are based solely on `tag`'s
 * address; `name` is a pure debugging aid layered on top. See
 * `RELOCO_TYPE_ID_NAME` for the set of standard and reloco types named out
 * of the box.
 *
 * @def RELOCO_IMPLICIT_TYPEID
 * @brief Optional, opt-in fallback: if defined *and* RTTI is enabled (see
 * `RELOCO_HAS_RTTI` in `detail/compat.hpp`), a `T` with no explicit
 * `RELOCO_TYPE_ID_NAME` registration falls back to `typeid(T).name()`
 * (implementation-defined, typically a mangled name) as a last resort,
 * instead of `nullptr`. reloco itself defines neither RTTI nor
 * `RELOCO_IMPLICIT_TYPEID` -- both remain entirely off unless the
 * consumer opts in to each independently (`-fno-rtti`/`/GR-` still work
 * exactly as before regardless of this macro; without RTTI enabled,
 * defining `RELOCO_IMPLICIT_TYPEID` alone changes nothing). An explicitly
 * registered `RELOCO_TYPE_ID_NAME` always takes priority over this
 * fallback, since it's a full specialization of `type_id_tag<T>` and so
 * replaces the primary template's `name()` entirely for that `T`.
 *
 * `type_id_tag<T>` is marked `RELOCO_EXPORT` (see `detail/compat.hpp`) so
 * its address-as-identity trick can survive being compiled into a
 * consumer built with `-fvisibility=hidden`/`-fvisibility-inlines-hidden`
 * (a common default for shared libraries): without it, two shared objects
 * that each implicitly instantiate `type_id_tag<T>` for the same,
 * otherwise externally-visible `T` would each get their own separate,
 * hidden copy of that symbol instead of the dynamic linker merging them
 * into one, silently breaking `type_id` equality (and `any::is<T>()`/
 * `is()` built on it) for any `T` shared across that boundary. A `T` that
 * is itself TU-local (e.g. declared in an anonymous namespace, or
 * explicitly hidden) is unaffected either way: its `type_id_tag<T>`
 * instantiation correctly stays hidden too, since GCC/Clang compute
 * template instantiation visibility as the minimum of the template's own
 * visibility and each template argument's -- which also means
 * `RELOCO_EXPORT` on `type_id_tag<T>` only takes effect for a `T` that
 * *itself* has default visibility. A fundamental type like `int` always
 * qualifies; an ordinary consumer-defined class does not automatically,
 * under `-fvisibility=hidden`, unless the consumer also gives that
 * specific `T` its own `__attribute__((visibility("default")))` (or an
 * equivalent, e.g. via a `-fvisibility=default` override on its
 * translation unit). This is not a reloco limitation to work around: it is
 * the same, correct minimum-visibility rule that keeps a genuinely
 * TU-local `T` correctly TU-local; a consumer that wants a specific `T`'s
 * `type_id` to compare equal across a shared-object boundary must
 * explicitly mark that `T` exported too, exactly as they already would for
 * any other symbol of `T`'s they intend to share across that boundary.
 *
 * `RELOCO_TYPE_ID_NAME(T, ...)` is the narrower way to do that for
 * `type_id` alone: its explicit `type_id_tag<T>` specialization carries
 * `RELOCO_EXPORT` itself, and GCC/Clang do not reduce an attribute written
 * on an explicit specialization by `T`'s own visibility. Registering a
 * name therefore also gives `T` one process-wide identity under
 * `-fvisibility=hidden` (whenever `RELOCO_EXPORT` is active), without
 * exporting any of `T`'s other symbols. A `T` with internal linkage (e.g.
 * declared in an anonymous namespace) stays TU-local either way, since
 * linkage takes precedence over visibility.
 *
 * `-fvisibility-inlines-hidden` does not affect any of this: it hides
 * inline *functions* (here, each module's copy of `type_id::of<T>()`),
 * never static data members, and every hidden copy of `of<T>()` still
 * returns the address of the one merged, default-visibility `tag`.
 * Identity must therefore never be derived from a function's own address
 * or from a `static` local inside an inline function: under that flag
 * (or Clang's `-fvisibility-inlines-hidden-static-local-var`), each
 * shared object would get its own.
 *
 * `RELOCO_EXPORT` is opt-in (see `reloco_config.hpp`): it does nothing
 * unless the consumer defines `RELOCO_ENABLE_EXPORT` (or `RELOCO_SHARED`,
 * which forces it on) before including any reloco header, since forcing default visibility on these symbols is
 * only useful -- and only something a consumer should have to reason
 * about -- if `type_id`/`any` values for a shared `T` actually do cross a
 * shared-object boundary. On a backend without an equivalent attribute
 * (e.g. MSVC), it is a no-op regardless.
 *
 * @def RELOCO_TYPE_ID_BY_NAME
 * @brief Registered names as identity, for module boundaries that do not
 * merge `tag`. Windows' PE/COFF has no equivalent to ELF's merged
 * default-visibility symbols, so every DLL gets its own `tag`; on ELF the
 * same happens with `-Bsymbolic`, or with a plugin `dlopen`ed
 * `RTLD_LOCAL`. With `RELOCO_TYPE_ID_BY_NAME` set to 1, two `type_id`s
 * are also equal when both types were registered with
 * `RELOCO_TYPE_ID_NAME` under the same name, so such a `T` has one
 * identity on every side of the boundary. Each registration carries a
 * compile-time hash of its name: `hash()` uses it, and two different names
 * almost always differ by hash alone, so only a genuine cross-module match
 * compares the strings. Qualified and pointer forms of a registered type
 * (`const T`, `T &`, `T &&`, `T *`, and chains of them such as
 * `const T *&`) derive their identity from it: the base name plus the exact
 * qualifier chain, so `T &` matches `T &` across modules but never
 * `const T &` or `T`. Registered names must then be unique per type
 * across the whole process (use qualified names). `typeid(T).name()` from
 * `RELOCO_IMPLICIT_TYPEID` never counts, since TU-local types can share
 * one. Unregistered types keep address identity.
 *
 * Always 1 on Windows (`_WIN32`; defining it to 0 there is an error).
 * Defaults to 0 elsewhere, keeping `type_id` at two pointers with pointer
 * comparison; set it to 1 in `reloco_user_config.hpp` (or on the command
 * line) to opt in. Every module of a `RELOCO_SHARED` program must agree
 * (checked at link time with `RELOCO_ENABLE_ABI_CHECK`, see `detail/abi_check.hpp`).
 */

#include "detail/abi_check.hpp"
#include "detail/compat.hpp"
#include "lifetime.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <type_traits>

#if defined(_WIN32)
#if defined(RELOCO_TYPE_ID_BY_NAME) && !RELOCO_TYPE_ID_BY_NAME
#error "RELOCO_TYPE_ID_BY_NAME cannot be 0 on Windows: DLLs never share type_id_tag<T>::tag"
#endif
#undef RELOCO_TYPE_ID_BY_NAME
#define RELOCO_TYPE_ID_BY_NAME 1
#elif !defined(RELOCO_TYPE_ID_BY_NAME)
#define RELOCO_TYPE_ID_BY_NAME 0
#endif

// type_id's layout and equality depend on it: every RELOCO_SHARED module must agree.
RELOCO_DETAIL_ABI_CHECK(RELOCO_DETAIL_ABI_CAT(type_id_by_name_, RELOCO_TYPE_ID_BY_NAME));

#if defined(RELOCO_IMPLICIT_TYPEID) && RELOCO_HAS_RTTI
#include <typeinfo>
#endif

namespace reloco {

namespace detail {

/** @brief FNV-1a 64 of a registered `type_id` name; never 0 (0 means "no name identity"). */
[[nodiscard]] constexpr std::uint64_t type_id_name_key(const char *RELOCO_STATIC_STR name) noexcept {
  std::uint64_t h = UINT64_C(0xcbf29ce484222325);

  RELOCO_UNSAFE("name is a static registered type name, a NUL-terminated literal (RELOCO_STATIC_STR)") {
    for (; *name != '\0'; ++name) {
      h ^= static_cast<unsigned char>(*name);
      h *= UINT64_C(0x100000001b3);
    }
  }

  return h != 0 ? h : 1;
}

/** @brief `type_id_tag<T>::name_key` if the tag has one (`RELOCO_TYPE_ID_NAME`), else 0. */
template <typename Tag, typename = void> struct type_id_name_key_of : std::integral_constant<std::uint64_t, 0> {};
template <typename Tag>
struct type_id_name_key_of<Tag, std::void_t<decltype(Tag::name_key)>>
    : std::integral_constant<std::uint64_t, Tag::name_key> {};

/** @brief A type's by-name identity: a registered base type's name and key, plus the exact chain of qualifiers
 * (`const`, `volatile`, `&`, `&&`, `*`) applied on top of it. `key` is 0 when no registered base exists. */
struct type_id_ident {
  std::uint64_t key = 0;
  const char *RELOCO_STATIC_STR name = nullptr;
  /** Qualifier chain, one octal digit (1-6) per step, outermost last; 0 for the registered type itself. */
  std::uint32_t quals = 0;
};

/** @brief Applies qualifier @p code (1 const, 2 volatile, 3 const volatile, 4 `&`, 5 `&&`, 6 `*`) to @p base. */
[[nodiscard]] constexpr type_id_ident type_id_qualify(type_id_ident base, std::uint32_t code) noexcept {
  if (base.key == 0 || base.quals >= (UINT32_C(1) << 28))
    return {}; // unregistered base, or a chain too deep to encode: address identity
  const std::uint64_t h = (base.key ^ code) * UINT64_C(0x100000001b3);
  RELOCO_UNSAFE(
      "base.name is a static registered type name (or null for an unregistered base), carried along unchanged") {
    return {h != 0 ? h : 1, base.name, base.quals * 8 + code};
  }
}

/** @brief Compares two registered names (only reached when their keys already match). */
[[nodiscard]] constexpr bool type_id_names_equal(const char *RELOCO_STATIC_STR a,
                                                 const char *RELOCO_STATIC_STR b) noexcept {

  RELOCO_UNSAFE("a and b are static registered type names, each NUL-terminated; the walk stops at a's end or the "
                "first difference") {
    for (; *a != '\0' && *a == *b; ++a, ++b) {
    }
    const bool equal = *a == *b;

    return equal;
  }
}

} // namespace detail

/**
 * @brief Per-`T` identity, and optional debug name, backing
 * `type_id::of<T>()`. See the file-level docs for the full rationale.
 *
 * A full specialization of this template (typically written via
 * `RELOCO_TYPE_ID_NAME` rather than by hand) must keep `tag` exactly as
 * `static constexpr char tag = 0;` -- its *address*, not its value, is
 * what `type_id::of<T>()` uses as `T`'s identity -- and may implement
 * `name()` to return any string naming `T`.
 *
 * The primary template's `name()` returns `nullptr` unless
 * `RELOCO_IMPLICIT_TYPEID` is defined and RTTI is enabled (see
 * `RELOCO_HAS_RTTI` in `detail/compat.hpp`), in which case it falls back
 * to `typeid(T).name()` as a last resort for a `T` with no explicitly
 * registered name -- see `RELOCO_IMPLICIT_TYPEID` below.
 */
template <typename T> struct RELOCO_EXPORT type_id_tag {
  static constexpr char tag = 0;

#if defined(RELOCO_IMPLICIT_TYPEID) && RELOCO_HAS_RTTI
  // Not constexpr: std::type_info::name() is not usable in a constant
  // expression on any mainstream implementation. type_id::of<T>() is
  // still marked constexpr for the common case (no explicit
  // RELOCO_TYPE_ID_NAME, RELOCO_IMPLICIT_TYPEID not defined); it simply
  // can't be evaluated at compile time for a T that falls through to this
  // fallback, exactly like any other constexpr function called with
  // arguments that force a non-constant code path.
  static const char *RELOCO_STATIC_STR name() noexcept { return typeid(T).name(); }
#else
  static constexpr const char *RELOCO_STATIC_STR name() noexcept { return nullptr; }
#endif
};

/**
 * @def RELOCO_TYPE_ID_NAME
 * @brief Registers a debug name for `T`, retrievable via
 * `type_id::of<T>().name()`, by declaring a `reloco::type_id_tag<T>` full
 * specialization.
 *
 * The specialization is `RELOCO_EXPORT`, so registering a name also marks
 * `T`'s `type_id` as shared across shared objects even when `T` itself has
 * hidden visibility (see the file-level docs). Under
 * `RELOCO_TYPE_ID_BY_NAME` (always on Windows) the name itself is part of
 * `T`'s identity, so it must be unique per type process-wide. Use it for
 * every `T` whose `type_id` must compare equal across modules, e.g. a
 * fault-injection `Tag` armed from a different shared object than the
 * fault point.
 *
 * Usable at global scope or inside `namespace reloco` (it fully
 * qualifies the specialization itself), but not inside any other
 * namespace: C++ only allows declaring a specialization of
 * `reloco::type_id_tag` from a namespace enclosing `reloco`. Name a type
 * from a user namespace by its qualified name at global scope, e.g.
 * `RELOCO_TYPE_ID_NAME(mylib::widget, "mylib::widget");`. Does not end in
 * `;` -- add
 * one at the call site, matching every other multi-statement reloco macro
 * (e.g. `RELOCO_BLOCK_RVALUE_ACCESS`).
 *
 * @param T The type to name. Only needs to be a valid template argument
 * (an incomplete type is fine) at the point of use.
 * @param name_str A string literal (or other `constexpr const char *`)
 * naming `T`, e.g. `"int"`.
 *
 * @code
 * RELOCO_TYPE_ID_NAME(my_widget, "my_widget");
 * @endcode
 */
#define RELOCO_TYPE_ID_NAME(T, name_str)                                                                               \
  template <> struct RELOCO_EXPORT reloco::type_id_tag<T> {                                                            \
    static constexpr char tag = 0;                                                                                     \
    [[maybe_unused]] static constexpr std::uint64_t name_key = ::reloco::detail::type_id_name_key(name_str);           \
    static constexpr const char *RELOCO_STATIC_STR name() noexcept { return name_str; }                                \
  }

namespace detail {

/** @brief `T`'s by-name identity: its own registration, else its registered base type plus qualifiers. A
 * registration of the qualified type itself (`RELOCO_TYPE_ID_NAME(const T, ...)`) takes precedence. */
template <typename T> [[nodiscard]] constexpr type_id_ident type_id_ident_of() noexcept {
  if constexpr (type_id_name_key_of<type_id_tag<T>>::value != 0) {
    RELOCO_UNSAFE("the tag's name() returns its static registered name") {
      return {type_id_name_key_of<type_id_tag<T>>::value, type_id_tag<T>::name(), 0};
    }
  } else if constexpr (std::is_lvalue_reference_v<T>) {
    return type_id_qualify(type_id_ident_of<std::remove_reference_t<T>>(), 4);
  } else if constexpr (std::is_rvalue_reference_v<T>) {
    return type_id_qualify(type_id_ident_of<std::remove_reference_t<T>>(), 5);
  } else if constexpr (std::is_const_v<T> && std::is_volatile_v<T>) {
    return type_id_qualify(type_id_ident_of<std::remove_cv_t<T>>(), 3);
  } else if constexpr (std::is_const_v<T>) {
    return type_id_qualify(type_id_ident_of<std::remove_const_t<T>>(), 1);
  } else if constexpr (std::is_volatile_v<T>) {
    return type_id_qualify(type_id_ident_of<std::remove_volatile_t<T>>(), 2);
  } else if constexpr (std::is_pointer_v<T>) {
    return type_id_qualify(type_id_ident_of<std::remove_pointer_t<T>>(), 6);
  } else {
    return {};
  }
}

} // namespace detail

/**
 * @brief Opaque, process-wide type identity established without RTTI,
 * matching Rust's `std::any::TypeId`. See the file-level docs for details.
 */
// Identity token compared by address, never dereferenced.
class RELOCO_EXPORT RELOCO_SEND RELOCO_SYNC
RELOCO_UNSAFE("its pointers name constants that live as long as the program, and are only compared or read") type_id {
public:
  /** @brief The "no type" sentinel: `operator bool()` is `false`, and it
   * never compares equal to `type_id::of<T>()` for any `T`. */
  constexpr type_id() noexcept = default;

  /**
   * @brief Returns the identity of `T`, matching Rust's
   * `TypeId::of::<T>()`. Two calls with the same `T` (including
   * cv-qualification and reference-ness -- `of<T>()` never decays `T` for
   * you, unlike `any::is<T>()`) always compare equal, from any
   * translation unit.
   */
  template <typename T> [[nodiscard]] static constexpr type_id of() noexcept {
#if RELOCO_TYPE_ID_BY_NAME
    constexpr detail::type_id_ident ident = detail::type_id_ident_of<T>();
    return type_id(&type_id_tag<T>::tag, type_id_tag<T>::name(), ident);
#else
    return type_id(&type_id_tag<T>::tag, type_id_tag<T>::name());
#endif
  }

  /** @brief `false` for a default-constructed ("no type") instance, `true`
   * for any `type_id::of<T>()`. */
  [[nodiscard]] constexpr explicit operator bool() const noexcept { return tag_ != nullptr; }

#if RELOCO_TYPE_ID_BY_NAME
  [[nodiscard]] constexpr bool operator==(type_id other) const noexcept {
    // Named on both sides, the names decide (the same tag means the same name), so no addresses of two tags are
    // compared: gcc 11 cannot do that in a constant expression for unregistered qualified forms (`T &`).
    if (key_ != 0 && other.key_ != 0) {
      return key_ == other.key_ && quals_ == other.quals_ && detail::type_id_names_equal(ident_, other.ident_);
    }
    return tag_ == other.tag_;
  }
  [[nodiscard]] constexpr bool operator!=(type_id other) const noexcept { return !(*this == other); }

  /** Named types (and qualified forms of them) first, ordered by key, qualifiers, then base name; then the rest by
   * address. */
  [[nodiscard]] bool operator<(type_id other) const noexcept {
    if (*this == other)
      return false;
    if ((key_ != 0) != (other.key_ != 0))
      return key_ != 0;
    if (key_ != 0) {
      if (key_ != other.key_)
        return key_ < other.key_;
      if (quals_ != other.quals_)
        return quals_ < other.quals_;
      bool less = false;
      RELOCO_UNSAFE("both idents are NUL-terminated static names (non-zero keys); the walk stops at a's NUL or at the "
                    "first difference, so it never passes b's NUL either") {
        const char *a = ident_;
        const char *b = other.ident_;

        for (; *a != '\0' && *a == *b; ++a, ++b) {
        }
        less = static_cast<unsigned char>(*a) < static_cast<unsigned char>(*b);
      }
      return less;
    }
    return std::less<const void *>{}(tag_, other.tag_);
  }
#else
  [[nodiscard]] constexpr bool operator==(type_id other) const noexcept { return tag_ == other.tag_; }
  [[nodiscard]] constexpr bool operator!=(type_id other) const noexcept { return tag_ != other.tag_; }

  [[nodiscard]] bool operator<(type_id other) const noexcept { return std::less<const void *>{}(tag_, other.tag_); }
#endif
  [[nodiscard]] bool operator>(type_id other) const noexcept { return other < *this; }
  [[nodiscard]] bool operator<=(type_id other) const noexcept { return !(other < *this); }
  [[nodiscard]] bool operator>=(type_id other) const noexcept { return !(*this < other); }

  /** @brief Matching Rust's `Hash` implementation for `TypeId`; also
   * backs the `std::hash<reloco::type_id>` specialization below. */
  [[nodiscard]] std::size_t hash() const noexcept {
#if RELOCO_TYPE_ID_BY_NAME
    if (key_ != 0)
      return static_cast<std::size_t>(key_);
#endif
    return std::hash<const void *>{}(tag_);
  }

  /**
   * @brief Optional, game-engine-style debug name registered for this
   * type via `type_id_tag<T>::name` (see `RELOCO_TYPE_ID_NAME`); `nullptr`
   * if `T` has no name registered, or if this is the "no type" sentinel.
   * Purely a debugging aid: never participates in equality, ordering, or
   * hashing.
   */
  // Points at static storage, not at this object.
  [[nodiscard]] constexpr const char *RELOCO_STATIC_STR name() const & noexcept { return name_; }

private:
  // Identity token compared by address, never dereferenced.
  constexpr explicit type_id(const void *tag RELOCO_LIFETIMEBOUND, const char *RELOCO_STATIC_STR name) noexcept
      : tag_(tag), name_(name) {}
#if RELOCO_TYPE_ID_BY_NAME
  // Identity token compared by address, never dereferenced.
  constexpr explicit type_id(const void *tag RELOCO_LIFETIMEBOUND, const char *RELOCO_STATIC_STR name,
                             detail::type_id_ident ident) noexcept
      : tag_(tag), name_(name), ident_(ident.name), key_(ident.key), quals_(ident.quals) {}
#endif

  // Identity token compared by address, never dereferenced.
  const void *tag_{nullptr};
  const char *RELOCO_STATIC_STR name_{nullptr};
#if RELOCO_TYPE_ID_BY_NAME
  /** The registered base type's name: what identity compares (`name_` stays the debug name, null for `int &`). */
  const char *RELOCO_STATIC_STR ident_{nullptr};
  /** Hash of the base name and qualifiers, 0 when no registered base exists or for the sentinel. */
  std::uint64_t key_{0};
  /** Qualifier chain on top of the base type (see `detail::type_id_ident`). */
  std::uint32_t quals_{0};
#endif
};

/**
 * @brief Free-function convenience alias for `type_id::of<T>()`.
 */
template <typename T> [[nodiscard]] constexpr type_id type_id_of() noexcept { return type_id::of<T>(); }

} // namespace reloco

namespace std {

template <> struct hash<reloco::type_id> {
  std::size_t operator()(const reloco::type_id &id) const noexcept { return id.hash(); }
};

} // namespace std

// Debug names for the fundamental types and reloco::type_id itself.
// "Classic" reloco types (reloco::error, reloco::string, ...) register
// their own name from their own header instead, matching how this
// codebase's std::hash<reloco::X> specializations are likewise defined
// alongside each X rather than centralized here -- keeping this
// foundational, dependency-light header from pulling in the rest of the
// library.
RELOCO_TYPE_ID_NAME(bool, "bool");
RELOCO_TYPE_ID_NAME(char, "char");
RELOCO_TYPE_ID_NAME(signed char, "signed char");
RELOCO_TYPE_ID_NAME(unsigned char, "unsigned char");
RELOCO_TYPE_ID_NAME(wchar_t, "wchar_t");
RELOCO_TYPE_ID_NAME(char16_t, "char16_t");
RELOCO_TYPE_ID_NAME(char32_t, "char32_t");
#if RELOCO_CXX20
RELOCO_TYPE_ID_NAME(char8_t, "char8_t");
#endif
RELOCO_TYPE_ID_NAME(short, "short");
RELOCO_TYPE_ID_NAME(unsigned short, "unsigned short");
RELOCO_TYPE_ID_NAME(int, "int");
RELOCO_TYPE_ID_NAME(unsigned int, "unsigned int");
RELOCO_TYPE_ID_NAME(long, "long");
RELOCO_TYPE_ID_NAME(unsigned long, "unsigned long");
RELOCO_TYPE_ID_NAME(long long, "long long");
RELOCO_TYPE_ID_NAME(unsigned long long, "unsigned long long");
#ifdef RELOCO_ENABLE_FLOAT
RELOCO_TYPE_ID_NAME(float, "float");
RELOCO_TYPE_ID_NAME(double, "double");
RELOCO_TYPE_ID_NAME(long double, "long double");
#endif
RELOCO_TYPE_ID_NAME(std::nullptr_t, "std::nullptr_t");
RELOCO_TYPE_ID_NAME(reloco::type_id, "reloco::type_id");
