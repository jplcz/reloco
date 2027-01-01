// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file xml_document.hpp
 * @brief An XML document in memory: its elements, attributes and texts. To read one of any size piece by piece, or to
 * write one, see `xml.hpp`, which also says what is accepted.
 *
 * @code
 * auto doc = reloco::xml_document::try_parse(text, alloc);              // result<xml_document>
 * for (const reloco::xml_element host : doc->root().children("host")) {
 *   auto name = host.attribute("name");                                 // optional<string_view>
 *   if (auto port = host.find("service/port")) use(name, port->text()); // the first of each
 * }
 * @endcode
 *
 * The document has its own copy of everything, in a few pieces of memory, and refers to elements by numbers. Neither
 * reading, searching nor freeing it recurses, and `xml_limits` says how deep it may be. Comments and instructions are
 * left out.
 *
 * The text of an element is all that is in it, also in the elements in it: that of `<p>a<b>b</b>c</p>` is `abc`.
 */

#include "allocator.hpp"
#include "default_allocator.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"
#include "typed_index.hpp"
#include "vector.hpp"
#include "xml.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>

namespace reloco {

namespace detail::xml {

using node_id = typed_index<struct node_tag>;
using space_id = typed_index<struct space_tag>;

/** @brief A part of a string of the document. */
struct slice {
  std::uint32_t from{0};
  std::uint32_t size{0};
  [[nodiscard]] string_view of(string_view all RELOCO_LIFETIMEBOUND) const noexcept { return all.substr(from, size); }
};
struct label {
  slice prefix{};
  slice local{};
  space_id space{}; // none: in no namespace
};
/** @brief An element. They are in the order in which they begin, so that what is in one comes right after it. */
struct node {
  label name{};
  node_id parent{};
  std::uint32_t after{0}; // the number of the first one that is not in it
  slice attributes{};
  slice text{};
};
struct attribute {
  label name{};
  slice value{};
};
/** @brief All of a document. */
struct RELOCO_OWNER tree {
  explicit tree(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : nodes(alloc), attributes(alloc), spaces(alloc), strings(alloc), text(alloc) {}
  index_vector<node_id, node> nodes;
  vector<attribute> attributes;
  index_vector<space_id, slice> spaces;
  string strings; // names, namespaces and the values of attributes
  string text;    // all text, so that that of each element is a part of it

  [[nodiscard]] string_view space_of(const label &l) const noexcept RELOCO_LIFETIMEBOUND {
    return l.space.is_none() ? string_view() : spaces[l.space].of(strings.view());
  }
  [[nodiscard]] bool is(const label &l, string_view space, string_view name) const noexcept {
    return l.local.of(strings.view()) == name && space_of(l) == space;
  }
};

} // namespace detail::xml

/** @brief An attribute of an `xml_element`. */
struct RELOCO_POINTER xml_element_attribute {
  string_view prefix{};
  string_view name{};
  string_view space{};
  string_view value{};
};

/** @brief An element of an `xml_document`, which has to be there as long as this is used. */
class RELOCO_POINTER xml_element {
public:
  class RELOCO_POINTER child_range;

  /** @brief Its name without the prefix. */
  [[nodiscard]] string_view name() const noexcept { return self().name.local.of(tree_->strings.view()); }
  [[nodiscard]] string_view prefix() const noexcept { return self().name.prefix.of(tree_->strings.view()); }
  /** @brief Its namespace, or nothing. */
  [[nodiscard]] string_view space() const noexcept { return tree_->space_of(self().name); }
  [[nodiscard]] bool is(string_view name) const noexcept { return is({}, name); }
  [[nodiscard]] bool is(string_view space, string_view name) const noexcept {
    return tree_->is(self().name, space, name);
  }
  /** @brief All text in it, also in the elements in it. */
  [[nodiscard]] string_view text() const noexcept { return self().text.of(tree_->text.view()); }

  /** @brief The attribute with @p name and no namespace. */
  [[nodiscard]] optional<string_view> attribute(string_view name) const noexcept { return attribute({}, name); }
  [[nodiscard]] optional<string_view> attribute(string_view space, string_view name) const noexcept {
    for (const detail::xml::attribute &a : raw_attributes()) {
      if (tree_->is(a.name, space, name)) {
        return a.value.of(tree_->strings.view());
      }
    }
    return nullopt;
  }
  [[nodiscard]] std::size_t attribute_count() const noexcept { return self().attributes.size; }
  /** @brief The one at @p index, which is less than `attribute_count`, in the order of the document. */
  [[nodiscard]] xml_element_attribute attribute_at(std::size_t index) const noexcept {
    const detail::xml::attribute &a = raw_attributes()[index];
    const string_view strings = tree_->strings.view();
    return {a.name.prefix.of(strings), a.name.local.of(strings), tree_->space_of(a.name), a.value.of(strings)};
  }

  /** @brief The element that it is in; nothing for the root. */
  [[nodiscard]] optional<xml_element> parent() const noexcept {
    const detail::xml::node_id up = self().parent;
    return up.is_none() ? nullopt : optional<xml_element>(xml_element(*tree_, up));
  }
  [[nodiscard]] optional<xml_element> first_child() const noexcept { return before(id_.value() + 1, self().after); }
  /** @brief The one after it in the same element. */
  [[nodiscard]] optional<xml_element> next() const noexcept {
    const detail::xml::node_id up = self().parent;
    return up.is_none() ? nullopt : before(self().after, tree_->nodes[up].after);
  }
  /** @brief The elements in it, but not those in them. */
  [[nodiscard]] child_range children() const noexcept;
  /** @brief Those with @p name and no namespace. */
  [[nodiscard]] child_range children(string_view name RELOCO_LIFETIMEBOUND) const noexcept;
  [[nodiscard]] child_range children(string_view space RELOCO_LIFETIMEBOUND,
                                     string_view name RELOCO_LIFETIMEBOUND) const noexcept;
  /** @brief The first element in it with @p name and no namespace. */
  [[nodiscard]] optional<xml_element> child(string_view name) const noexcept { return child({}, name); }
  [[nodiscard]] optional<xml_element> child(string_view space, string_view name) const noexcept {
    optional<xml_element> c = first_child();
    while (c && !c->is(space, name)) {
      c = c->next();
    }
    return c;
  }
  /** @brief Goes down by @p path, `a/b/c`, always to the first one with that name and no namespace. */
  [[nodiscard]] optional<xml_element> find(string_view path) const noexcept {
    optional<xml_element> at = *this;
    while (at && !path.empty()) {
      std::size_t n = 0;
      while (n < path.size() && path[n] != '/') {
        ++n;
      }
      at = at->child(path.substr(0, n));
      path = n == path.size() ? string_view() : path.substr(n + 1);
    }
    return at;
  }

  friend bool operator==(const xml_element &a, const xml_element &b) noexcept {
    return &*a.tree_ == &*b.tree_ && a.id_ == b.id_;
  }
  friend bool operator!=(const xml_element &a, const xml_element &b) noexcept { return !(a == b); }

private:
  friend class xml_document;
  xml_element(const detail::xml::tree &tree RELOCO_LIFETIMEBOUND, detail::xml::node_id id) noexcept
      : tree_(tree), id_(id) {}

  [[nodiscard]] const detail::xml::node &self() const noexcept { return tree_->nodes[id_]; }
  [[nodiscard]] span<const detail::xml::attribute> raw_attributes() const noexcept {
    const detail::xml::slice which = self().attributes;
    return span<const detail::xml::attribute>(tree_->attributes).subspan(which.from, which.size);
  }
  [[nodiscard]] optional<xml_element> before(std::uint32_t at, std::uint32_t end) const noexcept {
    return at < end ? optional<xml_element>(xml_element(*tree_, detail::xml::node_id(at))) : nullopt;
  }

  optional<const detail::xml::tree &> tree_;
  detail::xml::node_id id_;
};

/** @brief The elements in an element, for a loop. */
class RELOCO_POINTER xml_element::child_range {
public:
  class RELOCO_POINTER iterator {
  public:
    using value_type = xml_element;
    using difference_type = std::ptrdiff_t;

    iterator(optional<xml_element> at RELOCO_LIFETIMEBOUND, optional<xml_name> wanted RELOCO_LIFETIMEBOUND) noexcept
        : at_(at), wanted_(wanted) {
      pass_others();
    }
    [[nodiscard]] xml_element operator*() const noexcept { return *at_; }
    iterator &operator++() noexcept {
      at_ = at_->next();
      pass_others();
      return *this;
    }
    [[nodiscard]] bool operator==(const iterator &o) const noexcept {
      return at_.has_value() == o.at_.has_value() && (!at_ || *at_ == *o.at_);
    }
    [[nodiscard]] bool operator!=(const iterator &o) const noexcept { return !(*this == o); }

  private:
    void pass_others() noexcept {
      while (at_ && wanted_ && !at_->is(wanted_->prefix, wanted_->local)) {
        at_ = at_->next();
      }
    }
    optional<xml_element> at_;
    optional<xml_name> wanted_; // its `prefix` is the namespace here
  };

  [[nodiscard]] iterator begin() const noexcept { return {first_, wanted_}; }
  [[nodiscard]] iterator end() const noexcept { return {nullopt, nullopt}; }
  [[nodiscard]] bool empty() const noexcept { return begin() == end(); }

private:
  friend class xml_element;
  child_range(optional<xml_element> first RELOCO_LIFETIMEBOUND, optional<xml_name> wanted RELOCO_LIFETIMEBOUND) noexcept
      : first_(first), wanted_(wanted) {}
  optional<xml_element> first_;
  optional<xml_name> wanted_;
};

inline xml_element::child_range xml_element::children() const noexcept { return {first_child(), nullopt}; }
inline xml_element::child_range xml_element::children(string_view name RELOCO_LIFETIMEBOUND) const noexcept {
  return children({}, name);
}
inline xml_element::child_range xml_element::children(string_view space RELOCO_LIFETIMEBOUND,
                                                      string_view name RELOCO_LIFETIMEBOUND) const noexcept {
  xml_name wanted;
  wanted.prefix = space;
  wanted.local = name;
  return {first_child(), wanted};
}

/** @brief A whole document; see the file comment. */
class RELOCO_OWNER xml_document {
public:
  /** @brief Reads @p text, of which nothing is needed afterwards. Errors are those of `xml_reader`, and
   * `capacity_exceeded` for 4 GiB or more; @p offset then says where. */
  [[nodiscard]] static result<xml_document> try_parse(string_view text, allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                      xml_limits limits = {},
                                                      optional<std::size_t &> offset = {}) noexcept {
    if (text.size() >= std::numeric_limits<std::uint32_t>::max() - 2U * detail::xml::xml_space.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    xml_document out(alloc);
    xml_reader reader(text, alloc, limits);
    const auto r = out.fill(reader);
    if (!r) {
      if (offset) {
        *offset = reader.offset();
      }
      return reloco::unexpected(r.error());
    }
    return out;
  }
  [[nodiscard]] static result<xml_document> try_parse(string_view text) noexcept {
    return try_parse(text, default_allocator());
  }

  [[nodiscard]] xml_element root() const & noexcept RELOCO_LIFETIMEBOUND {
    return xml_element(tree_, detail::xml::node_id(0));
  }
  xml_element root() const && = delete;
  /** @brief How many elements there are. */
  [[nodiscard]] std::size_t size() const noexcept { return tree_.nodes.size(); }

private:
  using slice = detail::xml::slice;
  using label = detail::xml::label;

  explicit xml_document(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : tree_(alloc) {}

  /** @brief A size, which is less than that of the document and so fits. */
  [[nodiscard]] static constexpr std::uint32_t small_size(std::size_t n) noexcept {
    return static_cast<std::uint32_t>(n);
  }
  [[nodiscard]] result<slice> keep(const xml_text &value) noexcept {
    const std::size_t from = tree_.strings.size();
    RELOCO_RETURN_IF_ERROR(value.try_append_to(tree_.strings));
    return slice{small_size(from), small_size(tree_.strings.size() - from)};
  }
  [[nodiscard]] result<slice> keep(string_view value) noexcept {
    const std::size_t from = tree_.strings.size();
    RELOCO_RETURN_IF_ERROR(tree_.strings.try_append(value));
    return slice{small_size(from), small_size(value.size())};
  }
  [[nodiscard]] result<label> keep(const xml_name &name) noexcept {
    label out;
    RELOCO_ASSIGN_OR_RETURN(out.prefix, keep(name.prefix));
    RELOCO_ASSIGN_OR_RETURN(out.local, keep(name.local));
    if (name.space_number != 0) { // they are counted from 1, that of `xml:` being the first
      out.space = detail::xml::space_id(small_size(name.space_number - 1));
    }
    return out;
  }
  [[nodiscard]] result<void> keep_space(const xml_text &space) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const slice kept, keep(space));
    RELOCO_RETURN_IF_ERROR(tree_.spaces.try_push_back(kept));
    return {};
  }

  [[nodiscard]] result<void> fill(xml_reader &reader) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const slice always, keep(detail::xml::xml_space));
    RELOCO_RETURN_IF_ERROR(tree_.spaces.try_push_back(always));
    detail::xml::node_id open{};
    for (;;) {
      RELOCO_ASSIGN_OR_RETURN(const xml_node piece, reader.next());
      switch (piece.kind) {
      case xml_kind::end:
        return {};
      case xml_kind::start_element: {
        for (const xml_namespace &space : reader.declarations()) {
          if (space.space_number > tree_.spaces.size()) { // a new one; their numbers have no gaps
            RELOCO_RETURN_IF_ERROR(keep_space(space.space));
          }
        }
        detail::xml::node n;
        n.parent = open;
        RELOCO_ASSIGN_OR_RETURN(n.name, keep(piece.name));
        n.attributes.from = small_size(tree_.attributes.size());
        for (const xml_attribute &a : reader.attributes()) {
          detail::xml::attribute kept;
          RELOCO_ASSIGN_OR_RETURN(kept.name, keep(a.name));
          RELOCO_ASSIGN_OR_RETURN(kept.value, keep(a.value));
          RELOCO_RETURN_IF_ERROR(tree_.attributes.try_push_back(kept));
        }
        n.attributes.size = small_size(tree_.attributes.size()) - n.attributes.from;
        n.text.from = small_size(tree_.text.size());
        RELOCO_ASSIGN_OR_RETURN(open, tree_.nodes.try_push_back(n));
        break;
      }
      case xml_kind::end_element: {
        const std::uint32_t after = small_size(tree_.nodes.size());
        detail::xml::node &n = tree_.nodes[open];
        n.after = after;
        n.text.size = small_size(tree_.text.size()) - n.text.from;
        open = n.parent;
        break;
      }
      case xml_kind::text:
        RELOCO_RETURN_IF_ERROR(piece.text.try_append_to(tree_.text));
        break;
      case xml_kind::comment:
      case xml_kind::instruction:
        break;
      }
    }
  }

  detail::xml::tree tree_;
};

} // namespace reloco
