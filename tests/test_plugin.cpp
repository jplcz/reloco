// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include <reloco/plugin.hpp>

#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/inline_string.hpp>

#include <cstdint>
#include <string>
#include <string_view>

struct shape {
  [[nodiscard]] virtual int area() const noexcept = 0;

protected:
  ~shape() = default;
};
struct named {
  [[nodiscard]] virtual int number() const noexcept = 0;

protected:
  ~named() = default;
};
struct journal {
  virtual void note(const char *what) const noexcept = 0;

protected:
  ~journal() = default;
};
RELOCO_PLUGIN_INTERFACE(shape, "test::shape", "1.2.0");
RELOCO_PLUGIN_INTERFACE(named, "test::named", "0.3.1");
RELOCO_PLUGIN_INTERFACE(journal, "test::journal", "1.0.0");

namespace {

using reloco::error;
using reloco::plugin_failure;
using reloco::plugin_host;
using reloco::plugin_host_service;
using reloco::plugin_problem;
using reloco::plugin_request;
using reloco::static_plugin_tag;
using reloco::static_plugins;
using reloco::value_ref;
using descriptor = value_ref<const reloco_plugin_descriptor>;
using manager = reloco::plugin_manager<static_plugin_tag>;
using slots = reloco::array<reloco::plugin_slot<static_plugin_tag>, 8>;

/** What happened, in order. */
class book final : public journal {
public:
  void note(const char *what) const noexcept override {
    RELOCO_UNSAFE("plugins pass literals") { *text_ += what; }
  }
  [[nodiscard]] std::string take() const { return std::exchange(*text_, std::string()); }

private:
  test_cell<std::string> text_{};
};

/** A plugin that only writes down when it starts and stops. */
template <char Name> class RELOCO_POINTER noting {
public:
  static reloco::result<noting> start(const plugin_host &host RELOCO_LIFETIMEBOUND) noexcept {
    const auto j = host.interface_of<journal>();
    if (!j) {
      return reloco::unexpected(j.error());
    }
    static constexpr reloco::array<char, 3> started{{'+', Name, 0}};
    RELOCO_UNSAFE("a literal") { j->note(started.data()); }
    return noting(*j);
  }
  noting(noting &&other) noexcept : journal_(std::exchange(other.journal_, reloco::nullopt)) {}
  noting &operator=(noting &&) = delete;
  ~noting() {
    static constexpr reloco::array<char, 3> stopped{{'-', Name, 0}};
    if (journal_) {
      RELOCO_UNSAFE("a literal") { journal_->note(stopped.data()); }
    }
  }

private:
  explicit noting(const journal &j RELOCO_LIFETIMEBOUND) noexcept : journal_(j) {}
  reloco::optional<const journal &> journal_;
};

struct refuses {
  static reloco::result<refuses> start(const plugin_host &) noexcept { return reloco::unexpected(error::io_error); }
};

constexpr reloco::array<reloco_plugin_dependency, 2> a_needs{
    {reloco::plugin_needs("b", "^1.0"), reloco::plugin_needs("c", "*")}};
constexpr reloco::array<reloco_plugin_dependency, 1> b_needs{{reloco::plugin_needs("c", ">=2")}};
constexpr reloco::array<reloco_plugin_dependency, 1> maybe_needs{{reloco::plugin_needs("absent", "*", true)}};
constexpr reloco::array<reloco_plugin_dependency, 2> late_needs{
    {reloco::plugin_needs("b", "*"), reloco::plugin_needs("broken", "*")}};
constexpr reloco::array<reloco_plugin_dependency, 1> picky_needs{{reloco::plugin_needs("b", "^2")}};
constexpr reloco::array<reloco_plugin_dependency, 1> ring1_needs{{reloco::plugin_needs("ring2", "*")}};
constexpr reloco::array<reloco_plugin_dependency, 1> ring2_needs{{reloco::plugin_needs("ring1", "*")}};
constexpr reloco::array<reloco_plugin_dependency, 1> waits_needs{{reloco::plugin_needs("ring1")}};
constexpr reloco_plugin_descriptor a = reloco::plugin_descriptor<noting<'a'>>("a", "1.0.0", a_needs.as_span());
constexpr reloco_plugin_descriptor b = reloco::plugin_descriptor<noting<'b'>>("b", "1.4.0", b_needs.as_span());
constexpr reloco_plugin_descriptor c = reloco::plugin_descriptor<noting<'c'>>("c", "2.0.0");
constexpr reloco_plugin_descriptor c_old = reloco::plugin_descriptor<noting<'o'>>("c", "1.9.0");
constexpr reloco_plugin_descriptor maybe =
    reloco::plugin_descriptor<noting<'m'>>("maybe", "1.0.0", maybe_needs.as_span());
constexpr reloco_plugin_descriptor broken = reloco::plugin_descriptor<refuses>("broken", "1.0.0");
constexpr reloco_plugin_descriptor late = reloco::plugin_descriptor<noting<'l'>>("late", "1.0.0", late_needs.as_span());
constexpr reloco_plugin_descriptor picky =
    reloco::plugin_descriptor<noting<'p'>>("picky", "1.0.0", picky_needs.as_span());
constexpr reloco_plugin_descriptor ring1 =
    reloco::plugin_descriptor<noting<'1'>>("ring1", "1.0.0", ring1_needs.as_span());
constexpr reloco_plugin_descriptor ring2 =
    reloco::plugin_descriptor<noting<'2'>>("ring2", "1.0.0", ring2_needs.as_span());
constexpr reloco_plugin_descriptor waits =
    reloco::plugin_descriptor<noting<'w'>>("a_waits", "1.0.0", waits_needs.as_span());

const reloco::array<descriptor, 11> all{{descriptor(a), descriptor(b), descriptor(c), descriptor(c_old),
                                         descriptor(maybe), descriptor(broken), descriptor(late), descriptor(picky),
                                         descriptor(ring1), descriptor(ring2), descriptor(waits)}};

TEST(Plugin, StartsWhatIsNeededFirstAndStopsItLast) {
  const book notes;
  const reloco::array<plugin_host_service, 1> offers{{plugin_host_service::of<journal>(notes)}};
  static_plugins linked(all.as_span());
  slots memory;
  {
    manager plugins(linked, memory.as_span(), offers.as_span());
    const auto id = plugins.load("a");
    ASSERT_TRUE(id);
    EXPECT_EQ(notes.take(), "+c+b+a");
    EXPECT_EQ(plugins.size(), 3U);
    const auto b_id = plugins.find("b");
    const auto c_id = plugins.find("c");
    ASSERT_TRUE(b_id && c_id);
    EXPECT_TRUE(plugins.depends_on(*id, *b_id));
    EXPECT_FALSE(plugins.depends_on(*b_id, *id));
    EXPECT_TRUE(plugins.info(*id)->requested);
    EXPECT_FALSE(plugins.info(*b_id)->requested);
    EXPECT_EQ(plugins.info(*c_id)->version.major, 2U); // the newest
    EXPECT_EQ(plugins.unload(*b_id).error(), error::busy);
    EXPECT_EQ(plugins.unload_unused(), 0U);
    EXPECT_TRUE(plugins.unload(*id));
    EXPECT_EQ(notes.take(), "-a");
    EXPECT_EQ(plugins.unload(*id).error(), error::not_found); // that one is gone, whoever has the slot now
    EXPECT_FALSE(plugins.info(*id));
    EXPECT_EQ(plugins.unload_unused(), 2U);
    EXPECT_EQ(notes.take(), "-b-c");
    EXPECT_TRUE(plugins.load("a"));
    EXPECT_EQ(notes.take(), "+c+b+a");
  }
  EXPECT_EQ(notes.take(), "-a-b-c");
}

TEST(Plugin, KeepsWhatWasAskedFor) {
  const book notes;
  const reloco::array<plugin_host_service, 1> offers{{plugin_host_service::of<journal>(notes)}};
  static_plugins linked(all.as_span());
  slots memory;
  manager plugins(linked, memory.as_span(), offers.as_span());
  const auto id = plugins.load("a");
  ASSERT_TRUE(id);
  EXPECT_TRUE(plugins.load("c", "^2")); // runs already
  EXPECT_EQ(plugins.load("c", "^1").error(), error::invalid_state);
  EXPECT_EQ(plugins.last_failure().problem, plugin_problem::wrong_version);
  EXPECT_TRUE(plugins.unload(*id));
  EXPECT_EQ(plugins.unload_unused(), 1U); // b
  EXPECT_TRUE(plugins.find("c"));
}

TEST(Plugin, TakesTheVersionThatFits) {
  const book notes;
  const reloco::array<plugin_host_service, 1> offers{{plugin_host_service::of<journal>(notes)}};
  static_plugins linked(all.as_span());
  slots memory;
  manager plugins(linked, memory.as_span(), offers.as_span());
  EXPECT_TRUE(plugins.load("c", "^1"));
  EXPECT_EQ(notes.take(), "+o");
  EXPECT_EQ(plugins.load("b").error(), error::invalid_state); // needs c >= 2, but the old one runs
  EXPECT_EQ(plugins.last_failure().plugin.view(), "c");
  EXPECT_EQ(plugins.last_failure().needed_by.view(), "b");
  EXPECT_EQ(plugins.size(), 1U);
  EXPECT_EQ(notes.take(), "");
}

TEST(Plugin, UndoesWhatItBegan) {
  const book notes;
  const reloco::array<plugin_host_service, 1> offers{{plugin_host_service::of<journal>(notes)}};
  static_plugins linked(all.as_span());
  slots memory;
  manager plugins(linked, memory.as_span(), offers.as_span());
  EXPECT_TRUE(plugins.load("c"));
  EXPECT_EQ(notes.take(), "+c");
  EXPECT_EQ(plugins.load("late").error(), error::not_initialized);
  EXPECT_EQ(plugins.last_failure().problem, plugin_problem::start_failed);
  EXPECT_EQ(plugins.last_failure().plugin.view(), "broken");
  EXPECT_EQ(plugins.last_failure().code, static_cast<std::int32_t>(error::io_error));
  const std::string seen = notes.take();
  EXPECT_TRUE(seen.empty() || seen == "+b-b") << seen; // whichever of them came first
  EXPECT_EQ(plugins.size(), 1U);

  EXPECT_EQ(plugins.load("picky").error(), error::invalid_state);
  EXPECT_EQ(plugins.last_failure().problem, plugin_problem::wrong_version);
  EXPECT_EQ(plugins.load("ring1").error(), error::invalid_state);
  EXPECT_EQ(plugins.last_failure().problem, plugin_problem::circular);
  EXPECT_EQ(plugins.load("a_waits").error(), error::invalid_state); // the ring is the reason, not who waits for it
  EXPECT_EQ(plugins.last_failure().problem, plugin_problem::circular);
  EXPECT_EQ(plugins.last_failure().plugin.view().substr(0, 4), "ring");
  EXPECT_EQ(plugins.last_failure().needed_by.view().substr(0, 4), "ring");
  EXPECT_NE(plugins.last_failure().plugin.view(), plugins.last_failure().needed_by.view());
  EXPECT_EQ(plugins.load("nobody").error(), error::not_found);
  EXPECT_EQ(plugins.last_failure().problem, plugin_problem::not_found);
  EXPECT_EQ(plugins.load("../c").error(), error::invalid_argument);
  EXPECT_EQ(plugins.load("c", "what").error(), error::invalid_argument);
  EXPECT_EQ(notes.take(), "");
  EXPECT_EQ(plugins.size(), 1U);
}

TEST(Plugin, DoesWithoutWhatIsOptional) {
  const book notes;
  const reloco::array<plugin_host_service, 1> offers{{plugin_host_service::of<journal>(notes)}};
  static_plugins linked(all.as_span());
  slots memory;
  manager plugins(linked, memory.as_span(), offers.as_span());
  EXPECT_TRUE(plugins.load("maybe"));
  EXPECT_EQ(plugins.last_failure().problem, plugin_problem::none);
  EXPECT_EQ(notes.take(), "+m");
}

TEST(Plugin, SaysThatThereAreTooFewSlots) {
  const book notes;
  const reloco::array<plugin_host_service, 1> offers{{plugin_host_service::of<journal>(notes)}};
  static_plugins linked(all.as_span());
  slots memory;
  manager plugins(linked, memory.as_span().first(2), offers.as_span());
  EXPECT_EQ(plugins.load("a").error(), error::capacity_exceeded);
  EXPECT_EQ(plugins.last_failure().problem, plugin_problem::no_room);
  EXPECT_EQ(plugins.size(), 0U);
  EXPECT_TRUE(plugins.load("b"));
}

TEST(Plugin, LoadsAllThatCanBeLoaded) {
  const book notes;
  const reloco::array<plugin_host_service, 1> offers{{plugin_host_service::of<journal>(notes)}};
  static_plugins linked(all.as_span());
  slots memory;
  manager plugins(linked, memory.as_span(), offers.as_span());
  std::string failed;
  const auto n = plugins.load_all([&](const plugin_failure &f) noexcept {
    for (const char letter : f.plugin.view()) {
      failed += letter;
    }
    failed += ":" + std::to_string(static_cast<int>(f.problem)) + " ";
  });
  ASSERT_TRUE(n);
  EXPECT_EQ(*n, 4U); // a, b, c, maybe
  EXPECT_EQ(plugins.size(), 4U);
  EXPECT_EQ(failed, "ring1:4 broken:7 broken:7 b:3 ring2:4 ring1:4 ");
}

// ---- services

class square final : public shape, public named {
public:
  static reloco::result<square> start(const plugin_host &) noexcept { return square(7); }
  [[nodiscard]] int area() const noexcept override { return side_ * side_; }
  [[nodiscard]] int number() const noexcept override { return side_; }
  [[nodiscard]] std::int32_t scaled(std::int32_t by) const noexcept { return side_ * by; }

private:
  explicit square(int side) noexcept : side_(side) {}
  int side_;
};
struct scale_table {
  std::int32_t (*scaled)(void *state, std::int32_t by) noexcept;
};
struct longer_scale_table {
  std::int32_t (*scaled)(void *state, std::int32_t by) noexcept;
  std::int32_t (*more)(void *state) noexcept;
};
constexpr scale_table square_scale{reloco::plugin_function<&square::scaled>};
constexpr reloco::array<reloco_plugin_service, 3> square_offers{{reloco::plugin_offer<square, shape>(),
                                                                 reloco::plugin_offer<square, named>(),
                                                                 reloco::plugin_offer("scale", "1.1.0", square_scale)}};
constexpr reloco_plugin_descriptor square_plugin =
    reloco::plugin_descriptor<square>("square", "1.0.0", {}, square_offers.as_span());

/** Uses the square; what it finds outlives it. */
class RELOCO_POINTER doubler final : public shape {
public:
  static reloco::result<doubler> start(const plugin_host &host RELOCO_LIFETIMEBOUND) noexcept {
    const auto from = host.interface_of<shape>();
    if (!from) {
      return reloco::unexpected(from.error());
    }
    return doubler(*from);
  }
  [[nodiscard]] int area() const noexcept override { return from_->area() * 2; }

private:
  explicit doubler(const shape &from RELOCO_LIFETIMEBOUND) noexcept : from_(from) {}
  value_ref<const shape> from_;
};
constexpr reloco::array<reloco_plugin_dependency, 1> needs_square{{reloco::plugin_needs("square", "^1")}};
constexpr reloco::array<reloco_plugin_service, 1> doubler_offers{{reloco::plugin_offer<doubler, shape>()}};
constexpr reloco_plugin_descriptor doubler_plugin =
    reloco::plugin_descriptor<doubler>("doubler", "1.0.0", needs_square.as_span(), doubler_offers.as_span());
/** The same, but it does not say what it needs. */
class sloppy {
public:
  static reloco::result<sloppy> start(const plugin_host &host) noexcept {
    return host.interface_of<shape>() ? reloco::result<sloppy>(sloppy())
                                      : reloco::result<sloppy>(reloco::unexpected(error::not_found));
  }
};
constexpr reloco_plugin_descriptor sloppy_plugin = reloco::plugin_descriptor<sloppy>("sloppy", "1.0.0");
const reloco::array<descriptor, 3> shapes{
    {descriptor(square_plugin), descriptor(doubler_plugin), descriptor(sloppy_plugin)}};

TEST(Plugin, FindsInterfacesByTheirType) {
  static_plugins linked(shapes.as_span());
  slots memory;
  manager plugins(linked, memory.as_span());
  EXPECT_EQ(plugins.interface_of<shape>().error(), error::not_found);
  const auto id = plugins.load("doubler");
  ASSERT_TRUE(id);
  const auto twice = plugins.interface_of<shape>(*id);
  ASSERT_TRUE(twice);
  EXPECT_EQ(twice->area(), 98);
  EXPECT_EQ(plugins.interface_of<named>(*id).error(), error::not_found);
  const auto other = plugins.interface_of<named>(); // not the first base class
  ASSERT_TRUE(other);
  EXPECT_EQ(other->number(), 7);
  int sum = 0;
  plugins.for_each_interface<shape>([&](reloco::plugin_id, const shape &s) noexcept { sum += s.area(); });
  EXPECT_EQ(sum, 49 + 98);
  EXPECT_EQ(plugins.interface_of<journal>().error(), error::not_found);
  // A service of a plugin that it does not depend on might go away before it does.
  EXPECT_EQ(plugins.load("sloppy").error(), error::not_initialized);
}

TEST(Plugin, FindsTablesByTheirName) {
  static_plugins linked(shapes.as_span());
  slots memory;
  manager plugins(linked, memory.as_span());
  ASSERT_TRUE(plugins.load("square"));
  RELOCO_UNSAFE("the table has this type") {
    const auto t = plugins.table<scale_table>("scale", "^1");
    ASSERT_TRUE(t);
    EXPECT_EQ(t->call(&scale_table::scaled, 3), 21);
    EXPECT_EQ(plugins.table<scale_table>("scale", "^2").error(), error::not_found);
    EXPECT_EQ(plugins.table<scale_table>("scales").error(), error::not_found);
    EXPECT_EQ(plugins.table<scale_table>("test::shape").error(), error::not_found); // that is no table
    // Somebody who knows of more functions than there are would call what is not there.
    EXPECT_EQ(plugins.table<longer_scale_table>("scale", "^1").error(), error::not_found);
  }
}

TEST(Plugin, HasOneObjectOfAPlugin) {
  static_plugins linked(shapes.as_span());
  slots memory;
  slots more;
  manager first(linked, memory.as_span());
  ASSERT_TRUE(first.load("square"));
  {
    static_plugins again(shapes.as_span());
    manager second(again, more.as_span());
    EXPECT_EQ(second.load("square").error(), error::not_initialized);
    EXPECT_EQ(second.last_failure().code, static_cast<std::int32_t>(error::already_exists));
    first.unload_all();
    EXPECT_TRUE(second.load("square"));
  }
  EXPECT_TRUE(first.load("square"));
}

// ---- descriptors that are wrong

TEST(Plugin, ReadsNoFurtherInAWrongDescriptor) {
  const auto refused = [](const reloco_plugin_descriptor &d) {
    return reloco::detail::plugin::check(d).error() == error::bad_message;
  };
  EXPECT_TRUE(reloco::detail::plugin::check(square_plugin));
  reloco_plugin_descriptor d = square_plugin;
  d.magic += 1;
  EXPECT_TRUE(refused(d));
  d = square_plugin;
  d.size -= 1;
  EXPECT_TRUE(refused(d));
  d = square_plugin;
  d.size += 16; // a newer one
  EXPECT_TRUE(reloco::detail::plugin::check(d));
  d = square_plugin;
  d.dependency_count = 1; // of none
  EXPECT_TRUE(refused(d));
  d = square_plugin;
  d.service_count = 100000;
  EXPECT_TRUE(refused(d));
  for (const char *name : {static_cast<const char *>(nullptr), "", ".hidden", "a/b", "a b"}) {
    d = square_plugin;
    RELOCO_UNSAFE("null or a literal") { d.name = name; }
    EXPECT_TRUE(refused(d));
  }
  for (const char *version : {static_cast<const char *>(nullptr), "", "1", "1.0"}) {
    d = square_plugin;
    RELOCO_UNSAFE("null or a literal") { d.version = version; }
    EXPECT_TRUE(refused(d));
  }
  const std::string endless(300, 'x');
  d = square_plugin;
  RELOCO_UNSAFE("endless outlives d") { d.name = endless.c_str(); }
  EXPECT_TRUE(refused(d));
  constexpr reloco::array<reloco_plugin_dependency, 1> nonsense{{reloco::plugin_needs("x", "whatever")}};
  d = square_plugin;
  RELOCO_UNSAFE("a pointer with its count") {
    d.dependencies = nonsense.data();
    d.dependency_count = 1;
  }
  EXPECT_TRUE(refused(d));
  reloco_plugin_service no_table = reloco::plugin_offer("x", "1.0.0", square_scale);
  d = square_plugin;
  RELOCO_UNSAFE("one service, which outlives d") {
    no_table.table = nullptr;
    d.services = &no_table;
    d.service_count = 1;
  }
  EXPECT_TRUE(refused(d));
}

// ---- a system with its own way to load plugins

struct kernel_tag {};
struct kernel_module {
  value_ref<const reloco_plugin_descriptor> descriptor;
  int handle;
};
/** What a kernel knows of its modules. */
struct kernel_modules {
  reloco::span<const descriptor> image;
  std::string log{};
  std::string unsigned_name{};
  std::string pinned{};
  int next_handle{1};
};

} // namespace

template <> struct RELOCO_UNSAFE("a test") reloco::plugin_loader_traits<kernel_tag> {
  using context_type = kernel_modules;
  using module_type = kernel_module;

  static result<module_type> try_load(value_ref<context_type> k RELOCO_LIFETIMEBOUND,
                                      const plugin_request &r) noexcept {
    for (const auto &d : k->image) {
      const auto known = detail::plugin::check(*d);
      if (known && known->name == r.name) {
        k->log += "map ";
        return kernel_module{d, k->next_handle++};
      }
    }
    return reloco::unexpected(error::not_found);
  }
  static result<const reloco_plugin_descriptor &> descriptor(value_ref<context_type>, const module_type &m) noexcept {
    return *m.descriptor;
  }
  static void unload(value_ref<context_type> k, module_type) noexcept { k->log += "unmap "; }
  static result<void> approve(value_ref<context_type> k, const module_type &, const plugin_info &p) noexcept {
    k->log += "approve ";
    if (p.name == string_view(k->unsigned_name.data(), k->unsigned_name.size())) {
      return reloco::unexpected(error::security_violation);
    }
    return {};
  }
  static std::int32_t start(value_ref<context_type> k, const module_type &, const reloco_plugin_descriptor &d,
                            const reloco_plugin_host &host, void *&state) noexcept {
    k->log += "enter ";
    RELOCO_UNSAFE("the host and the state are the manager's") {
      return d.start != nullptr ? d.start(&host, &state) : 0;
    }
  }
  static void stop(value_ref<context_type> k, const module_type &, const reloco_plugin_descriptor &d,
                   void *state) noexcept {
    k->log += "leave ";
    RELOCO_UNSAFE("the state is what start gave") {
      if (d.stop != nullptr) {
        d.stop(state);
      }
    }
  }
  static bool may_unload(value_ref<context_type> k, const module_type &m) noexcept {
    RELOCO_UNSAFE("a plugin's name is a C string") { return k->pinned != m.descriptor->name; }
  }
};

namespace {

TEST(Plugin, LoadsAsTheSystemDefines) {
  kernel_modules kernel{shapes.as_span()};
  reloco::array<reloco::plugin_slot<kernel_tag>, 4> memory;
  {
    reloco::plugin_manager<kernel_tag> plugins(kernel, memory.as_span());
    const auto id = plugins.load("square");
    ASSERT_TRUE(id);
    EXPECT_EQ(plugins.interface_of<shape>()->area(), 49);
    EXPECT_TRUE(plugins.unload(*id));
  }
  EXPECT_EQ(std::exchange(kernel.log, ""), "map approve enter leave unmap ");
  {
    kernel.unsigned_name = "doubler";
    reloco::plugin_manager<kernel_tag> plugins(kernel, memory.as_span());
    EXPECT_EQ(plugins.load("doubler").error(), error::security_violation);
    EXPECT_EQ(plugins.last_failure().problem, plugin_problem::refused);
    EXPECT_EQ(plugins.size(), 0U);
  }
  EXPECT_EQ(std::exchange(kernel.log, ""), "map map approve enter approve unmap leave unmap ");
  {
    kernel.unsigned_name = "";
    kernel.pinned = "square";
    reloco::plugin_manager<kernel_tag> plugins(kernel, memory.as_span());
    const auto id = plugins.load("square");
    ASSERT_TRUE(id);
    EXPECT_EQ(plugins.unload(*id).error(), error::busy); // the system still uses it
  }
  EXPECT_EQ(kernel.log, "map approve enter leave unmap "); // the end of the manager is the end of all
}

} // namespace
