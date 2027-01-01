// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cddl.hpp
 * @brief Whether CBOR is as it should be: CDDL, the notation in which the IETF's documents describe it (RFC 8610).
 *
 * @code
 * auto spec = reloco::cddl::compile(R"(
 *   reading = {
 *     name: tstr .size (1..20),
 *     celsius: -50..150,
 *     ? tags: [+ tstr],
 *   }
 * )", {}, alloc);                                             // once; result<cddl>
 *
 * auto verdict = spec->check(bytes, alloc);                   // result<cddl_verdict>
 * if (verdict && !verdict->valid) log(verdict->offset, verdict->line); // of the CBOR, and of the specification
 * if (auto good = spec->accepts(bytes); good && *good) ...    // the answer alone
 * @endcode
 *
 * - All of RFC 8610 with its prelude, the grammar of RFC 9682, and of RFC 9165 `.plus` for integers, `.cat`, `.det` and
 *   `.feature`, which allows everything that its target does.
 * - `.regexp` takes the expressions of `regex.hpp` with `utf8`. What that does not have, `.abnf`, and control
 *   operators that are not known are errors of `compile`, never ignored.
 * - Choices and repetitions work as the RFC has it: the first choice that fits is taken, and a repetition takes all it
 *   can get. `[* int, int]` fits nothing. Entries of a map are tried in the order in which the map has them.
 * - In an array, a name such as `x:` is for the reader alone.
 * - A specification is trusted, CBOR is not: no recursion, and `capacity_exceeded` after `max_steps`, or if rules are
 *   nested deeper than `max_depth`, as those are that begin with themselves.
 * - No floating point is needed.
 */

#include "array.hpp"
#include "cbor.hpp"
#include "data_event.hpp"
#include "default_allocator.hpp"
#include "detail/exact_double.hpp"
#include "detail/json_number.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "regex.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "text_map.hpp"
#include "typed_index.hpp"
#include "utf.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace reloco {

/** @brief How much work CBOR may make. */
struct cddl_limits {
  std::size_t max_steps{std::size_t{1} << 24U}; ///< Looking at one item for one part of a rule is about one.
  std::size_t max_depth{4096};                  ///< Of rules within rules.
};

/** @brief What was found out about some CBOR. */
struct cddl_verdict {
  bool valid{false};
  std::size_t offset{0}; ///< If not: where the item begins that does not fit, of those the last.
  std::size_t line{0};   ///< And the line of the specification that it does not fit, from 1; 0: of none.
};

namespace detail::cddl {

using node_id = typed_index<struct node_tag>;
using rule_id = typed_index<struct rule_tag>;
using place_id = typed_index<struct place_tag>;
using instance_id = typed_index<struct instance_tag>;

/** @brief In place of the most times that something may be there: any number. */
inline constexpr std::uint32_t any_number = std::numeric_limits<std::uint32_t>::max();

/** @brief The names that are always there (RFC 8610, appendix D). */
inline constexpr string_view prelude = R"(any = #
uint = #0
nint = #1
int = uint / nint
bstr = #2
bytes = bstr
tstr = #3
text = tstr
tdate = #6.0(tstr)
time = #6.1(number)
number = int / float
biguint = #6.2(bstr)
bignint = #6.3(bstr)
bigint = biguint / bignint
integer = int / bigint
unsigned = uint / biguint
decfrac = #6.4([e10: int, m: integer])
bigfloat = #6.5([e2: int, m: integer])
eb64url = #6.21(any)
eb64legacy = #6.22(any)
eb16 = #6.23(any)
encoded-cbor = #6.24(bstr)
uri = #6.32(tstr)
b64url = #6.33(tstr)
b64legacy = #6.34(tstr)
regexp = #6.35(tstr)
mime-message = #6.36(tstr)
cbor-any = #6.55799(any)
float16 = #7.25
float32 = #7.26
float64 = #7.27
float16-32 = float16 / float32
float32-64 = float32 / float64
float = float16-32 / float64
false = #7.20
true = #7.21
bool = false / true
nil = #7.22
null = nil
undefined = #7.23
)";

/** @brief What a node is. `a`, `b` and `c` are others. */
enum class kind : std::uint8_t {
  // Types: what one item is.
  never,
  any,
  major,       ///< `value`: the major type; with the additional information `from` if `flag`.
  integer,     ///< `value`, or -1 - `value` if `flag`.
  floating,    ///< `value`: the bits.
  bytes,       ///< `size` bytes from `from` on.
  text,        ///< The same.
  range,       ///< `a` to `b`, without `b` if `flag`.
  tagged,      ///< A tag: number `value` if `flag`, or of type `a`, or any. `c`: what is tagged.
  simple,      ///< Major type 7 with a number of type `a`.
  array,       ///< `a`: a group.
  map,         ///< `a`: a group.
  either,      ///< `size` links from `from` on.
  control,     ///< `a`: the target; `b`: the controller; `from`: for `.regexp` a pattern. `value`: a `control`.
  enumeration, ///< While compiling. `a`: a group.
  call,        ///< While compiling. `from`: an instance of a rule.
  unwrap,      ///< While compiling. `a`: a call.
  // Groups: what some items are that follow one another.
  sequence, ///< `size` links from `from` on.
  choice,   ///< The same.
  entry,    ///< `a`: the type of the key, if there is one; `b`: that of the value. `flag`: a cut. And how often.
  repeat,   ///< `a`: a group. And how often.
};
enum class control : std::uint8_t {
  size,
  bits,
  regexp,
  cbor,
  cborseq,
  both, ///< `.and`, `.within`
  lt,
  le,
  gt,
  ge,
  eq,
  ne, ///< And `.default`.
  plus,
  cat,
  det,
  feature,
};
/** @brief How often something may be there. */
struct times {
  std::uint32_t least{1};
  std::uint32_t most{1}; // or `any_number`
};
struct node {
  kind what{kind::never};
  bool flag{false};
  node_id a{};
  node_id b{};
  node_id c{};
  std::uint32_t from{0};
  std::uint32_t size{0};
  std::uint32_t line{0}; // 0: of the prelude
  std::uint64_t value{0};

  /** @brief Of an entry or a repetition; they have it in `from` and `size`. */
  [[nodiscard]] constexpr times often() const noexcept { return {from, size}; }
  [[nodiscard]] static constexpr node number(kind what, bool flag, std::uint64_t value) noexcept {
    node n{what, flag};
    n.value = value;
    return n;
  }
  [[nodiscard]] static constexpr node part(kind what, std::uint32_t from, std::uint32_t size) noexcept {
    node n{what};
    n.from = from;
    n.size = size;
    return n;
  }
};
using pattern = regex<512, 16>;

/** @brief A specification that was compiled. */
struct RELOCO_OWNER program {
  explicit program(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : nodes(alloc), links(alloc), strings(alloc), patterns(alloc) {}
  index_vector<node_id, node> nodes;
  vector<node_id> links;
  vector<std::byte> strings;
  vector<pattern> patterns;
  node_id root{};
  std::uint32_t line{0}; // of the rule that it is

  [[nodiscard]] span<const std::byte> bytes_of(const node &n) const noexcept RELOCO_LIFETIMEBOUND {
    return span<const std::byte>(strings).subspan(n.from, n.size);
  }
};

[[nodiscard]] inline string_view text_of(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept {
  data_event e;
  e.raw = bytes;
  return e.text();
}
/** @brief An integer or the bits of a `double` to compare; nothing for what is no number, or infinite. */
[[nodiscard]] constexpr optional<json_number> number_of(bool floating, bool negative, std::uint64_t value) noexcept {
  if (!floating) {
    if (negative && value == std::numeric_limits<std::uint64_t>::max()) { // -2^64
      return json_number::of(true, 1, 64);
    }
    return json_number::of(negative, negative ? value + 1U : value, 0);
  }
  const auto biased = static_cast<int>(value >> 52U & 0x7FFU);
  if (biased == 0x7FF) {
    return nullopt;
  }
  const std::uint64_t fraction = value & ((std::uint64_t{1} << 52U) - 1U);
  return json_number::of(value >> 63U != 0, biased == 0 ? fraction : fraction | std::uint64_t{1} << 52U,
                         (biased == 0 ? 1 : biased) - 1075);
}

/** @brief Reads a specification. What is open is in a list, so nothing recurses. */
class builder {
  /** @brief A rule as it was written: one place for each `=`, `/=` and `//=` with its name. */
  struct rule {
    place_id first_place{};
    place_id last_place{};
    std::uint32_t parameters{0}; // how many
    bool types{false};           // with `/=`
    bool groups{false};          // with `//=`
    bool defined{false};         // with `=`
  };
  struct place {
    std::uint32_t begin; // the parameters or the assignment
    std::uint32_t line;
    place_id next{};
    bool of_prelude{false};
  };
  /** @brief A rule with its arguments. */
  struct instance {
    rule_id rule{}; // none: one that nobody defined, which fits nothing
    std::uint32_t arguments{0};
    node_id root{};
  };
  /** @brief What is being read; each has its own steps. */
  enum class state : std::uint8_t {
    type,
    type_next,
    one,
    one_operator,
    one_second,
    operand,
    operand_close,
    operand_argument,
    operand_number,
    operand_tagged,
    group,
    group_next,
    entry,
    entry_first,
    entry_value,
    entry_group,
  };
  struct frame {
    state at;
    char close{'\0'};
    bool flag{false};
    kind what{kind::never};
    node_id a{};
    rule_id rule{};
    times often{};
    std::uint32_t base{0};   // where its part of `pending_` begins
    std::uint32_t middle{0}; // and where that of the last choice does
    std::uint32_t line{0};
    std::uint64_t value{0};
  };
  struct target {
    node_id id;
    bool group;
  };

public:
  builder(string_view text RELOCO_LIFETIMEBOUND, program &out RELOCO_LIFETIMEBOUND,
          allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : own_(text), text_(text), out_(out), rules_(alloc), places_(alloc), names_(alloc), prelude_names_(alloc),
        instances_(alloc), arguments_(alloc), frames_(alloc), pending_(alloc), parameters_(alloc), folds_(alloc) {}

  /** @brief Reads all of it. `root`: the rule to check with, or none for the first one. */
  [[nodiscard]] result<void> run(string_view root, optional<std::size_t &> line) noexcept {
    const auto r = read_all(root);
    if (!r && line) {
      *line = in_prelude_ ? 0 : line_;
    }
    return r;
  }

private:
  static constexpr std::size_t most_nodes = std::size_t{1} << 20U;
  static constexpr std::size_t most_instances = std::size_t{1} << 13U;

  [[nodiscard]] result<void> read_all(string_view root) noexcept {
    if (own_.size() >= place_id::max) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    RELOCO_RETURN_IF_ERROR(scan(false));
    const index_range<rule_id> own = rules_.ids();
    enter(true);
    RELOCO_RETURN_IF_ERROR(scan(true));
    enter(false);
    rule_id start(0);
    if (!root.empty()) {
      const auto known = names_.find(root);
      if (!known) {
        return reloco::unexpected(error::not_found);
      }
      start = *known;
    }
    if (own.size() == 0 || rules_[start].parameters != 0) {
      return reloco::unexpected(error::bad_message);
    }
    // All that take no arguments, so that an error is found wherever it is.
    RELOCO_ASSIGN_OR_RETURN(const instance_id first, instantiate(start, pending_.size()));
    for (const rule_id r : own) {
      if (rules_[r].parameters == 0) {
        RELOCO_RETURN_IF_ERROR(instantiate(r, pending_.size()));
      }
    }
    for (std::uint32_t i = 0; i < instances_.size(); ++i) { // more are added meanwhile
      RELOCO_RETURN_IF_ERROR(read_instance(instance_id(i)));
    }
    return link(first);
  }

  // ---- characters ----

  void enter(bool of_prelude) noexcept {
    in_prelude_ = of_prelude;
    text_ = of_prelude ? prelude : own_;
    at_ = 0;
    line_ = 1;
    counted_ = 0;
  }
  [[nodiscard]] char peek(std::size_t ahead = 0) const noexcept {
    return ahead < text_.size() - at_ ? text_[at_ + ahead] : '\0';
  }
  /** @brief Goes on to @p to, and counts the lines. */
  void go(std::size_t to) noexcept {
    at_ = to;
    for (; counted_ < to; ++counted_) {
      line_ += text_[counted_] == '\n' ? 1U : 0U;
    }
  }
  /** @brief A place in the text, to come back to. */
  struct position {
    std::size_t at;
    std::size_t line;
    std::size_t counted;
  };
  [[nodiscard]] position position_now() const noexcept { return {at_, line_, counted_}; }
  void go_back(const position &p) noexcept {
    at_ = p.at;
    line_ = p.line;
    counted_ = p.counted;
  }
  void skip_space() noexcept {
    std::size_t p = at_;
    while (p < text_.size()) {
      const char c = text_[p];
      if (c == ';') {
        while (p < text_.size() && text_[p] != '\n') {
          ++p;
        }
      } else if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
        ++p;
      } else {
        break;
      }
    }
    go(p);
  }
  [[nodiscard]] bool take(string_view what) noexcept {
    if (text_.substr(at_, what.size()) != what) {
      return false;
    }
    at_ += what.size();
    return true;
  }
  [[nodiscard]] static constexpr bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }
  [[nodiscard]] static constexpr bool begins_name(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '@' || c == '_' || c == '$';
  }
  [[nodiscard]] static constexpr optional<unsigned> digit_of(char c) noexcept {
    if (is_digit(c)) {
      return static_cast<unsigned>(c - '0');
    }
    const char low = static_cast<char>(c | 0x20);
    return low >= 'a' && low <= 'f' ? optional<unsigned>(static_cast<unsigned>(low - 'a') + 10U) : nullopt;
  }
  /** @brief The name that begins here; empty if none does. */
  [[nodiscard]] string_view take_name() noexcept {
    const std::size_t begin = at_;
    std::size_t p = at_;
    if (p >= text_.size() || !begins_name(text_[p])) {
      return {};
    }
    for (std::size_t q = ++p; q < text_.size(); ++q) {
      if (begins_name(text_[q]) || is_digit(text_[q])) {
        p = q + 1U;
      } else if (text_[q] != '-' && text_[q] != '.') {
        break;
      }
    }
    at_ = p;
    return text_.substr(begin, p - begin);
  }

  // ---- rules ----

  /** @brief Goes behind a string that begins here, if one does. */
  [[nodiscard]] bool skip_string() noexcept {
    const char quote = peek();
    if (quote != '"' && quote != '\'') {
      return false;
    }
    std::size_t p = at_ + 1U;
    while (p < text_.size() && text_[p] != quote) {
      p += text_[p] == '\\' ? 2U : 1U;
    }
    go(p < text_.size() ? p + 1U : text_.size());
    return true;
  }
  /** @brief Finds all rules: a name, maybe with parameters, and an assignment. */
  [[nodiscard]] result<void> scan(bool of_prelude) noexcept {
    skip_space();
    bool begun = false;
    while (at_ < text_.size()) {
      const string_view name = take_name();
      if (!name.empty()) {
        go(at_);
        const position behind = position_now();
        std::uint32_t parameters = 0;
        bool named = true; // as a rule is
        if (peek() == '<') {
          do {
            ++at_;
            skip_space();
            if (take_name().empty()) {
              break;
            }
            ++parameters;
            skip_space();
          } while (peek() == ',');
          if (!take(">")) {
            named = false;
          }
        }
        skip_space();
        const bool group = named && take("//=");
        const bool type = named && !group && take("/=");
        const bool is = named && !group && !type && peek() == '=' && peek(1) != '>';
        if (group || type || is) {
          begun = true;
          const std::size_t after = at_ + (is ? 1U : 0U);
          RELOCO_RETURN_IF_ERROR(add_rule(name, behind, parameters, type, group, of_prelude));
          go(after);
        } else {
          go_back(behind);
        }
      } else if (!skip_string()) {
        go(at_ + 1U);
      }
      if (!begun) { // something before the first rule
        return reloco::unexpected(error::bad_message);
      }
      skip_space();
    }
    return {};
  }
  [[nodiscard]] result<void> add_rule(string_view name, const position &begin, std::uint32_t parameters, bool type,
                                      bool group, bool of_prelude) noexcept {
    const auto known = of_prelude ? prelude_names_.find(name) : names_.find(name);
    const rule_id i = known ? *known : rules_.next_id();
    if (!known) {
      RELOCO_RETURN_IF_ERROR(of_prelude ? prelude_names_.try_insert(name, i) : names_.try_insert(name, i));
      RELOCO_RETURN_IF_ERROR(rules_.try_push_back(rule{}));
    }
    const place_id here = places_.next_id();
    RELOCO_RETURN_IF_ERROR(places_.try_push_back(
        place{static_cast<std::uint32_t>(begin.at), static_cast<std::uint32_t>(begin.line), {}, of_prelude}));
    rule r = rules_[i];
    const bool plain = !type && !group;
    if ((plain && r.defined) || (r.first_place && r.parameters != parameters)) {
      return reloco::unexpected(error::already_exists);
    }
    r.parameters = parameters;
    r.types = r.types || type;
    r.groups = r.groups || group;
    r.defined = r.defined || plain;
    if (r.types && r.groups) {
      return reloco::unexpected(error::bad_message);
    }
    if (!r.first_place) {
      r.first_place = here;
    } else {
      places_[r.last_place].next = here;
    }
    r.last_place = here;
    rules_[i] = r;
    return {};
  }

  /** @brief Whether two arguments are the same for sure. */
  [[nodiscard]] bool same(node_id x, node_id y) const noexcept {
    if (x == y) {
      return true;
    }
    const node &a = out_.nodes[x];
    const node &b = out_.nodes[y];
    if (a.what != b.what || a.flag != b.flag || a.value != b.value) {
      return false;
    }
    return a.what == kind::integer || a.what == kind::floating || (a.what == kind::call && a.from == b.from) ||
           ((a.what == kind::text || a.what == kind::bytes) && text_of(out_.bytes_of(a)) == text_of(out_.bytes_of(b)));
  }
  /** @brief The instance of a rule for the arguments that are pending from @p from on. It is there already or is read
   * later. */
  [[nodiscard]] result<instance_id> instantiate(rule_id r, std::size_t from) noexcept {
    const std::size_t count = pending_.size() - from;
    for (const instance_id i : instances_.ids()) {
      const instance &old = instances_[i];
      if (old.rule != r) {
        continue;
      }
      std::size_t n = 0;
      while (n < count && same(arguments_[old.arguments + n], pending_[from + n])) {
        ++n;
      }
      if (n == count) {
        return i;
      }
    }
    if (instances_.size() >= most_instances) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const auto first = static_cast<std::uint32_t>(arguments_.size());
    RELOCO_RETURN_IF_ERROR(arguments_.try_append(span<const node_id>(pending_).subspan(from)));
    return instances_.try_push_back(instance{r, first, {}});
  }
  /** @brief Reads what stands behind each assignment of a rule. */
  [[nodiscard]] result<void> read_instance(instance_id i) noexcept {
    const instance self = instances_[i];
    if (!self.rule) {
      RELOCO_ASSIGN_OR_RETURN(const node_id nothing, add(node{kind::never}));
      RELOCO_ASSIGN_OR_RETURN(instances_[i].root, add_entry({}, nothing, times{}, false));
      return {};
    }
    const rule r = rules_[self.rule];
    instance_ = self;
    pending_.clear();
    for (place_id p = r.first_place; p; p = places_[p].next) {
      const place here = places_[p];
      enter(here.of_prelude);
      go_back(position{here.begin, here.line, here.begin});
      RELOCO_RETURN_IF_ERROR(read_parameters());
      skip_space();
      (void)(take("//=") || take("/=") || take("="));
      RELOCO_ASSIGN_OR_RETURN(const node_id body, parse(r.types ? state::type : state::entry));
      RELOCO_RETURN_IF_ERROR(pending_.try_push_back(body));
      skip_space();
      // What comes next has to be another rule; `scan` looked at where those begin.
      if (at_ < text_.size()) {
        const std::size_t end = at_;
        if (take_name().empty() || !is_rule(end)) {
          return reloco::unexpected(error::bad_message);
        }
      }
    }
    if (r.types) {
      RELOCO_ASSIGN_OR_RETURN(const node_id all, add_list(kind::either, 0, 0));
      RELOCO_ASSIGN_OR_RETURN(instances_[i].root, add_entry({}, all, times{}, false));
    } else {
      RELOCO_ASSIGN_OR_RETURN(instances_[i].root, add_list(kind::choice, 0, 0));
    }
    return {};
  }
  /** @brief Whether a rule begins at @p begin, where a name ends here. */
  [[nodiscard]] bool is_rule(std::size_t begin) noexcept {
    const auto behind = static_cast<std::uint32_t>(at_);
    const auto name = text_.substr(begin, behind - begin);
    const auto r = in_prelude_ ? prelude_names_.find(name) : names_.find(name);
    for (place_id p = r ? rules_[*r].first_place : place_id(); p; p = places_[p].next) {
      if (places_[p].begin == behind) {
        return true;
      }
    }
    return false;
  }
  [[nodiscard]] result<void> read_parameters() noexcept {
    parameters_.clear();
    if (!take("<")) {
      return {};
    }
    do {
      skip_space();
      const string_view name = take_name();
      RELOCO_RETURN_IF_ERROR(parameters_.try_push_back(name));
      skip_space();
    } while (take(","));
    return take(">") ? result<void>() : reloco::unexpected(error::bad_message);
  }

  // ---- nodes ----

  [[nodiscard]] result<node_id> add(node n) noexcept {
    if (out_.nodes.size() >= most_nodes) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    n.line = in_prelude_ ? 0U : n.line != 0 ? n.line : static_cast<std::uint32_t>(line_);
    return out_.nodes.try_push_back(n);
  }
  [[nodiscard]] result<node_id> add_entry(node_id key, node_id value, times t, bool cut) noexcept {
    node n{kind::entry, cut, key, value};
    n.from = t.least;
    n.size = t.most;
    return add(n);
  }
  /** @brief All that is pending from @p from on as one node, which is that itself if there is one. */
  [[nodiscard]] result<node_id> add_list(kind what, std::uint32_t from, std::uint32_t line) noexcept {
    const std::size_t count = pending_.size() - from;
    if (count == 1) {
      const node_id one = pending_[from];
      pending_.truncate(from);
      return one;
    }
    const auto first = static_cast<std::uint32_t>(out_.links.size());
    RELOCO_RETURN_IF_ERROR(out_.links.try_append(span<const node_id>(pending_).subspan(from)));
    pending_.truncate(from);
    node n = node::part(what, first, static_cast<std::uint32_t>(count));
    n.line = line;
    return add(n);
  }

  // ---- values ----

  /** @brief An unsigned number: decimal, `0x` or `0b`. */
  [[nodiscard]] result<std::uint64_t> take_uint() noexcept {
    unsigned base = 10;
    if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'b')) {
      base = peek(1) == 'x' ? 16U : 2U;
      at_ += 2U;
    }
    std::uint64_t v = 0;
    const std::size_t begin = at_;
    for (auto d = digit_of(peek()); d && *d < base; d = digit_of(peek())) {
      if (v > (std::numeric_limits<std::uint64_t>::max() - *d) / base) {
        return reloco::unexpected(error::out_of_range);
      }
      v = v * base + *d;
      ++at_;
    }
    return at_ != begin ? result<std::uint64_t>(v) : reloco::unexpected(error::bad_message);
  }
  /** @brief Digits behind a point, into what `take_uint` gave: how many. */
  [[nodiscard]] result<int> take_fraction(std::uint64_t &v, unsigned base) noexcept {
    int count = 0;
    for (auto d = digit_of(peek()); d && *d < base; d = digit_of(peek())) {
      if (v > (std::numeric_limits<std::uint64_t>::max() - *d) / base) {
        return reloco::unexpected(error::out_of_range); // more digits than are kept
      }
      v = v * base + *d;
      ++at_;
      ++count;
    }
    return count;
  }
  [[nodiscard]] result<int> take_exponent() noexcept {
    const bool negative = peek() == '-';
    if (negative || peek() == '+') {
      ++at_;
    }
    int v = 0;
    const std::size_t begin = at_;
    for (; is_digit(peek()); ++at_) {
      v = v < 100'000 ? v * 10 + (peek() - '0') : v;
    }
    return at_ != begin ? result<int>(negative ? -v : v) : reloco::unexpected(error::bad_message);
  }
  [[nodiscard]] result<node_id> read_number() noexcept {
    const bool negative = take("-");
    const bool hex = peek() == '0' && peek(1) == 'x';
    if (!is_digit(peek())) {
      return reloco::unexpected(error::bad_message);
    }
    RELOCO_ASSIGN_OR_RETURN(std::uint64_t v, take_uint());
    int tens = 0;
    int twos = 0;
    bool floating = false;
    const auto next = digit_of(peek(1));
    if (peek() == '.' && next && (hex || *next < 10U)) {
      floating = true;
      ++at_;
      RELOCO_ASSIGN_OR_RETURN(const int behind, take_fraction(v, hex ? 16U : 10U));
      (hex ? twos : tens) = hex ? -4 * behind : -behind;
    }
    if (peek() == (hex ? 'p' : 'e') &&
        (is_digit(peek(1)) || ((peek(1) == '-' || peek(1) == '+') && is_digit(peek(2))))) {
      floating = true;
      ++at_;
      RELOCO_ASSIGN_OR_RETURN(const int exponent, take_exponent());
      (hex ? twos : tens) += exponent;
    } else if (hex && floating) {
      return reloco::unexpected(error::bad_message); // a hexadecimal one with a point needs it
    }
    if (floating) {
      const auto bits = exact_double_bits(v, tens, twos);
      if (!bits) {
        return reloco::unexpected(error::out_of_range);
      }
      return add(node::number(kind::floating, false, *bits | std::uint64_t{negative ? 1U : 0U} << 63U));
    }
    return add(node::number(kind::integer, negative && v != 0, negative && v != 0 ? v - 1U : v));
  }
  [[nodiscard]] result<void> put(char32_t c) noexcept {
    const utf8_encoded e = encode_utf8(c);
    for (const char unit : e.view()) {
      RELOCO_RETURN_IF_ERROR(out_.strings.try_push_back(static_cast<std::byte>(unit)));
    }
    return {};
  }
  [[nodiscard]] result<std::uint32_t> take_hex(std::size_t digits) noexcept {
    std::uint32_t v = 0;
    for (; digits != 0; --digits) {
      const auto d = digit_of(peek());
      if (!d) {
        return reloco::unexpected(error::bad_message);
      }
      v = v << 4U | *d;
      ++at_;
    }
    return v;
  }
  /** @brief What stands behind a backslash. */
  [[nodiscard]] result<char32_t> take_escape() noexcept {
    const char c = peek();
    ++at_;
    switch (c) {
    case '"':
    case '\'':
    case '\\':
    case '/':
      return static_cast<char32_t>(c);
    case 'b':
      return U'\b';
    case 'f':
      return U'\f';
    case 'n':
      return U'\n';
    case 'r':
      return U'\r';
    case 't':
      return U'\t';
    case 'u':
      break;
    default:
      return reloco::unexpected(error::bad_message);
    }
    std::uint32_t v = 0;
    if (take("{")) {
      std::size_t digits = 0;
      for (; digit_of(peek()) && v < 0x110000U; ++digits) {
        RELOCO_ASSIGN_OR_RETURN(const std::uint32_t d, take_hex(1));
        v = v << 4U | d;
      }
      if (digits == 0 || !take("}")) {
        return reloco::unexpected(error::bad_message);
      }
    } else {
      RELOCO_ASSIGN_OR_RETURN(v, take_hex(4));
      if (v >= 0xD800U && v < 0xDC00U && take("\\u")) { // the first half of a pair
        RELOCO_ASSIGN_OR_RETURN(const std::uint32_t low, take_hex(4));
        if (low < 0xDC00U || low > 0xDFFFU) {
          return reloco::unexpected(error::bad_message);
        }
        v = 0x10000U + ((v - 0xD800U) << 10U) + (low - 0xDC00U);
      }
    }
    if (v > 0x10FFFFU || (v >= 0xD800U && v < 0xE000U)) {
      return reloco::unexpected(error::bad_message);
    }
    return static_cast<char32_t>(v);
  }
  /** @brief A string in quotes, as `"text"`, `'bytes'`, `h'00ff'` or `b64'AP8='`. */
  [[nodiscard]] result<node_id> read_string() noexcept {
    const bool hex = take("h");
    const bool base64 = !hex && take("b64");
    const char quote = peek();
    ++at_;
    const auto first = static_cast<std::uint32_t>(out_.strings.size());
    std::uint32_t bits = 0;
    unsigned have = 0;
    bool padded = false;
    for (;; go(at_)) {
      if (at_ >= text_.size()) {
        return reloco::unexpected(error::bad_message);
      }
      const char c = text_[at_++];
      if (c == quote) {
        break;
      }
      if (hex || base64) {
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
          continue;
        }
        padded = padded || (base64 && c == '=');
        const auto d = hex ? digit_of(c) : of_base64(c);
        if (padded && c == '=') {
          continue;
        }
        if (!d || padded) {
          return reloco::unexpected(error::bad_message);
        }
        const unsigned each = hex ? 4U : 6U;
        bits = (bits << each | *d) & 0xFFFFU;
        have += each;
        if (have >= 8U) {
          have -= 8U;
          RELOCO_RETURN_IF_ERROR(out_.strings.try_push_back(static_cast<std::byte>(bits >> have & 0xFFU)));
        }
      } else if (c == '\\') {
        RELOCO_ASSIGN_OR_RETURN(const char32_t u, take_escape());
        RELOCO_RETURN_IF_ERROR(put(u));
      } else if (c == '\r' && peek() == '\n') {
        continue; // a line ends in one way
      } else if (static_cast<unsigned char>(c) < 0x20U && (quote == '"' || (c != '\n' && c != '\t'))) {
        return reloco::unexpected(error::bad_message);
      } else {
        RELOCO_RETURN_IF_ERROR(out_.strings.try_push_back(static_cast<std::byte>(c)));
      }
    }
    if ((hex && have != 0) || have == 6U || (bits & ((1U << have) - 1U)) != 0) {
      return reloco::unexpected(error::bad_message); // half a byte, or bits that belong to none
    }
    const auto size = static_cast<std::uint32_t>(out_.strings.size()) - first;
    const node n = node::part(quote == '"' ? kind::text : kind::bytes, first, size);
    if (!hex && !base64 && !text_of(out_.bytes_of(n)).is_valid_utf8()) {
      return reloco::unexpected(error::bad_message);
    }
    return add(n);
  }
  [[nodiscard]] static constexpr optional<unsigned> of_base64(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
      return static_cast<unsigned>(c - 'A');
    }
    if (c >= 'a' && c <= 'z') {
      return static_cast<unsigned>(c - 'a') + 26U;
    }
    if (is_digit(c)) {
      return static_cast<unsigned>(c - '0') + 52U;
    }
    return c == '+' || c == '-' ? optional<unsigned>(62U) : c == '/' || c == '_' ? optional<unsigned>(63U) : nullopt;
  }
  [[nodiscard]] bool at_string() const noexcept {
    return peek() == '"' || peek() == '\'' || (peek() == 'h' && peek(1) == '\'') ||
           (peek() == 'b' && peek(1) == '6' && peek(2) == '4' && peek(3) == '\'');
  }

  // ---- expressions ----

  /** @brief Reads one type or entry, and gives its node. */
  [[nodiscard]] result<node_id> parse(state first) noexcept {
    frames_.clear();
    RELOCO_RETURN_IF_ERROR(open(first));
    optional<node_id> done;
    while (!frames_.empty()) {
      const std::size_t self = frames_.size() - 1U;
      frame f = frames_[self];
      skip_space();
      f.line = f.line != 0 ? f.line : static_cast<std::uint32_t>(line_);
      RELOCO_ASSIGN_OR_RETURN(const optional<node_id> now, step(f, done.value_or(node_id())));
      if (now) {
        frames_.pop_back();
      } else {
        frames_[self] = f; // the one that it opened is behind it
      }
      done = now;
    }
    return *done;
  }
  [[nodiscard]] result<void> open(state at, char close = '\0') noexcept {
    frame f{at};
    f.close = close;
    f.base = static_cast<std::uint32_t>(pending_.size());
    f.middle = f.base;
    return frames_.try_push_back(f);
  }
  using step_result = result<optional<node_id>>;
  /** @brief Opens @p what; the frame goes on with @p next when that is read. */
  [[nodiscard]] step_result wait(frame &f, state next, state what, char close = '\0') noexcept {
    f.at = next;
    RELOCO_RETURN_IF_ERROR(open(what, close));
    return optional<node_id>();
  }
  [[nodiscard]] static step_result give(result<node_id> r) noexcept {
    if (!r) {
      return reloco::unexpected(r.error());
    }
    return optional<node_id>(*r);
  }
  /** @brief One step of what is open; @p child is what was read for it. Gives a node once it is complete. */
  [[nodiscard]] step_result step(frame &f, node_id child) noexcept {
    switch (f.at) {
    case state::type:
      return wait(f, state::type_next, state::one);
    case state::type_next:
      RELOCO_RETURN_IF_ERROR(pending_.try_push_back(child));
      if (peek() == '/' && peek(1) != '/') {
        ++at_;
        return wait(f, state::type_next, state::one);
      }
      return give(add_list(kind::either, f.base, f.line));
    case state::one:
      return wait(f, state::one_operator, state::operand);
    case state::one_operator:
      f.a = child;
      return read_operator(f);
    case state::one_second:
      return give(add_operation(f, child));
    case state::operand:
      return read_operand(f);
    case state::operand_close:
      if (!take(string_view(&f.close, 1))) {
        return reloco::unexpected(error::bad_message);
      }
      if (f.what == kind::never) {
        return optional<node_id>(child);
      }
      return give(add_around(f, child));
    case state::operand_argument:
      return read_argument(f, child);
    case state::operand_number:
      f.a = child;
      if (!take(">")) {
        return reloco::unexpected(error::bad_message);
      }
      return f.what == kind::simple ? give(add(node{kind::simple, false, f.a})) : read_tagged(f);
    case state::operand_tagged:
      if (!take(")")) {
        return reloco::unexpected(error::bad_message);
      }
      return give(add_tagged(f, child));
    case state::group:
    case state::group_next:
      return read_group(f, child);
    case state::entry:
      return read_entry(f);
    case state::entry_first:
      return read_key(f, child);
    case state::entry_value:
      return give(add_entry(f.a, child, f.often, f.flag));
    case state::entry_group:
      if (!take(")")) {
        return reloco::unexpected(error::bad_message);
      }
      if (f.often.least == 1 && f.often.most == 1) {
        return optional<node_id>(child);
      }
      return give(add_repeat(child, f.often));
    }
    return reloco::unexpected(error::bad_message);
  }
  [[nodiscard]] result<node_id> add_around(const frame &f, node_id inner) noexcept {
    node n{f.what, false, inner};
    n.line = f.line;
    return add(n);
  }
  [[nodiscard]] result<node_id> add_tagged(const frame &f, node_id inner) noexcept {
    node n = node::number(kind::tagged, f.flag, f.value);
    n.a = f.a;
    n.c = inner;
    n.line = f.line;
    return add(n);
  }
  [[nodiscard]] result<node_id> add_repeat(node_id group, times t) noexcept {
    node n = node::part(kind::repeat, t.least, t.most);
    n.a = group;
    return add(n);
  }

  [[nodiscard]] step_result read_operator(frame &f) noexcept {
    if (peek() != '.') {
      return optional<node_id>(f.a);
    }
    f.line = static_cast<std::uint32_t>(line_);
    f.flag = take("...");
    if (f.flag || take("..")) {
      f.what = kind::range;
      return wait(f, state::one_second, state::operand);
    }
    ++at_;
    const auto c = control_of(take_name());
    if (!c) {
      return reloco::unexpected(error::unsupported_operation);
    }
    f.what = kind::control;
    f.value = static_cast<std::uint64_t>(*c);
    return wait(f, state::one_second, state::operand);
  }
  [[nodiscard]] static constexpr optional<control> control_of(string_view name) noexcept {
    struct named {
      string_view name;
      control what;
    };
    constexpr array<named, 18> all{{{"size", control::size},
                                    {"bits", control::bits},
                                    {"regexp", control::regexp},
                                    {"cbor", control::cbor},
                                    {"cborseq", control::cborseq},
                                    {"and", control::both},
                                    {"within", control::both},
                                    {"lt", control::lt},
                                    {"le", control::le},
                                    {"gt", control::gt},
                                    {"ge", control::ge},
                                    {"eq", control::eq},
                                    {"ne", control::ne},
                                    {"default", control::ne},
                                    {"plus", control::plus},
                                    {"cat", control::cat},
                                    {"det", control::det},
                                    {"feature", control::feature}}};
    for (const named &n : all) {
      if (n.name == name) {
        return n.what;
      }
    }
    return nullopt;
  }
  [[nodiscard]] result<node_id> add_operation(const frame &f, node_id second) noexcept {
    node n{f.what, f.flag, f.a, second};
    n.value = f.value;
    RELOCO_ASSIGN_OR_RETURN(const node_id i, add(n));
    const auto c = static_cast<control>(f.value);
    if (f.what == kind::control && (c == control::plus || c == control::cat || c == control::det)) {
      RELOCO_RETURN_IF_ERROR(folds_.try_push_back(i));
    }
    return i;
  }

  [[nodiscard]] step_result read_operand(frame &f) noexcept {
    const char c = peek();
    if (at_string()) {
      return give(read_string());
    }
    if (is_digit(c) || c == '-') {
      return give(read_number());
    }
    if (begins_name(c)) {
      return read_reference(f);
    }
    ++at_;
    switch (c) {
    case '(':
      f.close = ')';
      return wait(f, state::operand_close, state::type);
    case '{':
    case '[':
      f.what = c == '{' ? kind::map : kind::array;
      f.close = c == '{' ? '}' : ']';
      return wait(f, state::operand_close, state::group, f.close);
    case '~':
      f.what = kind::unwrap;
      skip_space();
      return read_reference(f);
    case '&':
      f.what = kind::enumeration;
      skip_space();
      if (take("(")) {
        f.close = ')';
        return wait(f, state::operand_close, state::group, ')');
      }
      return read_reference(f);
    case '#':
      return read_head(f);
    default:
      return reloco::unexpected(error::bad_message);
    }
  }
  /** @brief A name, which may have arguments. */
  [[nodiscard]] step_result read_reference(frame &f) noexcept {
    const string_view name = take_name();
    if (name.empty()) {
      return reloco::unexpected(error::bad_message);
    }
    for (std::size_t i = 0; i < parameters_.size(); ++i) {
      if (parameters_[i] == name) {
        return finish_reference(f, arguments_[instance_.arguments + i]);
      }
    }
    auto known = in_prelude_ ? prelude_names_.find(name) : names_.find(name);
    if (!known) {
      known = prelude_names_.find(name);
    }
    if (!known && name[0] != '$') {
      return reloco::unexpected(error::not_found);
    }
    f.rule = known ? *known : rule_id();
    f.line = static_cast<std::uint32_t>(line_);
    if (take("<")) {
      return wait(f, state::operand_argument, state::one);
    }
    return call(f);
  }
  [[nodiscard]] step_result read_argument(frame &f, node_id child) noexcept {
    RELOCO_RETURN_IF_ERROR(pending_.try_push_back(child));
    if (take(",")) {
      return wait(f, state::operand_argument, state::one);
    }
    if (!take(">")) {
      return reloco::unexpected(error::bad_message);
    }
    return call(f);
  }
  [[nodiscard]] step_result call(const frame &f) noexcept {
    const std::size_t count = pending_.size() - f.base;
    if (f.rule && rules_[f.rule].parameters != count) {
      return reloco::unexpected(error::bad_message);
    }
    RELOCO_ASSIGN_OR_RETURN(const instance_id i, instantiate(f.rule, f.rule ? std::size_t{f.base} : pending_.size()));
    pending_.truncate(f.base);
    RELOCO_ASSIGN_OR_RETURN(const node_id n, add(node::part(kind::call, i.value(), 0)));
    return finish_reference(f, n);
  }
  [[nodiscard]] step_result finish_reference(const frame &f, node_id n) noexcept {
    return f.what == kind::never ? step_result(optional<node_id>(n)) : give(add_around(f, n));
  }
  /** @brief What stands behind `#`. */
  [[nodiscard]] step_result read_head(frame &f) noexcept {
    if (!is_digit(peek())) {
      return give(add(node{kind::any}));
    }
    const auto major = static_cast<unsigned>(peek() - '0');
    ++at_;
    if (major > 7U) {
      return reloco::unexpected(error::bad_message);
    }
    f.what = major == 7U ? kind::simple : kind::tagged;
    const bool point = peek() == '.' && (is_digit(peek(1)) || peek(1) == '<');
    if (point) {
      ++at_;
      if (major >= 6U && take("<")) {
        return wait(f, state::operand_number, state::type);
      }
      RELOCO_ASSIGN_OR_RETURN(f.value, take_uint());
    }
    if (major == 6U) {
      f.flag = point;
      return peek() == '(' || point ? read_tagged(f) : give(add(node::number(kind::major, false, 6)));
    }
    if (point && f.value > (major == 7U ? 255U : 31U)) {
      return reloco::unexpected(error::bad_message);
    }
    node n = node::number(kind::major, point, major);
    n.from = static_cast<std::uint32_t>(f.value);
    return give(add(n));
  }
  [[nodiscard]] step_result read_tagged(frame &f) noexcept {
    if (!take("(")) { // `#6.1`, as some write it: with anything
      RELOCO_ASSIGN_OR_RETURN(const node_id any, add(node{kind::any}));
      return give(add_tagged(f, any));
    }
    return wait(f, state::operand_tagged, state::type);
  }

  /** @brief A group, to the bracket that closes it. */
  [[nodiscard]] step_result read_group(frame &f, node_id child) noexcept {
    if (f.at == state::group_next) {
      RELOCO_RETURN_IF_ERROR(pending_.try_push_back(child));
      (void)take(",");
      skip_space();
    }
    const bool over = peek() == f.close;
    if (!over && !(peek() == '/' && peek(1) == '/')) {
      if (at_ >= text_.size()) {
        return reloco::unexpected(error::bad_message);
      }
      return wait(f, state::group_next, state::entry);
    }
    RELOCO_ASSIGN_OR_RETURN(const node_id one, add_list(kind::sequence, f.middle, f.line));
    RELOCO_RETURN_IF_ERROR(pending_.try_push_back(one));
    ++f.middle;
    if (over) {
      return give(add_list(kind::choice, f.base, f.line));
    }
    at_ += 2U;
    f.at = state::group;
    return optional<node_id>();
  }
  /** @brief How often, and then a key, a type or a group. */
  [[nodiscard]] step_result read_entry(frame &f) noexcept {
    f.often = {};
    std::size_t digits = 0;
    while (is_digit(peek(digits))) {
      ++digits;
    }
    if (take("?")) {
      f.often.least = 0;
    } else if (take("+")) {
      f.often.most = any_number;
    } else if (peek(digits) == '*') {
      f.often = {0, any_number};
      if (digits != 0) {
        RELOCO_ASSIGN_OR_RETURN(f.often.least, take_count());
      }
      ++at_;
      if (is_digit(peek())) {
        RELOCO_ASSIGN_OR_RETURN(f.often.most, take_count());
      }
      if (f.often.most < f.often.least) {
        return reloco::unexpected(error::bad_message);
      }
    }
    skip_space();
    if (peek() == '(' && !is_type_in_brackets()) {
      ++at_;
      return wait(f, state::entry_group, state::group, ')');
    }
    // A bare word with a colon stands for its text.
    const position begin = position_now();
    const string_view word = at_string() ? string_view() : take_name();
    if (!word.empty()) {
      const std::size_t end = at_;
      skip_space();
      if (take(":")) {
        const auto first = static_cast<std::uint32_t>(out_.strings.size());
        for (const char c : word) {
          RELOCO_RETURN_IF_ERROR(out_.strings.try_push_back(static_cast<std::byte>(c)));
        }
        RELOCO_ASSIGN_OR_RETURN(f.a, add(node::part(kind::text, first, static_cast<std::uint32_t>(end - begin.at))));
        f.flag = true;
        return wait(f, state::entry_value, state::type);
      }
      go_back(begin);
    }
    return wait(f, state::entry_first, state::one);
  }
  [[nodiscard]] result<std::uint32_t> take_count() noexcept {
    RELOCO_ASSIGN_OR_RETURN(const std::uint64_t v, take_uint());
    return v < any_number ? result<std::uint32_t>(static_cast<std::uint32_t>(v))
                          : reloco::unexpected(error::out_of_range);
  }
  /** @brief The first type of an entry was read: it is the key, or the value begins with it. */
  [[nodiscard]] step_result read_key(frame &f, node_id child) noexcept {
    const kind k = out_.nodes[child].what;
    const bool value = k == kind::integer || k == kind::floating || k == kind::text || k == kind::bytes;
    const position here = position_now();
    const bool colon = value && take(":");
    const bool cut = colon || take("^");
    skip_space();
    if (colon || take("=>")) {
      f.a = child;
      f.flag = cut;
      return wait(f, state::entry_value, state::type);
    }
    if (cut) {
      return reloco::unexpected(error::bad_message);
    }
    go_back(here);
    if (peek() != '/' || peek(1) == '/') {
      return give(add_entry({}, child, f.often, false));
    }
    ++at_;
    f.at = state::entry_value;
    RELOCO_RETURN_IF_ERROR(open(state::type_next)); // a type of which the first choice is there
    RELOCO_RETURN_IF_ERROR(pending_.try_push_back(child));
    RELOCO_RETURN_IF_ERROR(open(state::one));
    return optional<node_id>();
  }
  /** @brief Whether the bracket here belongs to a type, and not to a group: an operator stands behind it. */
  [[nodiscard]] bool is_type_in_brackets() noexcept {
    const position begin = position_now();
    std::size_t depth = 0;
    do {
      const char c = peek();
      if (at_string() && (c == 'h' || c == 'b')) {
        go(at_ + (c == 'h' ? 1U : 3U));
      } else if (!skip_string()) {
        depth += c == '(' || c == '[' || c == '{' ? 1U : 0U;
        depth -= c == ')' || c == ']' || c == '}' ? 1U : 0U;
        go(at_ + 1U);
      }
      skip_space();
    } while (depth != 0 && at_ < text_.size());
    const char c = peek();
    const bool type = (c == '/' && peek(1) != '/') || c == '^' || c == '.' || (c == '=' && peek(1) == '>');
    go_back(begin);
    return type;
  }

  // ---- linking ----

  /** @brief What @p id stands for in the end: a type or a group. Names are followed, and `~` takes off a layer. */
  [[nodiscard]] result<target> follow(node_id id) const noexcept {
    std::size_t layers = 0;
    for (std::size_t left = out_.nodes.size() * 2U + 2U; left != 0; --left) {
      const node &n = out_.nodes[id];
      if (n.what == kind::call) {
        const node_id root = instances_[instance_id(n.from)].root;
        const node &r = out_.nodes[root];
        if (r.what == kind::entry && !r.a && once(r)) {
          id = r.b;
          continue;
        }
        if (layers != 0) {
          break;
        }
        return target{root, true};
      }
      if (n.what == kind::unwrap) {
        ++layers;
        id = n.a;
        continue;
      }
      if (layers == 0) {
        return target{id, false};
      }
      --layers;
      if (n.what == kind::tagged) {
        id = n.c;
        continue;
      }
      if ((n.what == kind::array || n.what == kind::map) && layers == 0) {
        return target{n.a, true};
      }
      break;
    }
    return reloco::unexpected(error::bad_message); // a name that stands for itself, or nothing to take off
  }
  [[nodiscard]] static bool once(const node &n) noexcept {
    const times t = n.often();
    return t.least == 1 && t.most == 1;
  }
  [[nodiscard]] result<node_id> type_of(node_id id) const noexcept {
    RELOCO_ASSIGN_OR_RETURN(const target t, follow(id));
    return t.group ? result<node_id>(reloco::unexpected(error::bad_message)) : result<node_id>(t.id);
  }
  /** @brief Makes all names into what they stand for. */
  [[nodiscard]] result<void> link(instance_id first) noexcept {
    enter(false);
    RELOCO_RETURN_IF_ERROR(fold());
    // Entries first: those that turn out to be groups are seen as such by all others then.
    for (const node_id i : out_.nodes.ids()) {
      if (out_.nodes[i].what == kind::entry) {
        line_ = out_.nodes[i].line;
        RELOCO_RETURN_IF_ERROR(link_entry(i));
      }
    }
    for (const node_id i : out_.nodes.ids()) {
      line_ = out_.nodes[i].line;
      RELOCO_RETURN_IF_ERROR(link_node(i));
    }
    for (std::size_t l = 0; l < out_.links.size(); ++l) {
      const node_id to = out_.links[l];
      const kind k = out_.nodes[to].what;
      if (k == kind::call || k == kind::unwrap) {
        RELOCO_ASSIGN_OR_RETURN(const node_id type, type_of(to));
        out_.links[l] = type;
      }
    }
    const node root = out_.nodes[instances_[first].root];
    line_ = root.line;
    if (root.what != kind::entry || root.a || !once(root)) {
      return reloco::unexpected(error::bad_message); // a group
    }
    out_.root = root.b;
    out_.line = root.line;
    return {};
  }
  [[nodiscard]] result<void> link_entry(node_id i) noexcept {
    node n = out_.nodes[i];
    RELOCO_ASSIGN_OR_RETURN(const target t, follow(n.b));
    if (t.group && n.a) {
      return reloco::unexpected(error::bad_message);
    }
    if (t.group) {
      n.what = kind::repeat;
      n.a = t.id;
    } else {
      n.b = t.id;
    }
    if (n.what == kind::entry && n.a) {
      RELOCO_ASSIGN_OR_RETURN(n.a, type_of(n.a));
    }
    out_.nodes[i] = n;
    return {};
  }
  [[nodiscard]] result<void> link_node(node_id i) noexcept {
    node n = out_.nodes[i];
    switch (n.what) {
    case kind::range: {
      RELOCO_ASSIGN_OR_RETURN(n.a, type_of(n.a));
      RELOCO_ASSIGN_OR_RETURN(n.b, type_of(n.b));
      const kind low = out_.nodes[n.a].what;
      if (low != out_.nodes[n.b].what || (low != kind::integer && low != kind::floating)) {
        return reloco::unexpected(error::bad_message);
      }
      break;
    }
    case kind::tagged: {
      RELOCO_ASSIGN_OR_RETURN(n.c, type_of(n.c));
      if (n.a) {
        RELOCO_ASSIGN_OR_RETURN(n.a, type_of(n.a));
      }
      break;
    }
    case kind::simple: {
      RELOCO_ASSIGN_OR_RETURN(n.a, type_of(n.a));
      break;
    }
    case kind::control: {
      RELOCO_ASSIGN_OR_RETURN(n.a, type_of(n.a));
      RELOCO_ASSIGN_OR_RETURN(n.b, type_of(n.b));
      RELOCO_RETURN_IF_ERROR(link_control(n));
      break;
    }
    case kind::enumeration:
      RELOCO_RETURN_IF_ERROR(link_enumeration(n));
      break;
    default:
      return {};
    }
    out_.nodes[i] = n;
    return {};
  }
  [[nodiscard]] result<void> link_control(node &n) noexcept {
    const node with = out_.nodes[n.b];
    switch (static_cast<control>(n.value)) {
    case control::regexp: {
      if (with.what != kind::text) {
        return reloco::unexpected(error::bad_message);
      }
      RELOCO_RETURN_IF_ERROR(out_.patterns.try_emplace_back(string_view())); // it is large: no copy on the stack
      const std::size_t p = out_.patterns.size() - 1U;
      regex_options options;
      options.utf8 = true;
      RELOCO_RETURN_IF_ERROR(
          out_.patterns[p].assign(text_of(span<const std::byte>(out_.strings).subspan(with.from, with.size)), options));
      n.from = static_cast<std::uint32_t>(p);
      return {};
    }
    case control::lt:
    case control::le:
    case control::gt:
    case control::ge:
      return with.what == kind::integer || with.what == kind::floating ? result<void>()
                                                                       : reloco::unexpected(error::bad_message);
    default:
      return {};
    }
  }
  /** @brief `&(a: 1, b: 2)`: a choice of all the values in the group. */
  [[nodiscard]] result<void> link_enumeration(node &n) noexcept {
    node_id from = n.a;
    if (out_.nodes[from].what == kind::call) {
      from = instances_[instance_id(out_.nodes[from].from)].root;
    }
    pending_.clear();
    RELOCO_RETURN_IF_ERROR(arguments_.try_push_back(from)); // what is still to be looked at, and what was
    for (std::size_t next = arguments_.size() - 1U; next < arguments_.size(); ++next) {
      const node g = out_.nodes[arguments_[next]];
      if (g.what == kind::entry) {
        RELOCO_RETURN_IF_ERROR(pending_.try_push_back(g.b));
      } else if (g.what == kind::repeat) {
        RELOCO_RETURN_IF_ERROR(look_at(g.a));
      } else if (g.what != kind::sequence && g.what != kind::choice) {
        return reloco::unexpected(error::bad_message);
      } else {
        for (std::uint32_t l = 0; l < g.size; ++l) {
          RELOCO_RETURN_IF_ERROR(look_at(out_.links[std::size_t{g.from} + l]));
        }
      }
    }
    n.what = kind::either;
    n.from = static_cast<std::uint32_t>(out_.links.size());
    n.size = static_cast<std::uint32_t>(pending_.size());
    return out_.links.try_append(span<const node_id>(pending_));
  }
  /** @brief One more group for `link_enumeration`; one that is in itself ends at the limit. */
  [[nodiscard]] result<void> look_at(node_id id) noexcept {
    if (arguments_.size() > most_nodes) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return arguments_.try_push_back(id);
  }

  /** @brief Works out `.plus`, `.cat` and `.det`, in any order in which they need each other. */
  [[nodiscard]] result<void> fold() noexcept {
    while (!folds_.empty()) {
      std::size_t left = 0;
      for (std::size_t i = 0; i < folds_.size(); ++i) {
        const node_id id = folds_[i];
        const node n = out_.nodes[id];
        line_ = n.line;
        RELOCO_ASSIGN_OR_RETURN(const node_id a, type_of(n.a));
        RELOCO_ASSIGN_OR_RETURN(const node_id b, type_of(n.b));
        if (is_open(a) || is_open(b)) {
          folds_[left++] = id;
          continue;
        }
        RELOCO_RETURN_IF_ERROR(fold_one(id, node(out_.nodes[a]), node(out_.nodes[b])));
      }
      if (left == folds_.size()) {
        return reloco::unexpected(error::bad_message); // one that needs itself
      }
      folds_.truncate(left);
    }
    return {};
  }
  [[nodiscard]] bool is_open(node_id id) const noexcept {
    const node &n = out_.nodes[id];
    const auto c = static_cast<control>(n.value);
    return n.what == kind::control && (c == control::plus || c == control::cat || c == control::det);
  }
  [[nodiscard]] result<void> fold_one(node_id id, const node &a, const node &b) noexcept {
    const node self = out_.nodes[id];
    node n = a;
    n.line = self.line;
    if (static_cast<control>(self.value) == control::plus) {
      if (a.what != kind::integer || b.what != kind::integer) {
        return reloco::unexpected(error::unsupported_operation);
      }
      if (a.flag == b.flag) {
        const std::uint64_t one = a.flag ? 1U : 0U; // -1 - x and -1 - y are -1 - (x + y + 1)
        const std::uint64_t most = std::numeric_limits<std::uint64_t>::max();
        if (a.value > most - b.value || a.value + b.value > most - one) {
          return reloco::unexpected(error::out_of_range);
        }
        n.value = a.value + b.value + one;
      } else {
        const std::uint64_t up = a.flag ? b.value : a.value;
        const std::uint64_t down = a.flag ? a.value : b.value; // less one
        n.flag = up <= down;
        n.value = n.flag ? down - up : up - down - 1U;
      }
    } else {
      const auto is_string = [](const node &s) noexcept { return s.what == kind::text || s.what == kind::bytes; };
      if (!is_string(a) || !is_string(b)) {
        return reloco::unexpected(error::unsupported_operation);
      }
      const bool dedent = static_cast<control>(self.value) == control::det;
      n.from = static_cast<std::uint32_t>(out_.strings.size());
      RELOCO_RETURN_IF_ERROR(append(a, dedent));
      RELOCO_RETURN_IF_ERROR(append(b, dedent));
      n.size = static_cast<std::uint32_t>(out_.strings.size()) - n.from;
      if (n.what == kind::text && !text_of(out_.bytes_of(n)).is_valid_utf8()) {
        return reloco::unexpected(error::bad_message);
      }
    }
    out_.nodes[id] = n;
    return {};
  }
  /** @brief One more copy of a string, without the spaces that all its lines begin with if @p dedent. */
  [[nodiscard]] result<void> append(const node &s, bool dedent) noexcept {
    constexpr std::byte space{0x20};
    constexpr std::byte line_end{0x0A};
    std::size_t shared = dedent ? std::size_t{s.size} : 0U;
    std::size_t spaces = 0;
    bool in_front = true;
    for (std::size_t i = 0; i < s.size && dedent; ++i) {
      const std::byte c = out_.strings[std::size_t{s.from} + i];
      if (c == line_end) {
        in_front = true;
        spaces = 0;
      } else if (in_front && c == space) {
        ++spaces;
      } else if (in_front) {
        in_front = false;
        shared = spaces < shared ? spaces : shared;
      }
    }
    std::size_t skipped = 0;
    in_front = true;
    for (std::size_t i = 0; i < s.size; ++i) {
      const std::byte c = out_.strings[std::size_t{s.from} + i];
      if (in_front && c == space && skipped < shared) {
        ++skipped;
        continue;
      }
      in_front = c == line_end;
      skipped = 0;
      RELOCO_RETURN_IF_ERROR(out_.strings.try_push_back(c));
    }
    return {};
  }

  string_view own_;
  string_view text_; // that is read: `own_` or the prelude
  bool in_prelude_{false};
  std::size_t at_{0};
  std::size_t line_{1};
  std::size_t counted_{0}; // so far, for `line_`
  program &out_;
  index_vector<rule_id, rule> rules_;
  index_vector<place_id, place> places_;
  text_map<rule_id> names_;
  text_map<rule_id> prelude_names_;
  index_vector<instance_id, instance> instances_;
  vector<node_id> arguments_;
  instance instance_{}; // that is read
  vector<frame> frames_;
  vector<node_id> pending_;
  vector<string_view> parameters_;
  vector<node_id> folds_;
};

/** @brief Checks some CBOR. What is open is in a list, so nothing recurses. */
class RELOCO_OWNER runner {
  enum class mark : std::uint8_t { free, taken, locked };
  /** @brief An item of the CBOR; what is in it comes right behind it. */
  struct item {
    std::uint8_t major{0};
    std::uint8_t info{0};
    bool joined{false};     // the string is in `joined_`, from `start` on
    mark state{mark::free}; // of a key in a map
    std::uint32_t end{0};   // the item behind all that is in this one
    std::uint64_t value{0}; // the bits of a `double`, or the argument; of strings the size, of maps how many pairs
    std::size_t start{0};   // of a string
    std::size_t offset{0};  // where it is in what was given
  };
  /** @brief An item that is not complete. */
  struct open_item {
    std::uint32_t at;
    bool endless;
    std::uint64_t left;
    std::uint32_t count{0};
  };
  /** @brief An array or a map that is matched with a group. */
  struct container {
    std::uint32_t at;
    std::uint32_t next; // of an array
    std::uint32_t end;
    bool map;
    std::uint64_t taken{0};
    std::size_t trail{0};
  };
  /** @brief A node that is being matched. */
  struct frame {
    node_id target;
    std::uint32_t at;
    std::uint32_t phase{0};
    std::uint32_t i{0};
    std::uint32_t count{0};
    std::uint32_t next{0}; // where the container was
    std::size_t trail{0};  // and how much of it was marked
    std::size_t items{0};  // before some were added
    std::size_t joined{0}; // the same for strings
  };
  /** @brief What to do next: an answer, or another node to match first. */
  struct action {
    optional<bool> answer{};
    node_id target{};
    std::uint32_t at{0};
  };

public:
  runner(const program &p RELOCO_LIFETIMEBOUND, span<const std::byte> in RELOCO_LIFETIMEBOUND,
         const cddl_limits &limits, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : p_(p), in_(in), limits_(limits), items_(alloc), joined_(alloc), open_(alloc), frames_(alloc),
        containers_(alloc), trail_(alloc) {}

  /** @brief Whether the CBOR fits; if it does not, `offset()` and `line()` say what. */
  [[nodiscard]] result<bool> run() noexcept {
    RELOCO_ASSIGN_OR_RETURN(const bool good, index(false, 0, in_.size(), false, nullopt));
    if (!good) {
      return reloco::unexpected(error::bad_message);
    }
    optional<bool> done;
    RELOCO_RETURN_IF_ERROR(begin(p_.root, 0, done));
    while (!frames_.empty()) {
      RELOCO_RETURN_IF_ERROR(charge(1));
      const std::size_t self = frames_.size() - 1U;
      frame f = frames_[self];
      RELOCO_ASSIGN_OR_RETURN(const action a, step(f, done));
      if (a.answer.has_value()) {
        frames_.pop_back();
        done = a.answer;
      } else {
        frames_[self] = f;
        RELOCO_RETURN_IF_ERROR(begin(a.target, a.at, done));
      }
    }
    return done.value_or(false);
  }
  [[nodiscard]] std::size_t offset() const noexcept { return worst_; }
  [[nodiscard]] std::size_t line() const noexcept { return worst_line_; }

private:
  [[nodiscard]] result<void> charge(std::size_t n) noexcept {
    if (n > limits_.max_steps - steps_) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    steps_ += n;
    return {};
  }

  // ---- the items ----

  [[nodiscard]] span<const std::byte> source(bool joined) const noexcept RELOCO_LIFETIMEBOUND {
    return joined ? span<const std::byte>(joined_) : in_;
  }
  [[nodiscard]] span<const std::byte> bytes_of(const item &i) const noexcept RELOCO_LIFETIMEBOUND {
    return source(i.joined).subspan(i.start, static_cast<std::size_t>(i.value));
  }
  /** @brief The argument of a head, whose bytes are behind @p p. */
  [[nodiscard]] static bool argument(span<const std::byte> in, std::size_t end, std::size_t &p, unsigned info,
                                     std::uint64_t &value) noexcept {
    if (info < 24U) {
      value = info;
      return true;
    }
    if (info > 27U) {
      return false;
    }
    const std::size_t size = std::size_t{1} << (info - 24U);
    if (size > end - p) {
      return false;
    }
    value = 0;
    for (const std::byte b : in.subspan(p, size)) {
      value = value << 8U | std::to_integer<std::uint64_t>(b);
    }
    p += size;
    return true;
  }
  /** @brief Adds the items from @p begin to @p end, which are one, or any number if @p many. Whether they are CBOR.
   * @p offset: where they are said to be, if they are not in what was given. */
  [[nodiscard]] result<bool> index(bool joined, std::size_t begin, std::size_t end, bool many,
                                   optional<std::size_t> offset) noexcept {
    std::size_t p = begin;
    open_.clear();
    bool some = false;
    for (;;) {
      while (!open_.empty() && !open_[open_.size() - 1U].endless && open_[open_.size() - 1U].left == 0) {
        close();
      }
      if (open_.empty() && (p == end || (some && !many))) {
        return p == end && (some || many);
      }
      if (p >= end || items_.size() >= std::numeric_limits<std::uint32_t>::max()) {
        return false;
      }
      some = true;
      RELOCO_RETURN_IF_ERROR(charge(1));
      const auto head = std::to_integer<unsigned>(source(joined)[p]);
      item i;
      i.offset = offset.value_or(p);
      ++p;
      if (head == 0xFFU) {
        if (open_.empty() || !open_[open_.size() - 1U].endless) {
          return false;
        }
        const open_item last = open_[open_.size() - 1U];
        if (items_[last.at].major == 5U && last.count % 2U != 0) {
          return false;
        }
        close();
        continue;
      }
      i.major = static_cast<std::uint8_t>(head >> 5U);
      i.info = static_cast<std::uint8_t>(head & 31U);
      const bool endless = i.info == 31U;
      if (endless ? i.major < 2U || i.major > 5U : !argument(source(joined), end, p, i.info, i.value)) {
        return false;
      }
      if (!open_.empty()) {
        open_item parent = open_[open_.size() - 1U];
        parent.left -= parent.endless ? 0U : 1U;
        ++parent.count;
        open_[open_.size() - 1U] = parent;
      }
      const auto self = static_cast<std::uint32_t>(items_.size());
      i.end = self + 1U;
      if (i.major == 2U || i.major == 3U) {
        RELOCO_ASSIGN_OR_RETURN(const bool good, read_string(i, joined, endless, p, end));
        if (!good) {
          return false;
        }
      } else if (i.major >= 4U && i.major <= 6U) {
        // Each item takes a byte, so what does not fit is no CBOR.
        if (!endless && i.major != 6U && i.value > (end - p) / (i.major == 5U ? 2U : 1U)) {
          return false;
        }
        const std::uint64_t left = i.major == 6U ? 1U : i.major == 5U ? i.value * 2U : i.value;
        RELOCO_RETURN_IF_ERROR(open_.try_push_back(open_item{self, endless, left}));
      } else if (i.major == 7U) {
        if (i.info == 24U && i.value < 32U) {
          return false;
        }
        i.value = i.info == 25U   ? reloco::detail::cbor_half_to_double(static_cast<std::uint16_t>(i.value))
                  : i.info == 26U ? reloco::detail::cbor_single_to_double(static_cast<std::uint32_t>(i.value))
                                  : i.value;
      }
      RELOCO_RETURN_IF_ERROR(items_.try_push_back(i));
    }
  }
  /** @brief The last item that is open has all that is in it. */
  void close() noexcept {
    const open_item last = open_[open_.size() - 1U];
    open_.pop_back();
    item i = items_[last.at];
    i.end = static_cast<std::uint32_t>(items_.size());
    i.value = i.major == 5U ? last.count / 2U : i.major == 4U ? last.count : i.value;
    items_[last.at] = i;
  }
  /** @brief The content of a string, from @p p on; one in pieces is put together. Whether it is right. */
  [[nodiscard]] result<bool> read_string(item &i, bool joined, bool endless, std::size_t &p, std::size_t end) noexcept {
    if (!endless) {
      if (i.value > end - p) {
        return false;
      }
      i.joined = joined;
      i.start = p;
      p += static_cast<std::size_t>(i.value);
      RELOCO_RETURN_IF_ERROR(charge(static_cast<std::size_t>(i.value) / 16U));
      return i.major == 2U || text_of(bytes_of(i)).is_valid_utf8();
    }
    i.joined = true;
    i.start = joined_.size();
    while (p < end) {
      const auto head = std::to_integer<unsigned>(source(joined)[p]);
      ++p;
      if (head == 0xFFU) {
        i.value = joined_.size() - i.start;
        return true;
      }
      std::uint64_t size = 0;
      if (head >> 5U != i.major || !argument(source(joined), end, p, head & 31U, size) || size > end - p) {
        return false;
      }
      RELOCO_RETURN_IF_ERROR(charge(static_cast<std::size_t>(size) + 1U));
      const std::size_t first = joined_.size();
      for (const std::size_t stop = p + static_cast<std::size_t>(size); p < stop; ++p) {
        RELOCO_RETURN_IF_ERROR(joined_.try_push_back(std::byte{source(joined)[p]}));
      }
      if (i.major == 3U && !text_of(source(true).subspan(first)).is_valid_utf8()) {
        return false;
      }
    }
    return false;
  }
  /** @brief Adds a number that is not in the CBOR, to match it with a type. */
  [[nodiscard]] result<action> with_number(frame &f, std::uint32_t phase, std::uint64_t value,
                                           node_id target) noexcept {
    f.items = items_.size();
    f.phase = phase;
    item i;
    i.value = value;
    i.offset = items_[f.at].offset;
    const auto at = static_cast<std::uint32_t>(items_.size());
    i.end = at + 1U;
    RELOCO_RETURN_IF_ERROR(items_.try_push_back(i));
    return action{nullopt, target, at};
  }

  // ---- what was wrong ----

  /** @brief Something does not fit; what is furthest in the CBOR counts, and of that the last. */
  void note(std::uint32_t at, node_id target) noexcept {
    const std::size_t where = items_[at].offset;
    if (where < worst_) {
      return;
    }
    std::uint32_t line = p_.nodes[target].line;
    for (std::size_t i = frames_.size(); i-- != 0 && line == 0;) { // a name of the prelude: who asked for it
      line = p_.nodes[frames_[i].target].line;
    }
    worst_ = where;
    worst_line_ = line != 0 ? line : p_.line;
  }
  [[nodiscard]] action fail(const frame &f) noexcept {
    note(f.at, f.target);
    return action{false};
  }

  // ---- matching ----

  /** @brief Matches what needs no frame at once, and opens one for the rest. */
  [[nodiscard]] result<void> begin(node_id target, std::uint32_t at, optional<bool> &done) noexcept {
    done = simple_answer(target, at);
    if (done.has_value()) {
      if (!*done) {
        note(at, target);
      }
      return {};
    }
    if (frames_.size() >= limits_.max_depth) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return frames_.try_push_back(frame{target, at});
  }
  [[nodiscard]] static constexpr bool is_float(const item &i) noexcept {
    return i.major == 7U && i.info >= 25U && i.info <= 27U;
  }
  [[nodiscard]] static constexpr optional<json_number> number(const item &i) noexcept {
    return i.major < 2U || is_float(i) ? number_of(i.major == 7U, i.major == 1U, i.value) : nullopt;
  }
  [[nodiscard]] static constexpr optional<json_number> number(const node &n) noexcept {
    return number_of(n.what == kind::floating, n.flag, n.value);
  }
  /** @brief Of an item with major type 7: the value, or how long the float is. */
  [[nodiscard]] static constexpr std::uint64_t simple_number(const item &i) noexcept {
    return i.info == 24U ? i.value : i.info;
  }
  /** @brief The answer for a type without others in it. */
  [[nodiscard]] optional<bool> simple_answer(node_id target, std::uint32_t at) const noexcept {
    const node &n = p_.nodes[target];
    const item &i = items_[at];
    switch (n.what) {
    case kind::never:
      return false;
    case kind::any:
      return true;
    case kind::major:
      return i.major == n.value && (!n.flag || (i.major == 7U ? simple_number(i) : i.info) == n.from);
    case kind::integer:
      return i.major == (n.flag ? 1U : 0U) && i.value == n.value;
    case kind::floating: {
      const auto x = number(i);
      return is_float(i) && x && x->compare(*number(n)) == 0;
    }
    case kind::bytes:
    case kind::text:
      return i.major == (n.what == kind::text ? 3U : 2U) && i.value == n.size &&
             text_of(bytes_of(i)) == text_of(p_.bytes_of(n));
    case kind::range: {
      const node &low = p_.nodes[n.a];
      const auto x = number(i);
      if (!x || is_float(i) != (low.what == kind::floating) || x->compare(*number(low)) < 0) {
        return false;
      }
      const int c = x->compare(*number(p_.nodes[n.b]));
      return c < 0 || (c == 0 && !n.flag);
    }
    default:
      return nullopt;
    }
  }

  [[nodiscard]] result<action> step(frame &f, optional<bool> done) noexcept {
    const node &n = p_.nodes[f.target];
    switch (n.what) {
    case kind::either:
      if (done.value_or(false) && f.i != 0) {
        return action{true};
      }
      if (f.i == n.size) {
        return fail(f);
      }
      return action{nullopt, p_.links[std::size_t{n.from} + f.i++], f.at};
    case kind::tagged:
      return match_tag(f, n, done);
    case kind::simple:
      if (f.phase != 0) {
        items_.truncate(f.items);
        return *done ? action{true} : fail(f);
      }
      if (items_[f.at].major != 7U) {
        return fail(f);
      }
      return with_number(f, 1, simple_number(items_[f.at]), n.a);
    case kind::array:
    case kind::map:
      return match_container(f, n, done);
    case kind::control:
      return match_control(f, n, done);
    case kind::sequence:
      if (f.i != 0 && !*done) {
        return action{false};
      }
      return f.i == n.size ? action{true} : action{nullopt, p_.links[std::size_t{n.from} + f.i++], f.at};
    case kind::choice:
      if (f.i == 0) {
        save(f);
      } else if (*done) {
        return action{true};
      } else {
        restore(f);
      }
      return f.i == n.size ? action{false} : action{nullopt, p_.links[std::size_t{n.from} + f.i++], f.at};
    case kind::repeat:
      return match_repeat(f, n, done);
    case kind::entry:
      return containers_[containers_.size() - 1U].map ? match_member(f, n, done) : match_element(f, n, done);
    default:
      return reloco::unexpected(error::invalid_state);
    }
  }
  [[nodiscard]] result<action> match_tag(frame &f, const node &n, optional<bool> done) noexcept {
    const item i = items_[f.at];
    switch (f.phase) {
    case 0:
      if (i.major != 6U || (n.flag && i.value != n.value)) {
        return fail(f);
      }
      if (n.a) {
        return with_number(f, 1, i.value, n.a);
      }
      break;
    case 1:
      items_.truncate(f.items);
      if (!*done) {
        return fail(f);
      }
      break;
    default:
      return action{done};
    }
    f.phase = 2;
    return action{nullopt, n.c, f.at + 1U};
  }

  // ---- arrays and maps ----

  void save(frame &f) const noexcept {
    f.next = containers_[containers_.size() - 1U].next;
    f.trail = trail_.size();
  }
  /** @brief Gives back what was taken since `save`. */
  void restore(const frame &f) noexcept {
    container c = containers_[containers_.size() - 1U];
    c.next = f.next;
    while (trail_.size() > f.trail) {
      const std::uint32_t key = trail_[trail_.size() - 1U];
      trail_.pop_back();
      c.taken -= items_[key].state == mark::taken ? 1U : 0U;
      items_[key].state = mark::free;
    }
    containers_[containers_.size() - 1U] = c;
  }
  [[nodiscard]] result<void> take(std::uint32_t key, mark how) noexcept {
    RELOCO_RETURN_IF_ERROR(trail_.try_push_back(key));
    items_[key].state = how;
    containers_[containers_.size() - 1U].taken += how == mark::taken ? 1U : 0U;
    return {};
  }
  [[nodiscard]] result<action> match_container(frame &f, const node &n, optional<bool> done) noexcept {
    const item i = items_[f.at];
    const bool map = n.what == kind::map;
    if (f.phase == 0) {
      if (i.major != (map ? 5U : 4U)) {
        return fail(f);
      }
      f.phase = 1;
      RELOCO_RETURN_IF_ERROR(containers_.try_push_back(container{f.at, f.at + 1U, i.end, map}));
      save(f);
      return action{nullopt, n.a, f.at};
    }
    const container c = containers_[containers_.size() - 1U];
    const bool all = map ? c.taken == i.value : c.next == c.end;
    if (*done && !all) { // the first one that is left
      std::uint32_t left = c.next;
      while (map && items_[left].state == mark::taken) {
        left = items_[items_[left].end].end;
      }
      if (items_[left].offset > worst_ || worst_line_ == 0) { // or else it is known what does not fit there
        note(left, f.target);
      }
    }
    restore(f);
    containers_.pop_back();
    return action{*done && all};
  }
  [[nodiscard]] result<action> match_repeat(frame &f, const node &n, optional<bool> done) noexcept {
    const times t = n.often();
    if (f.phase != 0) {
      if (!*done) {
        restore(f);
        return action{f.count >= t.least};
      }
      ++f.count;
      if (containers_[containers_.size() - 1U].next == f.next && trail_.size() == f.trail) {
        return action{true}; // nothing was taken: it fits any number of times
      }
    }
    if (f.count == t.most) {
      return action{true};
    }
    f.phase = 1;
    save(f);
    return action{nullopt, n.a, f.at};
  }
  [[nodiscard]] result<action> match_element(frame &f, const node &n, optional<bool> done) noexcept {
    const times t = n.often();
    container c = containers_[containers_.size() - 1U];
    const bool over = f.phase != 0 && !*done;
    if (f.phase != 0 && *done) {
      ++f.count;
      c.next = items_[c.next].end;
      containers_[containers_.size() - 1U] = c;
    }
    if (f.count == t.most) {
      return action{true};
    }
    if (over) {
      return action{f.count >= t.least};
    }
    if (c.next == c.end) {
      return f.count >= t.least ? action{true} : fail(f);
    }
    f.phase = 1;
    return action{nullopt, n.b, c.next};
  }
  /** @brief Takes the members of a map that fit, one after the other. `f.i`: the key that is looked at. */
  [[nodiscard]] result<action> match_member(frame &f, const node &n, optional<bool> done) noexcept {
    const times t = n.often();
    const container c = containers_[containers_.size() - 1U];
    if (!n.a || t.most == 0) {
      return t.least == 0 ? action{true} : fail(f);
    }
    if (f.phase == 0) {
      f.i = f.at + 1U;
    }
    while (f.i != c.end) {
      const std::uint32_t value = items_[f.i].end;
      if (f.phase == 0 && items_[f.i].state == mark::free) {
        RELOCO_RETURN_IF_ERROR(charge(1));
        f.phase = 1;
        done = simple_answer(n.a, f.i);
        if (!done.has_value()) {
          return action{nullopt, n.a, f.i};
        }
      }
      if (f.phase == 1 && *done) {
        f.phase = 2;
        return action{nullopt, n.b, value};
      }
      if (f.phase == 2 && *done) {
        RELOCO_RETURN_IF_ERROR(take(f.i, mark::taken));
        ++f.count;
        if (f.count == t.most) {
          return action{true};
        }
      } else if (f.phase == 2 && n.flag) {
        RELOCO_RETURN_IF_ERROR(take(f.i, mark::locked));
      }
      f.phase = 0;
      f.i = items_[value].end;
    }
    return f.count >= t.least ? action{true} : fail(f);
  }

  // ---- control operators ----

  [[nodiscard]] result<action> match_control(frame &f, const node &n, optional<bool> done) noexcept {
    if (f.phase == 0) {
      f.phase = 1;
      return action{nullopt, n.a, f.at};
    }
    if (f.phase == 1 && !*done) {
      return action{false}; // the target does not fit
    }
    const item i = items_[f.at];
    switch (static_cast<control>(n.value)) {
    case control::size:
      return match_size(f, n, done);
    case control::bits:
      return match_bits(f, n, done);
    case control::regexp:
      if (i.major != 3U) {
        return fail(f);
      }
      RELOCO_RETURN_IF_ERROR(charge(static_cast<std::size_t>(i.value)));
      return p_.patterns[n.from].matches(text_of(bytes_of(i))) ? action{true} : fail(f);
    case control::cbor:
    case control::cborseq:
      return match_embedded(f, n, done);
    case control::both:
    case control::eq:
      if (f.phase == 1) {
        f.phase = 2;
        return action{nullopt, n.b, f.at};
      }
      return *done ? action{true} : fail(f);
    case control::ne:
      if (f.phase == 1) {
        f.phase = 2;
        return action{nullopt, n.b, f.at};
      }
      return *done ? fail(f) : action{true};
    case control::lt:
    case control::le:
    case control::gt:
    case control::ge: {
      const auto x = number(i);
      const auto y = number(p_.nodes[n.b]);
      if (!x || !y) {
        return fail(f);
      }
      const int c = x->compare(*y);
      const auto how = static_cast<control>(n.value);
      const bool good = how == control::lt ? c < 0 : how == control::le ? c <= 0 : how == control::gt ? c > 0 : c >= 0;
      return good ? action{true} : fail(f);
    }
    case control::feature:
      return action{true};
    case control::plus:
    case control::cat:
    case control::det:
      break; // worked out when it was compiled
    }
    return reloco::unexpected(error::invalid_state);
  }
  /** @brief The size of a string, or whether a number has room in so many bytes. */
  [[nodiscard]] result<action> match_size(frame &f, const node &n, optional<bool> done) noexcept {
    const item i = items_[f.at];
    const node &with = p_.nodes[n.b];
    if (f.phase == 2) {
      items_.truncate(f.items);
      if (*done) {
        return action{true};
      }
      if (i.major != 0U) {
        return fail(f);
      }
    }
    if (i.major == 2U || i.major == 3U) {
      return with_number(f, 2, i.value, n.b);
    }
    if (i.major != 0U) {
      return fail(f);
    }
    const auto fits = [&i](std::uint64_t size) noexcept { return size >= 8U || i.value >> (size * 8U) == 0; };
    if (with.what == kind::integer) {
      return !with.flag && fits(with.value) ? action{true} : fail(f);
    }
    while (f.i <= 8U) { // each size that is enough
      const std::uint32_t size = f.i++;
      if (fits(size)) {
        return with_number(f, 2, size, n.b);
      }
    }
    return fail(f);
  }
  /** @brief Each bit that is set has to be one of those. */
  [[nodiscard]] result<action> match_bits(frame &f, const node &n, optional<bool> done) noexcept {
    const item i = items_[f.at];
    if (f.phase == 2) {
      items_.truncate(f.items);
      if (!*done) {
        return fail(f);
      }
    }
    if (i.major != 0U && i.major != 2U) {
      return fail(f);
    }
    if (i.major == 2U && i.value > std::numeric_limits<std::uint32_t>::max() / 8U) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const std::uint64_t end = i.major == 2U ? i.value * 8U : 64U;
    while (f.i < end) {
      const std::uint32_t bit = f.i++;
      if (bit % 8U == 0) {
        RELOCO_RETURN_IF_ERROR(charge(1));
      }
      const std::uint64_t part = i.major == 2U ? std::to_integer<std::uint64_t>(bytes_of(i)[bit / 8U]) : i.value;
      if ((part >> (i.major == 2U ? bit % 8U : bit) & 1U) != 0) {
        return with_number(f, 2, bit, n.b);
      }
    }
    return action{true};
  }
  /** @brief CBOR in a byte string: one item, or any number as if they were an array. */
  [[nodiscard]] result<action> match_embedded(frame &f, const node &n, optional<bool> done) noexcept {
    if (f.phase == 2) {
      items_.truncate(f.items);
      joined_.truncate(f.joined);
      return *done ? action{true} : action{false};
    }
    const item i = items_[f.at];
    if (i.major != 2U) {
      return fail(f);
    }
    const bool many = static_cast<control>(n.value) == control::cborseq;
    f.items = items_.size();
    f.joined = joined_.size();
    f.phase = 2;
    const auto root = static_cast<std::uint32_t>(items_.size());
    if (many) {
      item all;
      all.major = 4;
      all.offset = i.offset;
      RELOCO_RETURN_IF_ERROR(items_.try_push_back(all));
    }
    const optional<std::size_t> offset = i.joined ? optional<std::size_t>(i.offset) : optional<std::size_t>();
    RELOCO_ASSIGN_OR_RETURN(const bool good,
                            index(i.joined, i.start, i.start + static_cast<std::size_t>(i.value), many, offset));
    if (!good) {
      items_.truncate(f.items);
      joined_.truncate(f.joined);
      return fail(f);
    }
    if (many) {
      items_[root].end = static_cast<std::uint32_t>(items_.size());
    }
    return action{nullopt, n.b, root};
  }

  const program &p_;
  span<const std::byte> in_;
  cddl_limits limits_;
  std::size_t steps_{0};
  std::size_t worst_{0};
  std::size_t worst_line_{0};
  vector<item> items_;
  vector<std::byte> joined_; // strings that came in pieces
  vector<open_item> open_;
  vector<frame> frames_;
  vector<container> containers_;
  vector<std::uint32_t> trail_; // keys that are taken or locked, in the order in which they were
};

} // namespace detail::cddl

/** @brief A specification that is ready to check CBOR, from any number of threads. */
class cddl {
public:
  /**
   * @brief Reads @p text, of which nothing is kept. What is checked is @p root, or the first rule. Fails with
   * `bad_message` if it is no CDDL, `not_found` for a name that nobody defined, `already_exists` for one that was
   * defined twice, `unsupported_operation` for a control operator that is not known, and `out_of_range` for a number
   * that is too large; then @p line is where, from 1.
   */
  [[nodiscard]] static result<cddl> compile(string_view text, string_view root = {},
                                            allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator(),
                                            optional<std::size_t &> line = nullopt) noexcept {
    result<cddl> out(cddl{alloc});
    RELOCO_RETURN_IF_ERROR(detail::cddl::builder(text, out->program_, alloc).run(root, line));
    return out;
  }

  /** @brief Whether @p cbor, which is one item, is as the specification has it. Fails with `bad_message` if it is no
   * CBOR, `capacity_exceeded` if that is too much work, or with the error of the allocator. */
  [[nodiscard]] result<bool> accepts(span<const std::byte> cbor, allocator_ref alloc = default_allocator(),
                                     const cddl_limits &limits = {}) const noexcept {
    return detail::cddl::runner(program_, cbor, limits, alloc).run();
  }
  /** @brief The same, with what is wrong and where. */
  [[nodiscard]] result<cddl_verdict> check(span<const std::byte> cbor, allocator_ref alloc = default_allocator(),
                                           const cddl_limits &limits = {}) const noexcept {
    detail::cddl::runner r(program_, cbor, limits, alloc);
    RELOCO_ASSIGN_OR_RETURN(const bool valid, r.run());
    return valid ? cddl_verdict{true} : cddl_verdict{false, r.offset(), r.line()};
  }

private:
  explicit cddl(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : program_(alloc) {}
  detail::cddl::program program_;
};

} // namespace reloco
