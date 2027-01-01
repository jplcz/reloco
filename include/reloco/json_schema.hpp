// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file json_schema.hpp
 * @brief Whether a JSON or CBOR document is as it should be: JSON Schema, draft 2020-12.
 *
 * @code
 * auto text = reloco::json::parse(R"({"type": "object", "required": ["port"],
 *                                     "properties": {"port": {"type": "integer", "minimum": 1, "maximum": 65535}}})");
 * auto schema = reloco::json_schema::compile(*text, {}, alloc);          // once
 *
 * auto verdict = schema->check(document, alloc);                         // result<json_schema_verdict>
 * if (verdict && !verdict->valid) print(verdict->instance.view(), verdict->schema.view()); // "/port", "#/.../maximum"
 * if (auto good = schema->accepts(document); good && *good) ...          // the answer alone
 * @endcode
 *
 * - All keywords of the draft that say something about a document, with `$ref`, `$dynamicRef`, `$anchor`, `$id` and
 *   `unevaluatedProperties`. What draft 7 wrote in another way is understood too: `definitions`, `dependencies`, and
 *   `items` with a list.
 * - Nothing is downloaded: documents that a schema refers to are given to `compile` with their URIs. One that is
 *   missing is `not_found`.
 * - `format` and the `content...` keywords are not checked, as the draft has it, and `$schema` and `$vocabulary` are
 * not looked at.
 * - `pattern` takes the expressions of `regex.hpp` with `utf8`: without looking ahead, `\p`, and letters beyond ASCII
 *   in brackets. Such a one is an error of `compile`, never ignored.
 * - A schema is trusted, but a document is not: no recursion, and `capacity_exceeded` after `max_steps` or if schemas
 *   are nested deeper than `max_depth`, as those are that refer to themselves for ever.
 * - Numbers are compared exactly, without floating point; `multipleOf` goes by the decimals that were written.
 */

#include "array.hpp"
#include "default_allocator.hpp"
#include "detail/json_number.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "json.hpp"
#include "json_pointer.hpp"
#include "json_stream.hpp"
#include "lifetime.hpp"
#include "number_theory.hpp"
#include "optional.hpp"
#include "regex.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"
#include "text_map.hpp"
#include "url.hpp"
#include "utf.hpp"
#include "value_ref.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace reloco {

/** @brief Another document that a schema refers to. */
struct json_schema_document {
  string_view uri;
  value_ref<const json> schema;
};

/** @brief How much work a document may make. */
struct json_schema_limits {
  std::size_t max_steps{std::size_t{1} << 24U}; ///< A rule for one value is about one.
  std::size_t max_depth{1024};                  ///< Of schemas within schemas and values within values.
};

/** @brief What was found out about a document. */
struct json_schema_verdict {
  bool valid{false};
  string instance; ///< If not: where in the document, as a JSON pointer.
  string schema;   ///< And the keyword that does not allow it: the URI of its document, `#` and a pointer.
};

namespace detail::schema {

inline constexpr std::uint32_t none = std::numeric_limits<std::uint32_t>::max();

/** @brief The text of a value that is one. */
[[nodiscard]] inline optional<string_view> text_of(const json &v RELOCO_LIFETIMEBOUND) noexcept {
  const auto text = v.get<string_view>();
  return text ? optional<string_view>(*text) : nullopt;
}

using number = json_number;

/** @brief A number as a size, if it is one. */
[[nodiscard]] constexpr optional<std::uint32_t> size_of(const number &n) noexcept {
  if ((n.negative && n.bits != 0) || n.exponent < 0) {
    return nullopt;
  }
  std::uint64_t v = n.bits;
  for (int i = 0; i < n.exponent && v < none; ++i) {
    v *= 2U;
  }
  return v < none ? static_cast<std::uint32_t>(v) : none - 1U; // more than anything has
}

/** @brief `digits * 10^exponent`, without its sign. */
struct decimal {
  std::uint64_t digits{0}; // no multiple of 10, or 0
  int exponent{0};

  /** @brief The shortest one for a value that is a number; nothing if it is very large or very small. */
  [[nodiscard]] static optional<decimal> of(const json &j) noexcept {
    decimal d;
    if (const auto u = j.get<std::uint64_t>()) {
      d.digits = *u;
    } else if (const auto i = j.get<std::int64_t>()) {
      d.digits = std::uint64_t{0} - static_cast<std::uint64_t>(*i);
    } else {
      array<char, json_int_float_chars> text{};
      const auto bits = j.float_bits();
      const auto size = json_format_double_int(bits ? *bits : 0U, text.as_span());
      if (!bits || !size || *size == 0) {
        return nullopt;
      }
      bool behind = false;
      std::size_t zeros = 0; // that are not in `digits` yet
      for (const char c : string_view(text.as_span().first(*size))) {
        if (c == '.') {
          behind = true;
          d.exponent = 0;
        } else if (c != '-') {
          d.exponent -= behind ? 1 : 0;
          ++zeros;
          if (c == '0') {
            continue;
          }
          for (; zeros != 0; --zeros) {
            if (d.digits > std::numeric_limits<std::uint64_t>::max() / 10U - 1U) {
              return nullopt;
            }
            d.digits *= 10U;
          }
          d.digits += static_cast<unsigned>(c - '0');
        }
      }
      d.exponent += static_cast<int>(zeros);
    }
    while (d.digits != 0 && d.digits % 10U == 0) {
      d.digits /= 10U;
      ++d.exponent;
    }
    return d;
  }
};

/** @brief Whether @p value is a multiple of @p step, which is not 0. */
[[nodiscard]] inline bool is_multiple(const json &value, const json &step) noexcept {
  const auto v = number::of(value);
  const auto s = number::of(step);
  if (!v || !s || v->bits == 0) {
    return v && s;
  }
  // value = digits * 2^twos * 10^tens; what is left is whether that is a multiple of `by`.
  const auto written = decimal::of(step);
  const auto digits = decimal::of(value);
  if (!written || (!digits && !v->is_integer())) { // as they are stored
    return v->exponent >= s->exponent &&
           mod_mul(v->bits % s->bits, mod_pow(2, static_cast<std::uint64_t>(v->exponent - s->exponent), s->bits),
                   s->bits) == 0;
  }
  const std::uint64_t count = digits ? digits->digits : v->bits;
  const auto twos = static_cast<std::uint64_t>(digits ? 0 : v->exponent);
  int tens = (digits ? digits->exponent : 0) - written->exponent;
  std::uint64_t by = written->digits;
  for (; tens < 0; ++tens) {
    if (by > std::numeric_limits<std::uint64_t>::max() / 10U) {
      return false; // more than the value
    }
    by *= 10U;
  }
  const std::uint64_t scale = mod_mul(mod_pow(2, twos, by), mod_pow(10, static_cast<std::uint64_t>(tens), by), by);
  return mod_mul(count % by, scale, by) == 0;
}

/** @brief The types in `type`, as bits. */
enum type_bit : std::uint32_t {
  is_null = 1,
  is_boolean = 2,
  is_object = 4,
  is_array = 8,
  is_number = 16,
  is_string = 32,
  is_integer = 64,
};
[[nodiscard]] constexpr std::uint32_t type_of(string_view name) noexcept {
  return name == "null"      ? is_null
         : name == "boolean" ? is_boolean
         : name == "object"  ? is_object
         : name == "array"   ? is_array
         : name == "number"  ? is_number | is_integer
         : name == "string"  ? is_string
         : name == "integer" ? is_integer
                             : 0U;
}

/** @brief What a rule is; in this order they are looked at. */
enum class rule_kind : std::uint8_t {
  never,
  type,
  one_value,
  values,
  minimum,
  maximum,
  above,
  below,
  multiple,
  min_length,
  max_length,
  pattern,
  min_items,
  max_items,
  min_properties,
  max_properties,
  required,
  dependent_required,
  unique,
  reference,
  dynamic_reference,
  all_of,
  any_of,
  one_of,
  negation,
  condition,
  dependent_schema,
  items,
  contains,
  property_names,
  properties,
  unevaluated_items,
  unevaluated_properties,
};
[[nodiscard]] constexpr string_view keyword_of(rule_kind k) noexcept {
  switch (k) {
  case rule_kind::never:
    return {};
  case rule_kind::type:
    return "type";
  case rule_kind::one_value:
    return "const";
  case rule_kind::values:
    return "enum";
  case rule_kind::minimum:
    return "minimum";
  case rule_kind::maximum:
    return "maximum";
  case rule_kind::above:
    return "exclusiveMinimum";
  case rule_kind::below:
    return "exclusiveMaximum";
  case rule_kind::multiple:
    return "multipleOf";
  case rule_kind::min_length:
    return "minLength";
  case rule_kind::max_length:
    return "maxLength";
  case rule_kind::pattern:
    return "pattern";
  case rule_kind::min_items:
    return "minItems";
  case rule_kind::max_items:
    return "maxItems";
  case rule_kind::min_properties:
    return "minProperties";
  case rule_kind::max_properties:
    return "maxProperties";
  case rule_kind::required:
    return "required";
  case rule_kind::dependent_required:
    return "dependentRequired";
  case rule_kind::unique:
    return "uniqueItems";
  case rule_kind::reference:
    return "$ref";
  case rule_kind::dynamic_reference:
    return "$dynamicRef";
  case rule_kind::all_of:
    return "allOf";
  case rule_kind::any_of:
    return "anyOf";
  case rule_kind::one_of:
    return "oneOf";
  case rule_kind::negation:
    return "not";
  case rule_kind::condition:
    return "if";
  case rule_kind::dependent_schema:
    return "dependentSchemas";
  case rule_kind::items:
    return "items";
  case rule_kind::contains:
    return "contains";
  case rule_kind::property_names:
    return "propertyNames";
  case rule_kind::properties:
    return "properties";
  case rule_kind::unevaluated_items:
    return "unevaluatedItems";
  case rule_kind::unevaluated_properties:
    return "unevaluatedProperties";
  }
  return {};
}

/** @brief One keyword, or some that belong together. What the numbers are depends on the kind; see `builder`. */
struct rule {
  rule_kind kind{rule_kind::never};
  std::uint32_t a{none};
  std::uint32_t b{none};
  std::uint32_t c{none};
  std::uint32_t d{none};
  std::uint32_t e{none};
};
/** @brief A schema: some of the rules. */
struct node {
  std::uint32_t first{0};
  std::uint32_t count{0};
  std::uint32_t resource{0}; // the part of a document with a URI of its own that it is in
};
/** @brief A name or a pattern, and the schema for it. */
struct link {
  std::uint32_t text{0};
  std::uint32_t target{0};
};
/** @brief A name for a schema within a resource. */
struct anchor {
  std::uint32_t resource{0};
  std::uint32_t text{0};
  std::uint32_t target{0};
  bool dynamic{false};
};
using pattern = regex<512, 16>;

/** @brief All of a schema, in tables. */
struct RELOCO_OWNER program {
  explicit program(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : nodes(alloc), rules(alloc), links(alloc), targets(alloc), texts(alloc), values(alloc), patterns(alloc),
        anchors(alloc), places(alloc) {}
  vector<node> nodes;
  vector<rule> rules;
  vector<link> links;
  vector<std::uint32_t> targets; // nodes, for lists of them
  vector<string> texts;
  vector<json> values;
  vector<pattern> patterns;
  vector<anchor> anchors;
  vector<string> places; // of the nodes
  bool tracks{false};    // whether anything asks what was looked at

  [[nodiscard]] string_view text(std::size_t i) const noexcept RELOCO_LIFETIMEBOUND { return texts[i].view(); }
  /** @brief The schema for a name, from a part of `links` that is in order. */
  [[nodiscard]] optional<std::uint32_t> find(std::uint32_t from, std::uint32_t count, string_view name) const noexcept {
    std::uint32_t to = from + count;
    while (from < to) {
      const std::uint32_t middle = from + (to - from) / 2U;
      const string_view here = text(links[middle].text);
      if (here == name) {
        return links[middle].target;
      }
      if (here < name) {
        from = middle + 1U;
      } else {
        to = middle;
      }
    }
    return nullopt;
  }
  [[nodiscard]] optional<std::uint32_t> find_anchor(std::uint32_t resource, string_view name,
                                                    bool dynamic) const noexcept {
    for (const anchor &a : anchors) {
      if (a.resource == resource && (a.dynamic || !dynamic) && text(a.text) == name) {
        return a.target;
      }
    }
    return nullopt;
  }
};

/** @brief Adds a part to a JSON pointer. */
[[nodiscard]] inline result<void> add_part(string &to, string_view part) noexcept {
  RELOCO_RETURN_IF_ERROR(to.try_push_back('/'));
  for (const char c : part) {
    RELOCO_RETURN_IF_ERROR(to.try_append(c == '~'   ? string_view("~0")
                                         : c == '/' ? string_view("~1")
                                                    : string_view(&c, 1)));
  }
  return {};
}
[[nodiscard]] inline result<void> add_part(string &to, std::size_t index) noexcept {
  array<char, 24> digits{};
  std::size_t at = digits.size();
  do {
    digits[--at] = static_cast<char>('0' + index % 10U);
    index /= 10U;
  } while (index != 0);
  return add_part(to, string_view(digits.as_span().subspan(at)));
}

/** @brief Makes a program of schemas. What is still to be read is in a list, so nothing recurses. */
class builder {
  struct work {
    value_ref<const json> from;
    std::uint32_t target;
  };
  struct resource {
    string uri;
    string place; // the URI of the document, `#`, and a pointer
    value_ref<const json> root;
    std::uint32_t target;
  };
  struct open_reference {
    std::uint32_t rule;
    std::uint32_t from; // a node
    string_view text;
    bool dynamic;
  };

public:
  builder(program &out RELOCO_LIFETIMEBOUND, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : alloc_(alloc), out_(out), work_(alloc), resources_(alloc), open_(alloc), known_(alloc), uris_(alloc) {}

  [[nodiscard]] result<void> add(string_view uri, const json &document RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    RELOCO_ASSIGN_OR_RETURN(string place, copy(uri));
    RELOCO_RETURN_IF_ERROR(place.try_push_back('#'));
    const auto r = static_cast<std::uint32_t>(resources_.size());
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t target, add_node(document, std::move(place), r));
    return add_resource(uri, document, target);
  }
  /** @brief Reads all that was added; where it is wrong is in @p where if that fails. */
  [[nodiscard]] result<void> finish(optional<string &> where) noexcept {
    std::uint32_t at = 0;
    const auto r = read_all(at);
    if (!r && where && at < out_.places.size()) {
      *where = std::exchange(out_.places[at], string(alloc_));
    }
    return r;
  }

private:
  [[nodiscard]] result<void> read_all(std::uint32_t &at) noexcept {
    for (;;) {
      if (!work_.empty()) {
        const work w = work_[work_.size() - 1U];
        work_.pop_back();
        at = w.target;
        RELOCO_RETURN_IF_ERROR(read(w));
      } else if (!open_.empty()) {
        const open_reference o = open_[open_.size() - 1U];
        open_.pop_back();
        at = o.from;
        RELOCO_RETURN_IF_ERROR(resolve(o));
      } else {
        return {};
      }
    }
  }

  [[nodiscard]] result<string> copy(string_view text) const noexcept { return string::try_allocate(alloc_, text); }
  [[nodiscard]] result<std::uint32_t> add_text(string_view text) noexcept {
    RELOCO_ASSIGN_OR_RETURN(string s, copy(text));
    RELOCO_RETURN_IF_ERROR(out_.texts.try_push_back(std::move(s)));
    return static_cast<std::uint32_t>(out_.texts.size() - 1U);
  }
  [[nodiscard]] result<std::uint32_t> add_value(const json &v) noexcept {
    RELOCO_ASSIGN_OR_RETURN(json j, v.try_clone(alloc_));
    RELOCO_RETURN_IF_ERROR(out_.values.try_push_back(std::move(j)));
    return static_cast<std::uint32_t>(out_.values.size() - 1U);
  }
  [[nodiscard]] result<std::uint32_t> add_pattern(string_view text) noexcept {
    RELOCO_RETURN_IF_ERROR(out_.patterns.try_emplace_back(string_view())); // it is large: no copy on the stack
    const std::size_t i = out_.patterns.size() - 1U;
    regex_options options;
    options.utf8 = true;
    RELOCO_RETURN_IF_ERROR(out_.patterns[i].assign(text, options));
    return static_cast<std::uint32_t>(i);
  }
  /** @brief The node for the schema at @p place, which may be there already. */
  [[nodiscard]] result<std::uint32_t> add_node(const json &from RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                               string place RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                               std::uint32_t in) noexcept {
    if (const auto old = known_.find(place.view())) {
      return std::uint32_t{*old};
    }
    const auto i = static_cast<std::uint32_t>(out_.nodes.size());
    RELOCO_RETURN_IF_ERROR(known_.try_insert(place.view(), i));
    RELOCO_RETURN_IF_ERROR(out_.places.try_push_back(std::move(place)));
    RELOCO_RETURN_IF_ERROR(out_.nodes.try_push_back(node{0, 0, in}));
    RELOCO_RETURN_IF_ERROR(work_.try_push_back(work{value_ref<const json>(from), i}));
    return i;
  }
  /** @brief The same for one in the keyword @p key of another one, and there under a name or a number. */
  template <typename... Part>
  [[nodiscard]] result<std::uint32_t> add_child(std::uint32_t parent, const json &from RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                                string_view key, Part... part) noexcept {
    RELOCO_ASSIGN_OR_RETURN(string place, copy(out_.places[parent].view()));
    RELOCO_RETURN_IF_ERROR(add_part(place, key));
    result<void> r{};
    ((r = r ? add_part(place, part) : r), ...);
    RELOCO_RETURN_IF_ERROR(r);
    return add_node(from, std::move(place), out_.nodes[parent].resource);
  }
  [[nodiscard]] result<void> add_resource(string_view uri, const json &root RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                          std::uint32_t target) noexcept {
    const string_view name = uri.substr(0, uri.find('#'));
    RELOCO_ASSIGN_OR_RETURN(string own, copy(name));
    RELOCO_ASSIGN_OR_RETURN(string place, copy(out_.places[target].view()));
    RELOCO_RETURN_IF_ERROR(uris_.try_assign(name, static_cast<std::uint32_t>(resources_.size())));
    return resources_.try_push_back(resource{std::move(own), std::move(place), value_ref<const json>(root), target});
  }
  [[nodiscard]] result<void> add_anchor(std::uint32_t target, string_view name, bool dynamic) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t text, add_text(name));
    return out_.anchors.try_push_back(anchor{out_.nodes[target].resource, text, target, dynamic});
  }
  [[nodiscard]] result<void> add_rule(rule r) noexcept { return out_.rules.try_push_back(r); }

  [[nodiscard]] static optional<const json &> look(const json &in RELOCO_LIFETIMEBOUND, string_view key) noexcept {
    const auto found = in.try_at(key);
    return found ? optional<const json &>(*found) : optional<const json &>();
  }
  [[nodiscard]] static result<string_view> text_in(const json &v RELOCO_LIFETIMEBOUND) noexcept {
    return v.is_string() ? v.get<string_view>() : result<string_view>(reloco::unexpected(error::bad_message));
  }

  [[nodiscard]] static constexpr bool has_scheme(string_view uri) noexcept {
    for (std::size_t i = 0; i < uri.size(); ++i) {
      const char c = uri[i];
      const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
      if (c == ':') {
        return i != 0;
      }
      if (!letter && (i == 0 || !((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.'))) {
        return false;
      }
    }
    return false;
  }
  /** @brief What a URI means in a resource. */
  [[nodiscard]] result<string> absolute(string_view base, string_view uri) const noexcept {
    if (has_scheme(uri)) {
      return copy(uri);
    }
    if (const auto b = url_view::parse(base)) {
      return resolve_url(*b, uri, alloc_);
    }
    const std::size_t slash = base.rfind('/');
    if (uri.starts_with('/') || has_scheme(base) || slash == string_view::npos) {
      return copy(uri);
    }
    RELOCO_ASSIGN_OR_RETURN(string out, copy(base.substr(0, slash + 1U)));
    RELOCO_RETURN_IF_ERROR(out.try_append(uri));
    return out;
  }

  /** @brief The node that a reference means. */
  [[nodiscard]] result<std::uint32_t> target_of(std::uint32_t in, string_view text, bool &by_name) noexcept {
    const std::size_t hash = text.find('#');
    const string_view uri = text.substr(0, hash);
    if (!uri.empty()) {
      RELOCO_ASSIGN_OR_RETURN(const string name, absolute(resources_[in].uri.view(), uri));
      const auto found = uris_.find(name.view());
      if (!found) {
        return reloco::unexpected(error::not_found);
      }
      in = out_.nodes[resources_[*found].target].resource; // it may have a name of its own as well
    }
    if (hash == string_view::npos || hash + 1U == text.size()) {
      return resources_[in].target;
    }
    RELOCO_ASSIGN_OR_RETURN(const string fragment, percent_decode(text.substr(hash).substr(1), alloc_));
    if (!fragment.view().starts_with('/')) {
      by_name = true;
      const auto named = out_.find_anchor(in, fragment.view(), false);
      return named ? result<std::uint32_t>(*named) : reloco::unexpected(error::not_found);
    }
    RELOCO_ASSIGN_OR_RETURN(string place, copy(resources_[in].place.view()));
    RELOCO_RETURN_IF_ERROR(place.try_append(fragment.view()));
    const auto around = known_.longest_prefix(place.view());
    const std::uint32_t owner = around ? out_.nodes[around->value].resource : in;
    const auto there = json_at(*resources_[in].root, fragment.view());
    RELOCO_RETURN_IF_ERROR(there);
    return add_node(*there, std::move(place), owner);
  }
  [[nodiscard]] result<void> resolve(const open_reference &o) noexcept {
    const std::uint32_t in = out_.nodes[o.from].resource;
    bool by_name = false;
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t target, target_of(in, o.text, by_name));
    out_.rules[o.rule].a = target;
    if (o.dynamic && by_name) {
      const string_view name = o.text.substr(o.text.find('#')).substr(1);
      if (out_.find_anchor(out_.nodes[target].resource, name, true)) {
        RELOCO_ASSIGN_OR_RETURN(out_.rules[o.rule].b, add_text(name));
      }
    }
    return {};
  }

  [[nodiscard]] result<void> read(const work &w) noexcept {
    const auto first = static_cast<std::uint32_t>(out_.rules.size());
    const json &s = *w.from;
    if (s.is_object()) {
      RELOCO_RETURN_IF_ERROR(read_names(w.target, s));
      RELOCO_RETURN_IF_ERROR(read_values(s));
      RELOCO_RETURN_IF_ERROR(read_sizes(s));
      RELOCO_RETURN_IF_ERROR(read_required(s));
      RELOCO_RETURN_IF_ERROR(read_references(w.target, s));
      RELOCO_RETURN_IF_ERROR(read_choices(w.target, s));
      RELOCO_RETURN_IF_ERROR(read_dependent(w.target, s));
      RELOCO_RETURN_IF_ERROR(read_items(w.target, s));
      RELOCO_RETURN_IF_ERROR(read_properties(w.target, s));
      RELOCO_RETURN_IF_ERROR(read_unevaluated(w.target, s));
    } else {
      const auto all = s.get<bool>();
      if (!all) {
        return reloco::unexpected(error::bad_message);
      }
      if (!*all) {
        RELOCO_RETURN_IF_ERROR(add_rule(rule{}));
      }
    }
    out_.nodes[w.target].first = first;
    out_.nodes[w.target].count = static_cast<std::uint32_t>(out_.rules.size()) - first;
    return {};
  }

  [[nodiscard]] result<void> read_names(std::uint32_t target, const json &s RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    if (const auto id = look(s, "$id")) {
      RELOCO_ASSIGN_OR_RETURN(const string_view text, text_in(*id));
      if (text.starts_with('#')) { // as draft 7 has it
        RELOCO_RETURN_IF_ERROR(add_anchor(target, text.substr(1), false));
      } else {
        const std::uint32_t in = out_.nodes[target].resource;
        RELOCO_ASSIGN_OR_RETURN(const string uri, absolute(resources_[in].uri.view(), text));
        out_.nodes[target].resource = static_cast<std::uint32_t>(resources_.size());
        RELOCO_RETURN_IF_ERROR(add_resource(uri.view(), s, target));
      }
    }
    if (const auto name = look(s, "$anchor")) {
      RELOCO_ASSIGN_OR_RETURN(const string_view text, text_in(*name));
      RELOCO_RETURN_IF_ERROR(add_anchor(target, text, false));
    }
    if (const auto name = look(s, "$dynamicAnchor")) {
      RELOCO_ASSIGN_OR_RETURN(const string_view text, text_in(*name));
      RELOCO_RETURN_IF_ERROR(add_anchor(target, text, true));
    }
    for (const string_view key : {string_view("$defs"), string_view("definitions")}) {
      const auto all = look(s, key);
      if (!all) {
        continue;
      }
      if (!all->is_object()) {
        return reloco::unexpected(error::bad_message);
      }
      for (const auto &e : all->items()) {
        RELOCO_RETURN_IF_ERROR(add_child(target, e.value(), key, e.key()));
      }
    }
    return {};
  }

  [[nodiscard]] result<void> read_values(const json &s) noexcept {
    if (const auto type = look(s, "type")) {
      std::uint32_t bits = 0;
      const std::size_t count = type->is_array() ? type->size() : 1U;
      auto entry = type->is_array() ? type->begin() : json::const_iterator();
      for (std::size_t i = 0; i < count; ++i) {
        RELOCO_ASSIGN_OR_RETURN(const string_view name, text_in(type->is_array() ? *entry : *type));
        const std::uint32_t bit = type_of(name);
        if (bit == 0) {
          return reloco::unexpected(error::bad_message);
        }
        bits |= bit;
        if (type->is_array()) {
          ++entry;
        }
      }
      RELOCO_RETURN_IF_ERROR(add_rule(rule{rule_kind::type, bits}));
    }
    if (const auto v = look(s, "const")) {
      RELOCO_ASSIGN_OR_RETURN(const std::uint32_t i, add_value(*v));
      RELOCO_RETURN_IF_ERROR(add_rule(rule{rule_kind::one_value, i}));
    }
    if (const auto all = look(s, "enum")) {
      if (!all->is_array()) {
        return reloco::unexpected(error::bad_message);
      }
      const auto from = static_cast<std::uint32_t>(out_.values.size());
      for (const json &v : *all) {
        RELOCO_RETURN_IF_ERROR(add_value(v));
      }
      RELOCO_RETURN_IF_ERROR(
          add_rule(rule{rule_kind::values, from, static_cast<std::uint32_t>(out_.values.size()) - from}));
    }
    for (const rule_kind k :
         {rule_kind::minimum, rule_kind::maximum, rule_kind::above, rule_kind::below, rule_kind::multiple}) {
      if (const auto v = look(s, keyword_of(k))) {
        const auto n = number::of(*v);
        if (!n || (k == rule_kind::multiple && (n->bits == 0 || n->negative))) {
          return reloco::unexpected(error::bad_message);
        }
        RELOCO_ASSIGN_OR_RETURN(const std::uint32_t i, add_value(*v));
        RELOCO_RETURN_IF_ERROR(add_rule(rule{k, i}));
      }
    }
    if (const auto p = look(s, "pattern")) {
      RELOCO_ASSIGN_OR_RETURN(const string_view text, text_in(*p));
      RELOCO_ASSIGN_OR_RETURN(const std::uint32_t i, add_pattern(text));
      RELOCO_RETURN_IF_ERROR(add_rule(rule{rule_kind::pattern, i}));
    }
    return {};
  }

  [[nodiscard]] static result<std::uint32_t> size_in(const json &s, string_view key, std::uint32_t otherwise) noexcept {
    const auto v = look(s, key);
    if (!v) {
      return otherwise;
    }
    const auto n = number::of(*v);
    const auto size = n ? size_of(*n) : nullopt;
    return size ? result<std::uint32_t>(*size) : reloco::unexpected(error::bad_message);
  }
  [[nodiscard]] result<void> read_sizes(const json &s) noexcept {
    for (const rule_kind k : {rule_kind::min_length, rule_kind::max_length, rule_kind::min_items, rule_kind::max_items,
                              rule_kind::min_properties, rule_kind::max_properties}) {
      RELOCO_ASSIGN_OR_RETURN(const std::uint32_t size, size_in(s, keyword_of(k), none));
      if (size != none) {
        RELOCO_RETURN_IF_ERROR(add_rule(rule{k, size}));
      }
    }
    if (const auto u = look(s, "uniqueItems")) {
      RELOCO_ASSIGN_OR_RETURN(const bool on, u->get<bool>());
      if (on) {
        RELOCO_RETURN_IF_ERROR(add_rule(rule{rule_kind::unique}));
      }
    }
    return {};
  }

  /** @brief A rule for a list of names: `a` and `b` say where they are, and `c` which one asks for them. */
  [[nodiscard]] result<void> add_names(rule_kind k, const json &all, std::uint32_t asks) noexcept {
    if (!all.is_array()) {
      return reloco::unexpected(error::bad_message);
    }
    const auto from = static_cast<std::uint32_t>(out_.texts.size());
    for (const json &v : all) {
      RELOCO_ASSIGN_OR_RETURN(const string_view name, text_in(v));
      RELOCO_RETURN_IF_ERROR(add_text(name));
    }
    return add_rule(rule{k, from, static_cast<std::uint32_t>(out_.texts.size()) - from, asks});
  }
  [[nodiscard]] result<void> read_required(const json &s) noexcept {
    if (const auto all = look(s, "required")) {
      RELOCO_RETURN_IF_ERROR(add_names(rule_kind::required, *all, none));
    }
    for (const string_view key : {string_view("dependentRequired"), string_view("dependencies")}) {
      const auto all = look(s, key);
      if (!all) {
        continue;
      }
      if (!all->is_object()) {
        return reloco::unexpected(error::bad_message);
      }
      for (const auto &e : all->items()) {
        if (key == "dependencies" && !e.value().is_array()) {
          continue; // a schema
        }
        RELOCO_ASSIGN_OR_RETURN(const std::uint32_t name, add_text(e.key()));
        RELOCO_RETURN_IF_ERROR(add_names(rule_kind::dependent_required, e.value(), name));
      }
    }
    return {};
  }
  [[nodiscard]] result<void> read_references(std::uint32_t target,
                                             const json &s RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    for (const rule_kind k : {rule_kind::reference, rule_kind::dynamic_reference}) {
      if (const auto r = look(s, keyword_of(k))) {
        RELOCO_ASSIGN_OR_RETURN(const string_view text, text_in(*r));
        RELOCO_RETURN_IF_ERROR(open_.try_push_back(open_reference{static_cast<std::uint32_t>(out_.rules.size()), target,
                                                                  text, k == rule_kind::dynamic_reference}));
        RELOCO_RETURN_IF_ERROR(add_rule(rule{k}));
      }
    }
    return {};
  }
  /** @brief Adds the schemas in a list to `targets`; how many. */
  [[nodiscard]] result<std::uint32_t> add_list(std::uint32_t target, const json &all RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                               string_view key) noexcept {
    if (!all.is_array()) {
      return reloco::unexpected(error::bad_message);
    }
    std::uint32_t count = 0;
    for (const json &v : all) {
      RELOCO_ASSIGN_OR_RETURN(const std::uint32_t child, add_child(target, v, key, std::size_t{count}));
      RELOCO_RETURN_IF_ERROR(out_.targets.try_push_back(child));
      ++count;
    }
    return count;
  }
  /** @brief The schema in a keyword, or `none`. */
  [[nodiscard]] result<std::uint32_t> one(std::uint32_t target, const json &s RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                          string_view key) noexcept {
    const auto v = look(s, key);
    return v ? add_child(target, *v, key) : result<std::uint32_t>(none);
  }
  [[nodiscard]] result<void> read_choices(std::uint32_t target,
                                          const json &s RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    for (const rule_kind k : {rule_kind::all_of, rule_kind::any_of, rule_kind::one_of}) {
      if (const auto all = look(s, keyword_of(k))) {
        const auto from = static_cast<std::uint32_t>(out_.targets.size());
        RELOCO_ASSIGN_OR_RETURN(const std::uint32_t count, add_list(target, *all, keyword_of(k)));
        RELOCO_RETURN_IF_ERROR(add_rule(rule{k, from, count}));
      }
    }
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t negated, one(target, s, "not"));
    if (negated != none) {
      RELOCO_RETURN_IF_ERROR(add_rule(rule{rule_kind::negation, negated}));
    }
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t condition, one(target, s, "if"));
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t then, one(target, s, "then"));
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t otherwise, one(target, s, "else"));
    return condition == none ? result<void>() : add_rule(rule{rule_kind::condition, condition, then, otherwise});
  }
  [[nodiscard]] result<void> read_dependent(std::uint32_t target,
                                            const json &s RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    for (const string_view key : {string_view("dependentSchemas"), string_view("dependencies")}) {
      const auto all = look(s, key);
      if (!all) {
        continue;
      }
      if (!all->is_object()) {
        return reloco::unexpected(error::bad_message);
      }
      for (const auto &e : all->items()) {
        if (key == "dependencies" && e.value().is_array()) {
          continue; // names
        }
        RELOCO_ASSIGN_OR_RETURN(const std::uint32_t name, add_text(e.key()));
        RELOCO_ASSIGN_OR_RETURN(const std::uint32_t child, add_child(target, e.value(), key, e.key()));
        RELOCO_RETURN_IF_ERROR(add_rule(rule{rule_kind::dependent_schema, name, child}));
      }
    }
    return {};
  }
  /** @brief `items`: those at the beginning are in `targets` at `a`, `b` of them, and the one for the rest is `c`. */
  [[nodiscard]] result<void> read_items(std::uint32_t target, const json &s RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    const auto items = look(s, "items");
    const bool old = items && items->is_array();
    const string_view list = old ? string_view("items") : string_view("prefixItems");
    const auto from = static_cast<std::uint32_t>(out_.targets.size());
    std::uint32_t count = 0;
    if (const auto all = look(s, list)) {
      RELOCO_ASSIGN_OR_RETURN(count, add_list(target, *all, list));
    }
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t rest, one(target, s, old ? "additionalItems" : "items"));
    if (count != 0 || rest != none) {
      RELOCO_RETURN_IF_ERROR(add_rule(rule{rule_kind::items, from, count, rest}));
    }
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t some, one(target, s, "contains"));
    if (some != none) {
      RELOCO_ASSIGN_OR_RETURN(const std::uint32_t least, size_in(s, "minContains", 1));
      RELOCO_ASSIGN_OR_RETURN(const std::uint32_t most, size_in(s, "maxContains", none));
      RELOCO_RETURN_IF_ERROR(add_rule(rule{rule_kind::contains, some, least, most}));
    }
    return {};
  }
  /** @brief Those by name are in `links` at `a`, `b` of them; those by pattern at `c`, `d` of them; and `e` is the one
   * for all others. */
  [[nodiscard]] result<void> read_properties(std::uint32_t target,
                                             const json &s RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t names, one(target, s, "propertyNames"));
    if (names != none) {
      RELOCO_RETURN_IF_ERROR(add_rule(rule{rule_kind::property_names, names}));
    }
    rule r{rule_kind::properties, static_cast<std::uint32_t>(out_.links.size()), 0, 0, 0};
    if (const auto all = look(s, "properties")) {
      if (!all->is_object()) {
        return reloco::unexpected(error::bad_message);
      }
      for (const auto &e : all->items()) {
        RELOCO_ASSIGN_OR_RETURN(const std::uint32_t name, add_text(e.key()));
        RELOCO_ASSIGN_OR_RETURN(const std::uint32_t child, add_child(target, e.value(), "properties", e.key()));
        RELOCO_RETURN_IF_ERROR(out_.links.try_push_back(link{name, child}));
      }
      r.b = static_cast<std::uint32_t>(out_.links.size()) - r.a;
      const vector<string> &texts = out_.texts;
      span<link>(out_.links).subspan(r.a).sort_unstable_by([&texts](const link &x, const link &y) noexcept {
        return texts[x.text].view() < texts[y.text].view();
      });
    }
    r.c = static_cast<std::uint32_t>(out_.links.size());
    if (const auto all = look(s, "patternProperties")) {
      if (!all->is_object()) {
        return reloco::unexpected(error::bad_message);
      }
      for (const auto &e : all->items()) {
        RELOCO_ASSIGN_OR_RETURN(const std::uint32_t name, add_pattern(e.key()));
        RELOCO_ASSIGN_OR_RETURN(const std::uint32_t child, add_child(target, e.value(), "patternProperties", e.key()));
        RELOCO_RETURN_IF_ERROR(out_.links.try_push_back(link{name, child}));
      }
      r.d = static_cast<std::uint32_t>(out_.links.size()) - r.c;
    }
    RELOCO_ASSIGN_OR_RETURN(r.e, one(target, s, "additionalProperties"));
    return r.b == 0 && r.d == 0 && r.e == none ? result<void>() : add_rule(r);
  }
  [[nodiscard]] result<void> read_unevaluated(std::uint32_t target,
                                              const json &s RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    for (const rule_kind k : {rule_kind::unevaluated_items, rule_kind::unevaluated_properties}) {
      RELOCO_ASSIGN_OR_RETURN(const std::uint32_t child, one(target, s, keyword_of(k)));
      if (child != none) {
        out_.tracks = true;
        RELOCO_RETURN_IF_ERROR(add_rule(rule{k, child}));
      }
    }
    return {};
  }

  allocator_ref alloc_;
  program &out_;
  vector<work> work_;
  vector<resource> resources_;
  vector<open_reference> open_;
  text_map<std::uint32_t> known_; // the nodes, by their places
  text_map<std::uint32_t> uris_;  // the resources
};

/** @brief Checks one document. What is open is in a list, so nothing recurses. */
class runner {
  /** @brief What is checked: a value, or the name of a property as if it were one. */
  struct subject {
    value_ref<const json> value;
    optional<string_view> name{};

    [[nodiscard]] optional<string_view> text() const noexcept {
      if (name) {
        return name;
      }
      return text_of(*value);
    }
    [[nodiscard]] optional<const json &> array() const noexcept {
      return !name && value->is_array() ? optional<const json &>(*value) : optional<const json &>();
    }
    [[nodiscard]] optional<const json &> object() const noexcept {
      return !name && value->is_object() ? optional<const json &>(*value) : optional<const json &>();
    }
    [[nodiscard]] optional<number> as_number() const noexcept { return name ? nullopt : number::of(*value); }
    [[nodiscard]] std::uint32_t type() const noexcept {
      if (name) {
        return is_string;
      }
      switch (value->type()) {
      case json_type::null:
        return is_null;
      case json_type::boolean:
        return is_boolean;
      case json_type::number_integer:
      case json_type::number_unsigned:
        return is_number | is_integer;
      case json_type::number_float: {
        const auto n = number::of(*value);
        return n && n->is_integer() ? is_number | is_integer : is_number;
      }
      case json_type::text:
        return is_string;
      case json_type::array:
        return is_array;
      case json_type::object:
        return is_object;
      case json_type::binary:
        break; // CBOR's: no type of JSON
      }
      return 0;
    }
    [[nodiscard]] bool equals(const json &other) const noexcept {
      if (name) {
        return text_of(other) == name;
      }
      return json_equivalent(*value, other);
    }
  };
  /** @brief A schema that is being applied to a value. */
  struct frame {
    std::uint32_t target;
    subject at;
    std::uint32_t rule{0}; // the one that is looked at
    std::size_t marks{0};  // where those of this frame begin
    // How far the rule is; all of it begins at zero for each.
    std::uint32_t i{0};
    std::uint32_t phase{0};
    std::size_t hits{0};
    std::size_t end{0};
    json::const_iterator entry{};
    bool started{false};
    bool matched{false};

    bool in_place{true};  // for the same value as the one before
    bool decisive{true};  // if this fails, all does
    bool by_index{false}; // where the value is in that of the one before
    string_view key{};
    std::uint32_t index{0};
  };
  enum class outcome : std::uint8_t { pass, fail, passed_on, call };
  /** @brief What to do next. */
  struct action {
    outcome what{outcome::pass};
    std::uint32_t target{0};
    optional<const json &> value{}; // another one than that of the frame
    optional<string_view> name{};
    bool decisive{true};
    string_view key{};
    std::uint32_t index{0};
    bool by_index{false};
  };

public:
  runner(const program &p RELOCO_LIFETIMEBOUND, const json_schema_limits &limits,
         allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : p_(p), limits_(limits), alloc_(alloc), frames_(alloc), marks_(alloc) {}

  [[nodiscard]] result<bool> run(const json &value RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                 optional<json_schema_verdict &> verdict) noexcept {
    RELOCO_RETURN_IF_ERROR(frames_.try_push_back(frame{0, subject{value_ref<const json>(value)}}));
    optional<bool> answer{};
    while (!frames_.empty()) {
      RELOCO_RETURN_IF_ERROR(charge(1));
      frame f = frames_[frames_.size() - 1U]; // goes back when the rule is done with it
      const node &n = p_.nodes[f.target];
      if (f.rule == n.count) {
        answer = true;
        leave(true);
        continue;
      }
      const rule &r = p_.rules[std::size_t{n.first} + f.rule];
      RELOCO_ASSIGN_OR_RETURN(const action a, step(f, r, answer));
      answer = nullopt;
      switch (a.what) {
      case outcome::pass:
        ++f.rule;
        f.i = f.phase = 0;
        f.hits = 0;
        f.started = f.matched = false;
        frames_[frames_.size() - 1U] = f;
        break;
      case outcome::fail:
        if (f.decisive && verdict) {
          RELOCO_RETURN_IF_ERROR(tell(*verdict, f, r));
        }
        [[fallthrough]];
      case outcome::passed_on:
        answer = false;
        leave(false);
        break;
      case outcome::call:
        frames_[frames_.size() - 1U] = f;
        RELOCO_RETURN_IF_ERROR(enter(f, a));
        break;
      }
    }
    return answer.value_or(true);
  }

private:
  [[nodiscard]] result<void> charge(std::size_t steps) noexcept {
    if (steps > limits_.max_steps - steps_) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    steps_ += steps;
    return {};
  }
  [[nodiscard]] result<void> enter(const frame &from, const action &a) noexcept {
    if (frames_.size() >= limits_.max_depth) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    frame f{a.target, from.at};
    f.in_place = !a.value && !a.name;
    if (a.name) {
      f.at.name = a.name;
    } else if (a.value) {
      f.at.value = value_ref<const json>(*a.value);
    }
    f.marks = marks_.size();
    f.decisive = from.decisive && a.decisive;
    f.key = a.key;
    f.index = a.index;
    f.by_index = a.by_index;
    return frames_.try_push_back(f);
  }
  void leave(bool good) noexcept {
    const frame &f = frames_[frames_.size() - 1U];
    if (!good || !f.in_place) {
      marks_.truncate(f.marks);
    }
    frames_.pop_back();
  }
  /** @brief Notes that a rule said something about an entry, for the `unevaluated` ones. */
  [[nodiscard]] result<void> mark(std::uint32_t entry) noexcept {
    return p_.tracks ? marks_.try_push_back(entry) : result<void>();
  }
  /** @brief Where a rule failed. */
  [[nodiscard]] result<void> tell(json_schema_verdict &v, const frame &last, const rule &r) const noexcept {
    v.instance = string(alloc_);
    for (const frame &f : frames_) {
      if (!f.in_place) {
        RELOCO_RETURN_IF_ERROR(f.by_index ? add_part(v.instance, std::size_t{f.index}) : add_part(v.instance, f.key));
      }
    }
    RELOCO_ASSIGN_OR_RETURN(v.schema, string::try_allocate(alloc_, p_.places[last.target].view()));
    return r.kind == rule_kind::never ? result<void>() : add_part(v.schema, keyword_of(r.kind));
  }

  [[nodiscard]] static action answer_of(bool good) noexcept { return {good ? outcome::pass : outcome::fail}; }
  [[nodiscard]] static action call(std::uint32_t target, bool decisive = true) noexcept {
    action a;
    a.what = outcome::call;
    a.target = target;
    a.decisive = decisive;
    return a;
  }
  [[nodiscard]] static action call_item(std::uint32_t target, const json &item RELOCO_LIFETIMEBOUND,
                                        std::uint32_t index, bool decisive = true) noexcept {
    action a = call(target, decisive);
    a.value = item;
    a.index = index;
    a.by_index = true;
    return a;
  }
  [[nodiscard]] static action call_member(std::uint32_t target, const json::const_iterator &e) noexcept {
    action a = call(target);
    a.value = *e;
    a.key = e.key();
    return a;
  }

  /** @brief Goes on with a rule; @p child is what came of the schema that it asked for. */
  [[nodiscard]] result<action> step(frame &f, const rule &r, optional<bool> child) noexcept {
    switch (r.kind) {
    case rule_kind::never:
      return answer_of(false);
    case rule_kind::type:
    case rule_kind::one_value:
    case rule_kind::values:
    case rule_kind::minimum:
    case rule_kind::maximum:
    case rule_kind::above:
    case rule_kind::below:
    case rule_kind::multiple:
    case rule_kind::min_length:
    case rule_kind::max_length:
    case rule_kind::pattern:
      return answer_of(holds_for_value(f.at, r));
    case rule_kind::min_items:
    case rule_kind::max_items:
    case rule_kind::min_properties:
    case rule_kind::max_properties:
    case rule_kind::required:
    case rule_kind::dependent_required:
      return answer_of(holds_for_size(f.at, r));
    case rule_kind::unique: {
      RELOCO_ASSIGN_OR_RETURN(const bool good, is_unique(f.at));
      return answer_of(good);
    }
    case rule_kind::reference:
    case rule_kind::dynamic_reference:
    case rule_kind::dependent_schema:
      if (child.has_value()) {
        return *child ? action{} : action{outcome::passed_on};
      }
      return in_place_of(f.at, r);
    case rule_kind::all_of:
    case rule_kind::any_of:
    case rule_kind::one_of:
    case rule_kind::negation:
    case rule_kind::condition:
      return choose(f, r, child);
    case rule_kind::items:
      return each_item(f, r, child);
    case rule_kind::contains:
      return some_items(f, r, child);
    case rule_kind::property_names:
      return each_name(f, r, child);
    case rule_kind::properties:
      return each_property(f, r, child);
    case rule_kind::unevaluated_items:
    case rule_kind::unevaluated_properties:
      return each_other(f, r, child);
    }
    return action{};
  }

  [[nodiscard]] bool holds_for_value(const subject &at, const rule &r) const noexcept {
    switch (r.kind) {
    case rule_kind::type:
      return (at.type() & r.a) != 0;
    case rule_kind::one_value:
      return at.equals(p_.values[r.a]);
    case rule_kind::values:
      for (std::uint32_t i = 0; i < r.b; ++i) {
        if (at.equals(p_.values[std::size_t{r.a} + i])) {
          return true;
        }
      }
      return false;
    case rule_kind::min_length:
    case rule_kind::max_length: {
      const auto text = at.text();
      if (!text) {
        return true;
      }
      std::size_t count = 0;
      for (std::size_t i = 0; i < text->size(); i += decode_utf8(*text, i).length) {
        ++count;
      }
      return r.kind == rule_kind::min_length ? count >= r.a : count <= r.a;
    }
    case rule_kind::pattern: {
      const auto text = at.text();
      return !text || p_.patterns[r.a].contains(*text);
    }
    default:
      break;
    }
    const auto n = at.as_number();
    if (!n) {
      return true;
    }
    if (r.kind == rule_kind::multiple) {
      return is_multiple(*at.value, p_.values[r.a]);
    }
    const int order = n->compare(number::of(p_.values[r.a]).value_or(number{}));
    return r.kind == rule_kind::minimum   ? order >= 0
           : r.kind == rule_kind::maximum ? order <= 0
           : r.kind == rule_kind::above   ? order > 0
                                          : order < 0;
  }
  [[nodiscard]] bool holds_for_size(const subject &at, const rule &r) const noexcept {
    if (r.kind == rule_kind::min_items || r.kind == rule_kind::max_items) {
      const auto list = at.array();
      return !list || (r.kind == rule_kind::min_items ? list->size() >= r.a : list->size() <= r.a);
    }
    const auto object = at.object();
    if (!object) {
      return true;
    }
    if (r.kind == rule_kind::min_properties || r.kind == rule_kind::max_properties) {
      return r.kind == rule_kind::min_properties ? object->size() >= r.a : object->size() <= r.a;
    }
    if (r.kind == rule_kind::dependent_required && !object->contains(p_.text(r.c))) {
      return true;
    }
    for (std::uint32_t i = 0; i < r.b; ++i) {
      if (!object->contains(p_.text(std::size_t{r.a} + i))) {
        return false;
      }
    }
    return true;
  }

  /** @brief Something that is the same for values that are, and differs for most others. */
  [[nodiscard]] static std::uint64_t hash_of(const json &v) noexcept {
    const auto mix = [](std::uint64_t h, std::uint64_t x) noexcept {
      h = (h ^ x) * 0x9E3779B97F4A7C15U;
      return h ^ h >> 29U;
    };
    if (const auto n = number::of(v)) {
      return mix(mix(1U + (n->negative ? 1U : 0U), n->bits), static_cast<std::uint64_t>(n->exponent));
    }
    std::uint64_t h = 3U + static_cast<std::uint64_t>(v.type());
    if (const auto text = text_of(v)) {
      for (const char c : *text) {
        h = mix(h, static_cast<unsigned char>(c));
      }
    } else if (const auto on = v.get<bool>()) {
      h = mix(h, *on ? 1U : 0U);
    } else if (v.is_array()) {
      h = mix(h, v.size());
    }
    return h;
  }
  [[nodiscard]] result<bool> is_unique(const subject &at) noexcept {
    struct entry {
      std::uint64_t hash;
      value_ref<const json> value;
    };
    const auto list = at.array();
    if (!list || list->size() < 2) {
      return true;
    }
    RELOCO_RETURN_IF_ERROR(charge(list->size()));
    vector<entry> all(alloc_);
    RELOCO_RETURN_IF_ERROR(all.try_reserve(list->size()));
    for (const json &v : *list) {
      RELOCO_RETURN_IF_ERROR(all.try_push_back(entry{hash_of(v), value_ref<const json>(v)}));
    }
    span<entry>(all).sort_unstable_by([](const entry &a, const entry &b) noexcept { return a.hash < b.hash; });
    for (std::size_t i = 1; i < all.size(); ++i) {
      for (std::size_t k = i; k != 0 && all[k - 1U].hash == all[i].hash; --k) {
        RELOCO_RETURN_IF_ERROR(charge(1));
        if (json_equivalent(*all[k - 1U].value, *all[i].value)) {
          return false;
        }
      }
    }
    return true;
  }

  [[nodiscard]] action in_place_of(const subject &at, const rule &r) const noexcept {
    if (r.kind == rule_kind::dependent_schema) {
      const auto object = at.object();
      return object && object->contains(p_.text(r.a)) ? call(r.b) : action{};
    }
    if (r.kind == rule_kind::dynamic_reference && r.b != none) { // the outermost schema with this name
      for (const frame &f : frames_) {
        if (const auto named = p_.find_anchor(p_.nodes[f.target].resource, p_.text(r.b), true)) {
          return call(*named);
        }
      }
    }
    return call(r.a);
  }
  [[nodiscard]] action choose(frame &f, const rule &r, optional<bool> child) const noexcept {
    if (r.kind == rule_kind::negation) {
      return child.has_value() ? answer_of(!*child) : call(r.a, false);
    }
    if (r.kind == rule_kind::condition) {
      if (f.phase == 0) {
        f.phase = 1;
        return call(r.a, false);
      }
      if (f.phase == 1) {
        f.phase = 2;
        const std::uint32_t then = child.value_or(false) ? r.b : r.c;
        return then == none ? action{} : call(then);
      }
      return child.value_or(true) ? action{} : action{outcome::passed_on};
    }
    if (r.kind == rule_kind::all_of && child == false) {
      return action{outcome::passed_on};
    }
    if (child == true) {
      ++f.hits;
      if (r.kind == rule_kind::any_of && !p_.tracks) {
        return action{};
      }
      if (r.kind == rule_kind::one_of && f.hits > 1) {
        return answer_of(false);
      }
    }
    if (f.i == r.b) {
      return answer_of(r.kind == rule_kind::all_of || f.hits != 0);
    }
    return call(p_.targets[std::size_t{r.a} + f.i++], r.kind == rule_kind::all_of);
  }

  [[nodiscard]] result<action> each_item(frame &f, const rule &r, optional<bool> child) noexcept {
    const auto list = f.at.array();
    if (!list) {
      return action{};
    }
    if (!f.started) {
      f.started = true;
      f.entry = list->begin();
    } else if (!child.value_or(true)) {
      return action{outcome::passed_on};
    } else {
      RELOCO_RETURN_IF_ERROR(mark(f.i - 1U));
    }
    const std::uint32_t target = f.i < r.b ? p_.targets[std::size_t{r.a} + f.i] : r.c;
    if (f.entry == list->end() || target == none) {
      return action{};
    }
    const action a = call_item(target, *f.entry, f.i);
    ++f.entry;
    ++f.i;
    return a;
  }
  [[nodiscard]] result<action> some_items(frame &f, const rule &r, optional<bool> child) noexcept {
    const auto list = f.at.array();
    if (!list) {
      return action{};
    }
    if (!f.started) {
      f.started = true;
      f.entry = list->begin();
    } else if (child.value_or(false)) {
      RELOCO_RETURN_IF_ERROR(mark(f.i - 1U));
      ++f.hits;
      if (r.c != none && f.hits > r.c) {
        return answer_of(false);
      }
    }
    const bool enough = f.hits >= r.b;
    if (f.entry == list->end() || (enough && r.c == none && !p_.tracks)) {
      return answer_of(enough);
    }
    const action a = call_item(r.a, *f.entry, f.i, false);
    ++f.entry;
    ++f.i;
    return a;
  }
  [[nodiscard]] result<action> each_name(frame &f, const rule &r, optional<bool> child) const noexcept {
    const auto object = f.at.object();
    if (!object) {
      return action{};
    }
    if (!f.started) {
      f.started = true;
      f.entry = object->begin();
    } else if (!child.value_or(true)) {
      return action{outcome::passed_on};
    }
    if (f.entry == object->end()) {
      return action{};
    }
    action a = call(r.a);
    a.name = f.entry.key();
    a.key = f.entry.key();
    ++f.entry;
    return a;
  }
  [[nodiscard]] result<action> each_property(frame &f, const rule &r, optional<bool> child) noexcept {
    const auto object = f.at.object();
    if (!object) {
      return action{};
    }
    if (!f.started) {
      f.started = true;
      f.entry = object->begin();
    } else if (!child.value_or(true)) {
      return action{outcome::passed_on};
    }
    for (; f.entry != object->end(); ++f.entry) {
      RELOCO_RETURN_IF_ERROR(charge(1));
      const string_view key = f.entry.key();
      while (f.phase <= r.d) { // first by its name, then by each pattern
        const std::uint32_t k = f.phase++;
        const auto target = k == 0 ? p_.find(r.a, r.b, key) : by_pattern(std::size_t{r.c} + (k - 1U), key);
        if (target) {
          f.matched = true;
          return call_member(*target, f.entry);
        }
      }
      if (!f.matched && r.e != none) {
        f.matched = true;
        return call_member(r.e, f.entry);
      }
      if (f.matched) {
        RELOCO_RETURN_IF_ERROR(mark(f.i));
      }
      ++f.i;
      f.phase = 0;
      f.matched = false;
    }
    return action{};
  }
  [[nodiscard]] optional<std::uint32_t> by_pattern(std::size_t i, string_view key) const noexcept {
    const link &l = p_.links[i];
    return p_.patterns[l.text].contains(key) ? optional<std::uint32_t>(l.target) : nullopt;
  }
  /** @brief The entries that no other rule said anything about. */
  [[nodiscard]] result<action> each_other(frame &f, const rule &r, optional<bool> child) noexcept {
    const bool items = r.kind == rule_kind::unevaluated_items;
    const auto all = items ? f.at.array() : f.at.object();
    if (!all) {
      return action{};
    }
    if (!f.started) {
      f.started = true;
      f.entry = all->begin();
      span<std::uint32_t>(marks_).subspan(f.marks).sort_unstable();
      f.hits = f.marks; // the next of these
      f.end = marks_.size();
    } else if (!child.value_or(true)) {
      return action{outcome::passed_on};
    } else {
      RELOCO_RETURN_IF_ERROR(mark(f.i - 1U));
    }
    for (; f.entry != all->end(); ++f.entry, ++f.i) {
      while (f.hits < f.end && marks_[f.hits] < f.i) {
        ++f.hits;
      }
      if (f.hits == f.end || marks_[f.hits] != f.i) {
        const action a = items ? call_item(r.a, *f.entry, f.i) : call_member(r.a, f.entry);
        ++f.entry;
        ++f.i;
        return a;
      }
    }
    return action{};
  }

  const program &p_;
  json_schema_limits limits_;
  allocator_ref alloc_;
  std::size_t steps_{0};
  vector<frame> frames_;
  vector<std::uint32_t> marks_; // entries that a rule said something about, of the frames that are open
};

} // namespace detail::schema

/** @brief A schema that is ready to check documents, from any number of threads. */
class json_schema {
public:
  /**
   * @brief Reads @p schema; @p others are what it refers to. Nothing of them is kept. Fails with `bad_message` if a
   * keyword is not as it has to be or `pattern` is not understood, `capacity_exceeded` for a pattern that is too long,
   * and `not_found` for a reference to something that is not there; then @p where is the schema that has it.
   */
  [[nodiscard]] static result<json_schema> compile(const json &schema, span<const json_schema_document> others = {},
                                                   allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator(),
                                                   optional<string &> where = nullopt) noexcept {
    result<json_schema> out(json_schema{alloc});
    detail::schema::builder b(out->program_, alloc);
    RELOCO_RETURN_IF_ERROR(b.add(string_view(), schema));
    for (const json_schema_document &d : others) {
      RELOCO_RETURN_IF_ERROR(b.add(d.uri, *d.schema));
    }
    RELOCO_RETURN_IF_ERROR(b.finish(where));
    return out;
  }

  /** @brief Whether @p document is as the schema has it. Fails with `capacity_exceeded` if that is too much work, or
   * with the error of the allocator. */
  [[nodiscard]] result<bool> accepts(const json &document, allocator_ref alloc = default_allocator(),
                                     const json_schema_limits &limits = {}) const noexcept {
    return detail::schema::runner(program_, limits, alloc).run(document, nullopt);
  }
  /** @brief The same, with what is wrong and where: the first that was found. */
  [[nodiscard]] result<json_schema_verdict> check(const json &document,
                                                  allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator(),
                                                  const json_schema_limits &limits = {}) const noexcept {
    json_schema_verdict v{false, string(alloc), string(alloc)};
    RELOCO_ASSIGN_OR_RETURN(v.valid, detail::schema::runner(program_, limits, alloc).run(document, v));
    return v;
  }

private:
  explicit json_schema(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : program_(alloc) {}
  detail::schema::program program_;
};

} // namespace reloco
