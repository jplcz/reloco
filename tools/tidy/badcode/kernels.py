# SPDX-FileCopyrightText: 2026 Jarosław Pelczar
#
# SPDX-License-Identifier: BSD-2-Clause

"""Memory-error kernels for badcode.py.

Each kernel is a small piece of C++ that breaks a rule whose violation is a memory error, together with a fixed twin
that must run clean. Bodies are statement lists. Placeholders:

  {X}      the kernel's subject object (when the kernel has one). Contexts reach it in different ways: directly, through
           a reference or a pointer, through a helper returning a reference, or as a member of a local struct.
  @@       marks the statement that completes the error; the macro context wraps it.

`runtime` says whether ASan/UBSan is expected to catch the bad variant (and so must stay silent on the good one).
`checks` lists the reloco-tidy checks that should report it; any memory check reporting it counts as caught.
"""

from dataclasses import dataclass, field


@dataclass
class Kernel:
    name: str
    rule: str
    checks: list
    bad: list
    good: list
    subject: tuple = None  # (type, constructor arguments or None)
    headers: list = field(default_factory=list)
    prelude_bad: str = ""
    prelude_good: str = ""
    runtime: bool = True


MAKE_OWNED = ("reloco::unique_ptr<std::string> make_owned() {\n"
              "  auto made = reloco::unique_ptr<std::string>::try_create(40, 'x');\n  return std::move(*made);\n}\n")
MAKE_TEXT = ("reloco::string make_text() {\n"
             "  auto made = reloco::string::try_create(\"abcdefghijklmnopqrstuvwxyz0123456789\");\n"
             "  return std::move(*made);\n}\n")
MAKE_CACHE = ("reloco::lru_cache<int, std::string> make_cache() {\n"
              "  auto made = reloco::lru_cache<int, std::string>::try_create(1);\n  return std::move(*made);\n}\n")
NODE_LIST = ("struct list_node {\n  int value;\n  struct {\n    list_node *next = nullptr;\n"
             "    list_node **prev = nullptr;\n  } link;\n  explicit list_node(int v) : value(v) {}\n};\n"
             "using node_list = reloco::c_list<list_node, &list_node::link>;\n")

LINE_READER_BAD = ("struct line_reader {\n  std::string buf_;\n  int n_ = 0;\n"
                   "  std::optional<std::string_view> next() noexcept {\n    ++n_;\n"
                   "    buf_.assign(static_cast<std::size_t>(40 * n_), 'x');\n    return std::string_view(buf_);\n  }\n};\n"
                   "long first_char(const std::optional<std::string_view> &o) { return o->front(); }\n")
LINE_READER_GOOD = ("struct line_reader {\n  std::string buf_;\n  int n_ = 0;\n"
                    "  std::optional<std::string> next() noexcept {\n    ++n_;\n"
                    "    buf_.assign(static_cast<std::size_t>(40 * n_), 'x');\n    return buf_;\n  }\n};\n"
                    "long first_char(const std::optional<std::string> &o) { return o->front(); }\n")
CHUNK_WALK = ("template <typename T> struct chunk_walk {{\n  int left_ = 3;\n  std::optional<std::vector<T>> current_;\n"
              "  typename std::vector<T>::iterator it_{{}}, end_{{}};\n"
              "  std::optional<{item}> next() noexcept {{\n    for (;;) {{\n"
              "      if (current_ && it_ != end_)\n        return {take};\n"
              "      if (left_-- == 0)\n        return std::nullopt;\n"
              "      current_.emplace();\n      current_->emplace_back(40, static_cast<char>('a' + left_));\n"
              "      current_->emplace_back(40, static_cast<char>('A' + left_));\n"
              "      it_ = current_->begin();\n      end_ = current_->end();\n    }}\n  }}\n}};\n")
CHUNK_WALK_BAD = (CHUNK_WALK.format(item="std::reference_wrapper<T>", take="std::ref(*it_++)") +
                  "long len(const std::optional<std::reference_wrapper<std::string>> &o) {\n"
                  "  return static_cast<long>(o->get().size());\n}\n")
CHUNK_WALK_GOOD = (CHUNK_WALK.format(item="T", take="std::move(*it_++)") +
                   "long len(const std::optional<std::string> &o) { return static_cast<long>(o->size()); }\n")

MAKE_RC = ("reloco::rc<std::string> make_rc() {\n"
           "  auto made = reloco::try_create_rc<std::string>(40, 'x');\n  return std::move(*made);\n}\n")
MAKE_NODE = ("reloco::unique_ptr<list_node> make_node() {\n"
             "  auto made = reloco::unique_ptr<list_node>::try_create(1);\n  return std::move(*made);\n}\n")
MAKE_RC_TEXT = ("reloco::rc<reloco::string> make_rc_text() {\n"
                "  auto text = reloco::string::try_create(\"abcdefghijklmnopqrstuvwxyz0123456789\");\n"
                "  auto made = reloco::try_create_rc<reloco::string>(std::move(*text));\n  return std::move(*made);\n}\n")
ARENA = "reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};"

HEAP_MEMBER = "reloco::malloc_allocator<> heap_{reloco::default_allocator(), 64 * 1024};"
CACHE_PINNED = "  cache() = default;\n  cache(cache &&) = delete;\n  cache &operator=(cache &&) = delete;\n"
CACHE_BODY = ("  void init() noexcept {\n    v_.emplace(heap_.ref());\n"
              "    for (int i = 0; i < 8; ++i) (void)v_->try_push_back(i);\n  }\n"
              "  int first() const noexcept { return (*v_)[0]; }\n};\n")
CACHE_BAD = ("struct cache {\n" + CACHE_PINNED + "  std::optional<reloco::vector<int>> v_;\n  " + HEAP_MEMBER + "\n" +
             CACHE_BODY)
CACHE_GOOD = ("struct cache {\n" + CACHE_PINNED + "  " + HEAP_MEMBER + "\n  std::optional<reloco::vector<int>> v_;\n" +
              CACHE_BODY)
POOLED = ("struct pooled {{\n{pin}  reloco::arena_allocator arena_{{reloco::arena_allocator_context(1024)}};\n"
          "  reloco::vector<int> v_{{arena_.ref()}};\n}};\n")
NUMBERS_BAD = ("reloco::vector<int> make_numbers() noexcept {\n  " + ARENA + "\n"
               "  reloco::vector<int> v(arena.ref());\n  for (int i = 0; i < 8; ++i) (void)v.try_push_back(i);\n"
               "  return v;\n}\n")
NUMBERS_GOOD = ("reloco::vector<int> make_numbers(reloco::allocator_ref a) noexcept {\n"
                "  reloco::vector<int> v(a);\n  for (int i = 0; i < 8; ++i) (void)v.try_push_back(i);\n"
                "  return v;\n}\n")
FILL_BAD = ("void fill(std::optional<reloco::vector<int>> &out) noexcept {\n  " + ARENA + "\n"
            "  out.emplace(arena.ref());\n  for (int i = 0; i < 8; ++i) (void)out->try_push_back(i);\n}\n")
FILL_GOOD = ("void fill(std::optional<reloco::vector<int>> &out, reloco::allocator_ref a) noexcept {\n"
             "  out.emplace(a);\n  for (int i = 0; i < 8; ++i) (void)out->try_push_back(i);\n}\n")
MAKE_VEC = ("reloco::vector<int> make_vec(reloco::arena_allocator &a{bound}) noexcept {{\n"
            "  return reloco::vector<int>(a.ref());\n}}\n")
PICK = ("reloco::allocator_ref pick(reloco::arena_allocator &a RELOCO_LIFETIMEBOUND) noexcept {\n"
        "  return a.ref();\n}\n")
ARENA_KEEP_BAD = ["std::optional<reloco::vector<int>> keep;", "{", "  " + ARENA, "  keep.emplace({MAKE});",
                  "  for (int i = 0; i < 8; ++i) (void)keep->try_push_back(i);", "}", "@@sink((*keep)[0]);"]
ARENA_KEEP_GOOD = [ARENA, "std::optional<reloco::vector<int>> keep;", "keep.emplace({MAKE});",
                   "for (int i = 0; i < 8; ++i) (void)keep->try_push_back(i);", "sink((*keep)[0]);"]


def arena_keep(lines, make):
    return [line.replace("{MAKE}", make) for line in lines]


VEC = ("std::vector<int>", "1, 7")
STR = ("std::string", "40, 'x'")

KERNELS = [
    Kernel(
        "vector_ref_then_push",
        "a reference into a vector is used after push_back reallocated it",
        ["reloco-borrow-check"],
        bad=["int &r = {X}[0];", "@@for (int i = 0; i < 64; ++i) {X}.push_back(i);", "sink(r);"],
        good=["for (int i = 0; i < 64; ++i) {X}.push_back(i);", "int &r = {X}[0];", "sink(r);"],
        subject=VEC, headers=["vector"]),
    Kernel(
        "range_for_push",
        "a vector grows while a range-for iterates it",
        ["reloco-borrow-check", "reloco-iterator-invalidation"],
        bad=["for (int &e : {X}) {", "@@  if (e == 7) {X}.push_back(e + 1);", "}"],
        good=["int found = 0;", "for (int &e : {X}) {", "  if (e == 7) ++found;", "}",
              "for (int i = 0; i < found; ++i) {X}.push_back(8);"],
        subject=("std::vector<int>", "4, 7"), headers=["vector"]),
    Kernel(
        "iterator_after_clear",
        "an iterator is dereferenced after its container released the storage",
        ["reloco-borrow-check", "reloco-iterator-invalidation"],
        bad=["auto it = {X}.begin();", "@@{X}.clear();", "{X}.shrink_to_fit();", "sink(*it);"],
        good=["auto it = {X}.begin();", "sink(*it);", "{X}.clear();", "{X}.shrink_to_fit();"],
        subject=VEC, headers=["vector"]),
    Kernel(
        "string_view_then_assign",
        "a string_view is read after the string it views was reassigned",
        ["reloco-borrow-check"],
        bad=["std::string_view sv = {X};", "@@{X} = std::string(80, 'y');", "sink(static_cast<long>(sv[0]));"],
        good=["{X} = std::string(80, 'y');", "std::string_view sv = {X};", "sink(static_cast<long>(sv[0]));"],
        subject=STR, headers=["string", "string_view"]),
    Kernel(
        "span_then_resize",
        "a span is read after the vector it views was resized",
        ["reloco-borrow-check"],
        bad=["std::span<int> sp({X});", "@@{X}.resize(100);", "sink(sp[0]);"],
        good=["{X}.resize(100);", "std::span<int> sp({X});", "sink(sp[0]);"],
        subject=VEC, headers=["vector", "span"]),
    Kernel(
        "map_ref_then_erase",
        "a reference to a map value is used after the entry was erased",
        ["reloco-borrow-check"],
        bad=["{X}[1] = std::string(40, 'x');", "std::string &r = {X}[1];", "@@{X}.erase(1);",
             "sink(static_cast<long>(r.size()));"],
        good=["{X}[1] = std::string(40, 'x');", "std::string &r = {X}[1];", "sink(static_cast<long>(r.size()));",
              "{X}.erase(1);"],
        subject=("std::map<int, std::string>", None), headers=["map", "string"]),
    Kernel(
        "raw_get_then_reset",
        "a pointer from unique_ptr::get() is used after reset()",
        ["reloco-borrow-check"],
        bad=["std::string *raw = {X}.get();", "@@{X}.reset();", "sink(static_cast<long>(raw->size()));"],
        good=["std::string *raw = {X}.get();", "sink(static_cast<long>(raw->size()));", "{X}.reset();"],
        subject=("std::unique_ptr<std::string>", "std::make_unique<std::string>(40, 'x')"),
        headers=["memory", "string"]),
    Kernel(
        "unique_use_after_move",
        "a unique_ptr is dereferenced after being moved from",
        ["reloco-use-after-move"],
        bad=["std::unique_ptr<std::string> other = std::move({X});", "@@sink(static_cast<long>({X}->size()));"],
        good=["std::unique_ptr<std::string> other = std::move({X});", "sink(static_cast<long>(other->size()));"],
        subject=("std::unique_ptr<std::string>", "std::make_unique<std::string>(40, 'x')"),
        headers=["memory", "string"]),
    Kernel(
        "double_owner",
        "a second unique_ptr is built from another one's get(): double free",
        ["reloco-borrow-check", "reloco-lifetime-annotations"],
        bad=["@@std::unique_ptr<std::string> second({X}.get());", "sink(static_cast<long>(second->size()));"],
        good=["std::unique_ptr<std::string> second = std::move({X});", "sink(static_cast<long>(second->size()));"],
        subject=("std::unique_ptr<std::string>", "std::make_unique<std::string>(40, 'x')"),
        headers=["memory", "string"]),
    Kernel(
        "optional_emplace_self",
        "optional::emplace is given (part of) the value it destroys",
        ["reloco-aliased-arguments"],
        bad=["@@{X}.emplace(*{X});", "sink(static_cast<long>({X}->size()));"],
        good=["std::string copy = *{X};", "{X}.emplace(copy);", "sink(static_cast<long>({X}->size()));"],
        subject=("std::optional<std::string>", "std::string(40, 'x')"), headers=["optional", "string"]),
    Kernel(
        "aliased_push_all",
        "a function appends a vector to itself through two references",
        ["reloco-aliased-arguments"],
        bad=["@@push_all({X}, {X});"],
        good=["const std::vector<int> copy = {X};", "push_all({X}, copy);"],
        subject=("std::vector<int>", "4, 7"), headers=["vector"],
        prelude_bad="void push_all(std::vector<int> &dst, const std::vector<int> &src) {\n"
                    "  for (int v : src) dst.push_back(v);\n}\n",
        prelude_good="void push_all(std::vector<int> &dst, const std::vector<int> &src) {\n"
                     "  for (int v : src) dst.push_back(v);\n}\n"),
    Kernel(
        "lambda_capture_out_of_scope",
        "a lambda capturing a local by reference is called after the local's scope ended",
        ["reloco-borrow-check", "reloco-escaping-local"],
        bad=["std::function<long()> f;", "{", "  std::string s(40, 'x');",
             "  f = [&s]() { return static_cast<long>(s.size()); };", "}", "@@sink(f());"],
        good=["std::function<long()> f;", "{", "  std::string s(40, 'x');",
              "  f = [s]() { return static_cast<long>(s.size()); };", "}", "sink(f());"],
        headers=["functional", "string"]),
    Kernel(
        "lambda_returned_capturing_local",
        "a function returns a lambda that captures one of its locals by reference",
        ["reloco-escaping-local", "reloco-borrow-check"],
        bad=["@@sink(make_reader()());"],
        good=["sink(make_reader()());"],
        headers=["functional", "string"],
        prelude_bad="std::function<long()> make_reader() {\n  std::string s(40, 'x');\n"
                    "  return [&s]() { return static_cast<long>(s[0]); };\n}\n",
        prelude_good="std::function<long()> make_reader() {\n  std::string s(40, 'x');\n"
                     "  return [s]() { return static_cast<long>(s[0]); };\n}\n"),
    Kernel(
        "closure_invalidates_ref",
        "calling a lambda that grows a captured vector invalidates a reference into it",
        ["reloco-borrow-check"],
        bad=["auto grow = [&]() { for (int i = 0; i < 64; ++i) {X}.push_back(i); };", "int &r = {X}[0];", "@@grow();",
             "sink(r);"],
        good=["auto grow = [&]() { for (int i = 0; i < 64; ++i) {X}.push_back(i); };", "grow();", "int &r = {X}[0];",
              "sink(r);"],
        subject=VEC, headers=["vector"]),
    Kernel(
        "closure_moves_captured",
        "a lambda that refers to a captured owner is called after the owner was moved out",
        ["reloco-use-after-move", "reloco-borrow-check"],
        bad=["auto read = [&]() { return static_cast<long>({X}->size()); };",
             "std::unique_ptr<std::string> other = std::move({X});", "@@sink(read());"],
        good=["auto read = [&]() { return static_cast<long>({X}->size()); };", "sink(read());",
              "std::unique_ptr<std::string> other = std::move({X});"],
        subject=("std::unique_ptr<std::string>", "std::make_unique<std::string>(40, 'x')"),
        headers=["memory", "string"]),
    Kernel(
        "std_function_self_reset",
        "a callable stored in std::function clears that std::function while it runs",
        ["reloco-self-reset-callable"],
        bad=["std::function<long()> cb;", "cb = [&cb, s = std::string(40, 'x')]() {", "@@  cb = nullptr;",
             "  return static_cast<long>(s[0]);", "};", "sink(cb());"],
        good=["std::function<long()> cb;", "cb = [s = std::string(40, 'x')]() { return static_cast<long>(s[0]); };",
              "sink(cb());", "cb = nullptr;"],
        headers=["functional", "string"]),
    Kernel(
        "inplace_function_self_reset",
        "a callable stored in reloco::inplace_function resets it while it runs",
        ["reloco-self-reset-callable"],
        bad=["reloco::inplace_function<long(), 64> cb;", "cb = [&cb, s = std::string(40, 'x')]() noexcept {",
             "@@  cb.reset();", "  return static_cast<long>(s[0]);", "};", "sink(cb());"],
        good=["reloco::inplace_function<long(), 64> cb;",
              "cb = [s = std::string(40, 'x')]() noexcept { return static_cast<long>(s[0]); };", "sink(cb());",
              "cb.reset();"],
        headers=["string", "reloco/inplace_function.hpp"]),
    Kernel(
        "reference_member_dangles",
        "an object keeps a reference member to a temporary passed to its constructor",
        ["reloco-lifetime-annotations", "reloco-borrow-check"],
        bad=["holder h(std::string(40, 'x'));", "@@sink(static_cast<long>(h.s[0]));"],
        good=["const std::string text(40, 'x');", "holder h(text);", "sink(static_cast<long>(h.s[0]));"],
        headers=["string"],
        prelude_bad="struct holder {\n  const std::string &s;\n  explicit holder(const std::string &x) : s(x) {}\n};\n",
        prelude_good="struct holder {\n  const std::string &s;\n  explicit holder(const std::string &x) : s(x) {}\n};\n"),
    Kernel(
        "out_param_escapes_local",
        "a function stores the address of its local through an out-parameter",
        ["reloco-escaping-local"],
        bad=["int *p = nullptr;", "get_ptr(&p);", "@@sink(*p);"],
        good=["int *p = nullptr;", "get_ptr(&p);", "sink(*p);"],
        prelude_bad="void get_ptr(int **out) {\n  int x = 1;\n  *out = &x;\n}\n",
        prelude_good="void get_ptr(int **out) {\n  static int x = 1;\n  *out = &x;\n}\n"),
    Kernel(
        "range_for_over_temporary_member",
        "a range-for iterates a reference into a temporary that dies before the loop body runs",
        ["reloco-borrow-check", "reloco-lifetime-annotations"],
        bad=["long t = 0;", "@@for (int v : make_box().get()) t += v;", "sink(t);"],
        good=["long t = 0;", "const box b = make_box();", "for (int v : b.get()) t += v;", "sink(t);"],
        headers=["vector"],
        prelude_bad="struct box {\n  std::vector<int> items{1, 2, 3};\n"
                    "  const std::vector<int> &get() const [[clang::lifetimebound]] { return items; }\n};\nbox make_box() { return box{}; }\n",
        prelude_good="struct box {\n  std::vector<int> items{1, 2, 3};\n"
                     "  const std::vector<int> &get() const [[clang::lifetimebound]] { return items; }\n};\nbox make_box() { return box{}; }\n"),
    Kernel(
        "c_str_of_temporary",
        "a pointer from c_str() of a temporary string is used after the full expression",
        ["reloco-borrow-check", "reloco-lifetime-annotations"],
        bad=["const char *p = std::string(40, 'x').c_str();", "@@sink(p[0]);"],
        good=["const std::string s(40, 'x');", "const char *p = s.c_str();", "sink(p[0]);"],
        headers=["string"]),
    Kernel(
        "return_ref_to_local",
        "a function returns a reference to its local",
        ["reloco-escaping-local", "reloco-lifetime-annotations"],
        bad=["@@sink(static_cast<long>(name()[0]));"],
        good=["sink(static_cast<long>(name()[0]));"],
        headers=["string"],
        prelude_bad="const std::string &name() {\n  std::string s(40, 'x');\n  return s;\n}\n",
        prelude_good="const std::string &name() {\n  static const std::string s(40, 'x');\n  return s;\n}\n"),
    Kernel(
        "reloco_vector_ref_then_push",
        "a reference into a reloco::vector is used after try_push_back reallocated it",
        ["reloco-borrow-check"],
        bad=["(void){X}.try_push_back(7);", "int &r = {X}[0];",
             "@@for (int i = 0; i < 64; ++i) (void){X}.try_push_back(i);", "sink(r);"],
        good=["(void){X}.try_push_back(7);", "for (int i = 0; i < 64; ++i) (void){X}.try_push_back(i);",
              "int &r = {X}[0];", "sink(r);"],
        subject=("reloco::vector<int>", None), headers=["reloco/vector.hpp"]),
    Kernel(
        "reloco_span_then_grow",
        "a reloco::span is read after the reloco::vector it views grew",
        ["reloco-borrow-check"],
        bad=["(void){X}.try_push_back(7);", "reloco::span<int> sp({X});",
             "@@for (int i = 0; i < 64; ++i) (void){X}.try_push_back(i);", "sink(sp[0]);"],
        good=["(void){X}.try_push_back(7);", "for (int i = 0; i < 64; ++i) (void){X}.try_push_back(i);",
              "reloco::span<int> sp({X});", "sink(sp[0]);"],
        subject=("reloco::vector<int>", None), headers=["reloco/vector.hpp", "reloco/span.hpp"]),
    Kernel(
        "reloco_optional_emplace_self",
        "reloco::optional::emplace is given the value it destroys",
        ["reloco-aliased-arguments"],
        bad=["@@{X}.emplace(*{X});", "sink(static_cast<long>({X}->size()));"],
        good=["std::string copy = *{X};", "{X}.emplace(copy);", "sink(static_cast<long>({X}->size()));"],
        subject=("reloco::optional<std::string>", "std::string(40, 'x')"),
        headers=["string", "reloco/optional.hpp"]),
    Kernel(
        "reloco_inline_vector_ref_then_clear",
        "a reference into a reloco::inline_vector is used after clear() destroyed the element",
        ["reloco-borrow-check"],
        bad=["(void){X}.try_push_back(std::string(40, 'x'));", "std::string &r = {X}[0];", "@@{X}.clear();",
             "sink(static_cast<long>(r[0]));"],
        good=["(void){X}.try_push_back(std::string(40, 'x'));", "std::string &r = {X}[0];",
              "sink(static_cast<long>(r[0]));", "{X}.clear();"],
        subject=("reloco::inline_vector<std::string, 4>", None), headers=["string", "reloco/inline_vector.hpp"]),
    Kernel(
        "reloco_optional_ref_then_reset",
        "a reference to a reloco::optional's value is used after reset()",
        ["reloco-borrow-check"],
        bad=["std::string &r = *{X};", "@@{X}.reset();", "sink(static_cast<long>(r[0]));"],
        good=["std::string &r = *{X};", "sink(static_cast<long>(r[0]));", "{X}.reset();"],
        subject=("reloco::optional<std::string>", "std::string(40, 'x')"),
        headers=["string", "reloco/optional.hpp"]),
    Kernel(
        "reloco_variant_ref_then_assign",
        "a reference to a reloco::variant alternative is used after another alternative was assigned",
        ["reloco-borrow-check"],
        bad=["std::string &r = std::get<std::string>({X});", "@@{X} = 5;", "sink(static_cast<long>(r[0]));"],
        good=["std::string &r = std::get<std::string>({X});", "sink(static_cast<long>(r[0]));", "{X} = 5;"],
        subject=("reloco::variant<std::string, int>", "std::string(40, 'x')"),
        headers=["string", "reloco/variant.hpp"],
        runtime=False),  # the int overwrites the string in place: undefined, but invisible to ASan
    Kernel(
        "reloco_unique_get_then_reset",
        "a pointer from reloco::unique_ptr::get() is used after reset()",
        ["reloco-borrow-check"],
        bad=["std::string *raw = {X}.get();", "@@{X}.reset();", "sink(static_cast<long>(raw->size()));"],
        good=["std::string *raw = {X}.get();", "sink(static_cast<long>(raw->size()));", "{X}.reset();"],
        subject=("reloco::unique_ptr<std::string>", "make_owned()"),
        headers=["string", "utility", "reloco/unique_ptr.hpp"],
        prelude_bad=MAKE_OWNED, prelude_good=MAKE_OWNED),
    Kernel(
        "reloco_string_view_then_append",
        "a reloco::string_view is read after the reloco::string it views grew",
        ["reloco-borrow-check"],
        bad=["reloco::string_view sv = {X}.view();",
             "@@for (int i = 0; i < 8; ++i) (void){X}.try_append(\"abcdefghijklmnopqrstuvwxyz0123456789\");",
             "sink(sv[0]);"],
        good=["for (int i = 0; i < 8; ++i) (void){X}.try_append(\"abcdefghijklmnopqrstuvwxyz0123456789\");",
              "reloco::string_view sv = {X}.view();", "sink(sv[0]);"],
        subject=("reloco::string", "make_text()"), headers=["utility", "reloco/string.hpp"],
        prelude_bad=MAKE_TEXT, prelude_good=MAKE_TEXT),
    Kernel(
        "reloco_slot_map_lookup_then_insert",
        "a reference from reloco::slot_map::try_get is used after inserts reallocated the slots",
        ["reloco-borrow-check"],
        bad=["auto ins = {X}.try_insert(std::string(40, 'x'));", "auto got = {X}.try_get(*ins);",
             "std::string &r = got->get();",
             "@@for (int i = 0; i < 64; ++i) (void){X}.try_insert(std::string(40, 'y'));",
             "sink(static_cast<long>(r[0]));"],
        good=["auto ins = {X}.try_insert(std::string(40, 'x'));",
              "for (int i = 0; i < 64; ++i) (void){X}.try_insert(std::string(40, 'y'));",
              "auto got = {X}.try_get(*ins);", "std::string &r = got->get();", "sink(static_cast<long>(r[0]));"],
        subject=("reloco::slot_map<std::string>", None), headers=["string", "reloco/slot_map.hpp"]),
    Kernel(
        "reloco_lru_lookup_then_evict",
        "a reference from reloco::lru_cache::try_get is used after an insert evicted the entry",
        ["reloco-borrow-check"],
        bad=["(void){X}.try_put(1, std::string(40, 'x'));", "auto got = {X}.try_get(1);",
             "std::string &r = got->get();", "@@(void){X}.try_put(2, std::string(40, 'y'));",
             "sink(static_cast<long>(r[0]));"],
        good=["(void){X}.try_put(1, std::string(40, 'x'));", "auto got = {X}.try_get(1);",
              "std::string &r = got->get();", "sink(static_cast<long>(r[0]));",
              "(void){X}.try_put(2, std::string(40, 'y'));"],
        subject=("reloco::lru_cache<int, std::string>", "make_cache()"),
        headers=["string", "utility", "reloco/lru_cache.hpp"],
        prelude_bad=MAKE_CACHE, prelude_good=MAKE_CACHE,
        runtime=False),  # the evicted node's storage is reused for the new entry: invisible to ASan
    Kernel(
        "reloco_vec_deque_ref_then_push",
        "a reference into a reloco::vec_deque is used after pushes reallocated it",
        ["reloco-borrow-check"],
        bad=["(void){X}.try_push_back(std::string(40, 'x'));", "std::string &r = {X}[0];",
             "@@for (int i = 0; i < 64; ++i) (void){X}.try_push_back(std::string(40, 'y'));",
             "sink(static_cast<long>(r[0]));"],
        good=["(void){X}.try_push_back(std::string(40, 'x'));",
              "for (int i = 0; i < 64; ++i) (void){X}.try_push_back(std::string(40, 'y'));",
              "std::string &r = {X}[0];", "sink(static_cast<long>(r[0]));"],
        subject=("reloco::vec_deque<std::string>", None), headers=["string", "reloco/vec_deque.hpp"]),
    Kernel(
        "intrusive_node_dies_linked",
        "an intrusive list is walked after a node linked into it went out of scope",
        ["reloco-borrow-check"],
        bad=["{", "  list_node linked(1);", "  {X}.push_front(linked);", "}", "@@sink({X}.front()->value);"],
        good=["list_node linked(1);", "{X}.push_front(linked);", "sink({X}.front()->value);"],
        subject=("node_list", None), headers=["reloco/intrusive_c_list.hpp"],
        prelude_bad=NODE_LIST, prelude_good=NODE_LIST),
    Kernel(
        "view_field_outlives_storage",
        "a struct's span field is read after the vector it views went out of scope",
        ["reloco-borrow-check"],
        bad=["view_box b;", "{", "  reloco::vector<int> v;", "  for (int i = 0; i < 8; ++i) (void)v.try_push_back(i);",
             "  b.s = reloco::span<int>(v);", "}", "@@sink(b.s[0]);"],
        good=["reloco::vector<int> v;", "for (int i = 0; i < 8; ++i) (void)v.try_push_back(i);", "view_box b;",
              "b.s = reloco::span<int>(v);", "sink(b.s[0]);"],
        headers=["reloco/span.hpp", "reloco/vector.hpp"],
        prelude_bad="struct view_box {\n  reloco::span<int> s;\n};\n",
        prelude_good="struct view_box {\n  reloco::span<int> s;\n};\n"),
    Kernel(
        "lending_iterator_buffer",
        "an item next() returned is read after a later next() reallocated the iterator's buffer it views",
        ["reloco-lending-iterator"],
        bad=["auto first = {X}.next();", "auto second = {X}.next();", "@@sink(first_char(first) + first_char(second));"],
        good=["auto first = {X}.next();", "auto second = {X}.next();", "sink(first_char(first) + first_char(second));"],
        subject=("line_reader", None), headers=["optional", "string", "string_view"],
        prelude_bad=LINE_READER_BAD, prelude_good=LINE_READER_GOOD),
    Kernel(
        "lending_iterator_inner_range",
        "an item referring into the inner range an adaptor holds is read after the adaptor replaced that range",
        ["reloco-lending-iterator"],
        bad=["auto first = {X}.next();", "auto second = {X}.next();", "auto third = {X}.next();",
             "@@sink(len(first) + len(second) + len(third));"],
        good=["auto first = {X}.next();", "auto second = {X}.next();", "auto third = {X}.next();",
              "sink(len(first) + len(second) + len(third));"],
        subject=("chunk_walk<std::string>", None), headers=["functional", "optional", "string", "vector"],
        prelude_bad=CHUNK_WALK_BAD, prelude_good=CHUNK_WALK_GOOD),
    Kernel(
        "reloco_arena_outlives_container",
        "a reloco::vector allocated from an arena is read after the arena went out of scope",
        ["reloco-borrow-check"],
        bad=["std::optional<reloco::vector<int>> keep;", "{", "  " + ARENA, "  keep.emplace(arena.ref());",
             "  for (int i = 0; i < 8; ++i) (void)keep->try_push_back(i);", "}", "@@sink((*keep)[0]);"],
        good=[ARENA, "std::optional<reloco::vector<int>> keep;", "keep.emplace(arena.ref());",
              "for (int i = 0; i < 8; ++i) (void)keep->try_push_back(i);", "sink((*keep)[0]);"],
        headers=["optional", "reloco/arena_allocator.hpp", "reloco/vector.hpp"]),
    Kernel(
        "reloco_arena_release_under_container",
        "an arena releases its blocks while a reloco::vector allocated from it is still used",
        ["reloco-borrow-check"],
        bad=[ARENA, "reloco::vector<int> v(arena.ref());", "for (int i = 0; i < 8; ++i) (void)v.try_push_back(i);",
             "@@arena.context()->release();", "sink(v[0]);"],
        good=[ARENA, "{", "  reloco::vector<int> v(arena.ref());",
              "  for (int i = 0; i < 8; ++i) (void)v.try_push_back(i);", "  sink(v[0]);", "}",
              "arena.context()->release();"],
        headers=["reloco/arena_allocator.hpp", "reloco/vector.hpp"]),
    Kernel(
        "reloco_allocator_member_declared_after",
        "a member container allocates from an allocator member declared after it, which is destroyed first",
        ["reloco-member-order"],
        bad=["auto c = std::make_unique<cache>();", "c->init();", "@@sink(c->first());"],
        good=["auto c = std::make_unique<cache>();", "c->init();", "sink(c->first());"],
        headers=["memory", "optional", "reloco/malloc_allocator.hpp", "reloco/vector.hpp"],
        prelude_bad=CACHE_BAD, prelude_good=CACHE_GOOD),
    Kernel(
        "reloco_arena_moved_with_container",
        "an object holding an arena and a container allocating from it is moved; the container keeps the old arena",
        ["reloco-member-order"],
        bad=["auto a = std::make_unique<pooled>();", "(void)a->v_.try_push_back(1);", "pooled b = std::move(*a);",
             "a.reset();", "@@for (int i = 0; i < 64; ++i) (void)b.v_.try_push_back(i);", "sink(b.v_[0]);"],
        good=["auto a = std::make_unique<pooled>();", "(void)a->v_.try_push_back(1);",
              "for (int i = 0; i < 64; ++i) (void)a->v_.try_push_back(i);", "sink(a->v_[0]);"],
        headers=["memory", "utility", "reloco/arena_allocator.hpp", "reloco/vector.hpp"],
        prelude_bad=POOLED.format(pin=""),
        prelude_good=POOLED.format(pin="  pooled() = default;\n  pooled(pooled &&) = delete;\n"
                                       "  pooled &operator=(pooled &&) = delete;\n")),
    Kernel(
        "reloco_arena_returned_container",
        "a function returns a container allocated from its own local arena",
        ["reloco-escaping-local"],
        bad=["auto v = make_numbers();", "@@sink(v[0]);"],
        good=[ARENA, "auto v = make_numbers(arena.ref());", "sink(v[0]);"],
        headers=["reloco/arena_allocator.hpp", "reloco/vector.hpp"],
        prelude_bad=NUMBERS_BAD, prelude_good=NUMBERS_GOOD),
    Kernel(
        "reloco_arena_stored_through_param",
        "a function fills the caller's container from its own local arena",
        ["reloco-escaping-local"],
        bad=["std::optional<reloco::vector<int>> keep;", "fill(keep);", "@@sink((*keep)[0]);"],
        good=[ARENA, "std::optional<reloco::vector<int>> keep;", "fill(keep, arena.ref());", "sink((*keep)[0]);"],
        headers=["optional", "reloco/arena_allocator.hpp", "reloco/vector.hpp"],
        prelude_bad=FILL_BAD, prelude_good=FILL_GOOD),
    Kernel(
        "reloco_arena_factory_unannotated",
        "a factory returns a container allocating from its arena parameter without RELOCO_LIFETIMEBOUND, and the "
        "caller lets the arena die first",
        ["reloco-escaping-local"],
        bad=arena_keep(ARENA_KEEP_BAD, "make_vec(arena)"), good=arena_keep(ARENA_KEEP_GOOD, "make_vec(arena)"),
        headers=["optional", "reloco/arena_allocator.hpp", "reloco/vector.hpp"],
        prelude_bad=MAKE_VEC.format(bound=""), prelude_good=MAKE_VEC.format(bound=" RELOCO_LIFETIMEBOUND")),
    Kernel(
        "reloco_arena_handle_helper",
        "a container keeps a handle a helper returned for an arena that dies first",
        ["reloco-borrow-check"],
        bad=arena_keep(ARENA_KEEP_BAD, "pick(arena)"), good=arena_keep(ARENA_KEEP_GOOD, "pick(arena)"),
        headers=["optional", "reloco/arena_allocator.hpp", "reloco/vector.hpp"],
        prelude_bad=PICK, prelude_good=PICK),
    Kernel(
        "reloco_rc_deref_then_reset",
        "a reference to a reloco::rc's value is used after the last owner reset it",
        ["reloco-borrow-check"],
        bad=["{X} = make_rc();", "const std::string &r = *{X};", "@@{X}.reset();", "sink(static_cast<long>(r[0]));"],
        good=["{X} = make_rc();", "const std::string &r = *{X};", "sink(static_cast<long>(r[0]));", "{X}.reset();"],
        subject=("reloco::rc<std::string>", None), headers=["string", "utility", "reloco/rc.hpp"],
        prelude_bad=MAKE_RC, prelude_good=MAKE_RC),
    Kernel(
        "reloco_flat_map_lookup_then_insert",
        "a reference from reloco::flat_map::try_at is used after inserts reallocated the map",
        ["reloco-borrow-check"],
        bad=["(void){X}.try_insert(0, std::string(40, 'x'));", "auto got = {X}.try_at(0);",
             "std::string &r = got->get();",
             "@@for (int i = 1; i < 64; ++i) (void){X}.try_insert(i, std::string(40, 'y'));",
             "sink(static_cast<long>(r[0]));"],
        good=["(void){X}.try_insert(0, std::string(40, 'x'));",
              "for (int i = 1; i < 64; ++i) (void){X}.try_insert(i, std::string(40, 'y'));",
              "auto got = {X}.try_at(0);", "std::string &r = got->get();", "sink(static_cast<long>(r[0]));"],
        subject=("reloco::flat_map<int, std::string>", None), headers=["string", "reloco/flat_map.hpp"]),
    Kernel(
        "reloco_inplace_function_capture_out_of_scope",
        "a reloco::inplace_function capturing a local by reference is called after the local's scope ended",
        ["reloco-borrow-check", "reloco-escaping-local"],
        bad=["reloco::inplace_function<long()> f;", "{", "  std::string s(40, 'x');",
             "  f = [&s]() noexcept { return static_cast<long>(s.size()); };", "}", "@@sink(f());"],
        good=["reloco::inplace_function<long()> f;", "{", "  std::string s(40, 'x');",
              "  f = [n = s.size()]() noexcept { return static_cast<long>(n); };", "}", "sink(f());"],
        headers=["string", "reloco/inplace_function.hpp"]),
    Kernel(
        "intrusive_node_freed_linked",
        "an intrusive list is walked after a heap node linked into it was freed",
        ["reloco-borrow-check"],
        bad=["auto p = make_node();", "{X}.push_front(*p);", "@@p.reset();", "sink({X}.front()->value);"],
        good=["auto p = make_node();", "{X}.push_front(*p);", "sink({X}.front()->value);", "{X}.pop_front();",
              "p.reset();"],
        subject=("node_list", None), headers=["utility", "reloco/intrusive_c_list.hpp", "reloco/unique_ptr.hpp"],
        prelude_bad=NODE_LIST + MAKE_NODE, prelude_good=NODE_LIST + MAKE_NODE),
    Kernel(
        "reloco_rc_string_view_then_reset",
        "a reloco::string_view of a reloco::rc<reloco::string> is read after the last owner reset it",
        ["reloco-borrow-check"],
        bad=["{X} = make_rc_text();", "reloco::string_view v = *{X};", "@@{X}.reset();", "sink(v[0]);"],
        good=["{X} = make_rc_text();", "reloco::string_view v = *{X};", "sink(v[0]);", "{X}.reset();"],
        subject=("reloco::rc<reloco::string>", None),
        headers=["utility", "reloco/rc.hpp", "reloco/string.hpp", "reloco/string_view.hpp"],
        prelude_bad=MAKE_RC_TEXT, prelude_good=MAKE_RC_TEXT),
]
