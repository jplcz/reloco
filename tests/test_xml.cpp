// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// xml.hpp and xml_document.hpp: what is a document and what is none, by the rules of XML 1.0 and Namespaces in XML,
// what its text means, what the limits do, and that what the writer writes is read as the same.

#include <gtest/gtest.h>

#include <reloco/measured_allocator.hpp>
#include <reloco/xml.hpp>
#include <reloco/xml_document.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::string_view;
using reloco::xml_document;
using reloco::xml_kind;
using reloco::xml_limits;
using reloco::xml_reader;
using reloco::xml_writer;

std::string str(string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}
std::string str(const reloco::xml_text &t) {
  std::string out;
  t.each_piece([&out](string_view piece) {
    out += str(piece);
    return true;
  });
  EXPECT_EQ(out.size(), t.size());
  EXPECT_TRUE(t == string_view(out));
  return out;
}
std::string str(const reloco::xml_name &n) {
  const std::string space = str(n.space);
  return (space.empty() ? "" : "{" + space + "}") + str(n.local);
}

/** All pieces of a document in one line, or the error and where it is. */
std::string pieces(const std::string &text, xml_limits limits = {}) {
  xml_reader r(text, reloco::default_allocator(), limits);
  std::string out;
  for (;;) {
    const auto n = r.next();
    if (!n) {
      EXPECT_FALSE(r.next().has_value());
      return "error " + std::to_string(static_cast<int>(n.error())) + " at " + std::to_string(r.offset());
    }
    switch (n->kind) {
    case xml_kind::end:
      return out;
    case xml_kind::start_element:
      out += "<" + str(n->name);
      for (const auto &a : r.attributes()) {
        out += " " + str(a.name) + "=[" + str(a.value) + "]";
      }
      out += ">";
      break;
    case xml_kind::end_element:
      out += "</" + str(n->name) + ">";
      break;
    case xml_kind::text:
      out += n->cdata ? "C[" + str(n->text) + "]" : "[" + str(n->text) + "]";
      break;
    case xml_kind::comment:
      out += "#[" + str(n->text) + "]";
      break;
    case xml_kind::instruction:
      out += "?" + str(n->name) + "[" + str(n->text) + "]";
      break;
    }
  }
}
std::string bad(std::size_t at, error e = error::bad_message) {
  return "error " + std::to_string(static_cast<int>(e)) + " at " + std::to_string(at);
}
bool is_good(const std::string &text) { return pieces(text).find("error") == std::string::npos; }

TEST(Xml, Pieces) {
  EXPECT_EQ(pieces("<a/>"), "<a></a>");
  EXPECT_EQ(pieces("<a b='1' c = \"2\" ><d/>x</a >"), "<a b=[1] c=[2]><d></d>[x]</a>");
  EXPECT_EQ(
      pieces("\xEF\xBB\xBF<?xml version='1.0' encoding=\"utf-8\" standalone='no' ?>\n<!-- c -->\n<a/>\n<?p  q?>\n"),
      "#[ c ]<a></a>?p[q]");
  EXPECT_EQ(pieces("<a>1<!--2-->3<![CDATA[<4>]]>5<?six?></a>"), "<a>[1]#[2][3]C[<4>][5]?six[]</a>");
  EXPECT_EQ(pieces("<\xC3\xA9\xE4\xBD\xA0-1.2/>"), "<\xC3\xA9\xE4\xBD\xA0-1.2></\xC3\xA9\xE4\xBD\xA0-1.2>");
}

TEST(Xml, TextMeansWhatTheStandardSays) {
  EXPECT_EQ(pieces("<a>&lt;&gt;&amp;&apos;&quot;&#65;&#x20AC;&#x1F600;</a>"),
            "<a>[<>&'\"A\xE2\x82\xAC\xF0\x9F\x98\x80]</a>");
  EXPECT_EQ(pieces("<a>1\r\n2\r3\n4&#13;5</a>"), "<a>[1\n2\n3\n4\r5]</a>");
  EXPECT_EQ(pieces("<a><![CDATA[1\r\n2\r&lt;]]></a>"), "<a>C[1\n2\n&lt;]</a>");
  // White space in a value is spaces, unless it was written as a number.
  EXPECT_EQ(pieces("<a b='1\r\n2\t3\n4&#10;5&lt;'/>"), "<a b=[1 2 3 4\n5<]></a>");
  EXPECT_EQ(pieces("<a>\x7F]]&gt;></a>"), "<a>[\x7F]]>>]</a>");
}

TEST(Xml, WhatIsNoDocument) {
  for (const std::string &text : std::vector<std::string>{"",
                                                          " ",
                                                          "x",
                                                          "<a>",
                                                          "<a></b>",
                                                          "<a/><b/>",
                                                          "<a/>x",
                                                          "x<a/>",
                                                          "</a>",
                                                          "<a",
                                                          "<a b/>",
                                                          "<a b=1/>",
                                                          "<a b='1'c='2'/>",
                                                          "<a b='1' b='2'/>",
                                                          "<a b='<'/>",
                                                          "<a b='1/>",
                                                          "<a>&</a>",
                                                          "<a>&lt</a>",
                                                          "<a>&nbsp;</a>",
                                                          "<a>&#;</a>",
                                                          "<a>&#x;</a>",
                                                          "<a>&#0;</a>",
                                                          "<a>&#xD800;</a>",
                                                          "<a>&#x110000;</a>",
                                                          "<a>&#99999999999999999999;</a>",
                                                          "<a>&#X41;</a>",
                                                          "<a>&#1;</a>",
                                                          "<a>\x01</a>",
                                                          "<a>]]></a>",
                                                          "<a>\xFF</a>",
                                                          "<a>\xEF\xBF\xBF</a>",
                                                          "<a>\xC0\x80</a>",
                                                          "<!-- -- --><a/>",
                                                          "<!-- --->",
                                                          "<!--><a/>",
                                                          "<a><!-- </a>",
                                                          "<?xml?><a/>",
                                                          " <?xml version='1.0'?><a/>",
                                                          "<?xml version='2.0'?><a/>",
                                                          "<?xml version='1.'?><a/>",
                                                          "<?xml encoding='utf-8'?><a/>",
                                                          "<?xml version='1.0' standalone='maybe'?><a/>",
                                                          "<?xml version='1.0' standalone='yes' encoding='utf-8'?><a/>",
                                                          "<?xml version='1.0'encoding='utf-8'?><a/>",
                                                          "<?XML ?><a/>",
                                                          "<?a:b?><a/>",
                                                          "<? p?><a/>",
                                                          "<a><?p</a>",
                                                          "< a/>",
                                                          "<1/>",
                                                          "<-a/>",
                                                          "<a/ >",
                                                          "<a></a b='1'>",
                                                          "<![CDATA[x]]><a/>",
                                                          "<a><![CDATA[x</a>",
                                                          "<a><![cdata[x]]></a>",
                                                          "<a/><!DOCTYPE a>",
                                                          "<!DOCTYPE a><!DOCTYPE a><a/>",
                                                          "<!DOCTYPE><a/>",
                                                          "<!doctype a><a/>",
                                                          "<!DOCTYPE a PUBLIC 'x'><a/>",
                                                          "<!DOCTYPE a PUBLIC '{' 'x'><a/>",
                                                          "<!DOCTYPE a SYSTEM><a/>",
                                                          "<!DOCTYPE a 'x'><a/>",
                                                          "<a\xC2\xA0/>",
                                                          "<a>\xED\xA0\x80</a>"}) {
    EXPECT_FALSE(is_good(text)) << text;
  }
  EXPECT_EQ(pieces("<a>\n<b></c></a>"), bad(7));
  EXPECT_EQ(pieces("<a>&oops;</a>"), bad(3));
}

TEST(Xml, Namespaces) {
  EXPECT_EQ(pieces("<a xmlns='u'><b/><c xmlns=''/><p:d xmlns:p='v' p:x='1' x='2'/></a>"),
            "<{u}a><{u}b></{u}b><c></c><{v}d {v}x=[1] x=[2]></{v}d></{u}a>");
  // The end of an element is the end of its declarations, and a declaration may come after its use.
  EXPECT_EQ(pieces("<a><p:b xmlns:p='u'/><p:b/></a>"), bad(21));
  EXPECT_EQ(pieces("<p:a p:b='' xmlns:p='u&amp;v'/>"), "<{u&v}a {u&v}b=[]></{u&v}a>");
  EXPECT_EQ(pieces("<a xml:lang='pl'/>"), "<a {http://www.w3.org/XML/1998/namespace}lang=[pl]></a>");
  for (const std::string &text : std::vector<std::string>{
           "<p:a/>", "<a p:b='1'/>", "<a:b:c xmlns:a='u'/>", "<:a/>", "<a:/>", "<a xmlns:p=''/>",
           "<a xmlns:xmlns='u'/>", "<a xmlns:xml='u'/>", "<a xmlns:p='http://www.w3.org/XML/1998/namespace'/>",
           "<a xmlns='http://www.w3.org/2000/xmlns/'/>", "<a xmlns:p='u' xmlns:p='v'/>", "<xmlns:a/>",
           "<a xmlns:p='u' xmlns:q='u' p:x='1' q:x='2'/>",
           "<a xmlns:p='&#117;v' xmlns:q='u&#118;' p:x='1' q:x='2'/>"}) { // the same, written in two ways
    EXPECT_FALSE(is_good(text)) << text;
  }
  EXPECT_TRUE(is_good("<a xmlns:xml='http://www.w3.org/XML/1998/namespace'/>"));
  EXPECT_TRUE(is_good("<a xmlns:p='u' xmlns:q='v' p:x='1' q:x='2' x='3'/>"));

  xml_reader r("<a xmlns='u' xmlns:p='v'><b t='p:c'/></a>");
  ASSERT_TRUE(r.next_child(0));
  ASSERT_EQ(r.declarations().size(), 2U);
  EXPECT_EQ(r.declarations()[1].prefix, "p");
  ASSERT_TRUE(r.next_child(1));
  EXPECT_TRUE(r.declarations().empty());
  ASSERT_TRUE(r.find_namespace("p").has_value());
  EXPECT_TRUE(*r.find_namespace("p") == "v");
  EXPECT_TRUE(*r.find_namespace("") == "u");
  EXPECT_FALSE(r.find_namespace("q").has_value());
}

TEST(Xml, NumbersOfNamespaces) {
  // Equal numbers are equal namespaces, however these are written, so that no addresses are compared for each pair of
  // attributes: with long ones, that took seconds for 1 MB.
  xml_reader r(
      "<a xmlns='u' xmlns:p='v' xmlns:q='&#118;' xmlns:r='w'><b xmlns='v' xml:x='' xmlns:s='u' xmlns:t=' '/></a>");
  ASSERT_TRUE(r.next_child(0));
  const auto number_in = [](const xml_reader &in, std::size_t i) { return in.declarations()[i].space_number; };
  ASSERT_EQ(r.declarations().size(), 4U);
  EXPECT_EQ(number_in(r, 0), 2U);
  EXPECT_EQ(number_in(r, 1), 3U);
  EXPECT_EQ(number_in(r, 2), 3U);
  EXPECT_EQ(number_in(r, 3), 4U);
  const auto b = r.next_child(1);
  ASSERT_TRUE(b && *b);
  EXPECT_EQ((*b)->name.space_number, 3U);
  EXPECT_EQ(number_in(r, 1), 2U);
  EXPECT_EQ(number_in(r, 2), 5U);
  ASSERT_EQ(r.attributes().size(), 1U);
  EXPECT_EQ(r.attributes()[0].name.space_number, 1U);

  // The tree keeps each of them once, and finds them all.
  const auto doc =
      xml_document::try_parse("<a xmlns:p='1'><p:b xmlns:q='1'/><p:b xmlns:q='2' q:x='3'/><c xmlns='2'/></a>");
  ASSERT_TRUE(doc.has_value());
  EXPECT_TRUE(doc->root().child("1", "b").has_value());
  EXPECT_EQ(doc->root().first_child()->next()->attribute("2", "x"), string_view("3"));
  EXPECT_TRUE(doc->root().child("2", "c").has_value());
}

TEST(Xml, NothingIsExpandedOrFetched) {
  const error no = error::unsupported_operation;
  EXPECT_EQ(pieces("<!DOCTYPE a [<!ENTITY x 'y'>]><a>&x;</a>"), bad(12, no));
  EXPECT_EQ(pieces("<!DOCTYPE a SYSTEM 'a.dtd' [ ]><a/>"), bad(27, no));
  EXPECT_EQ(pieces("<!DOCTYPE a SYSTEM 'a.dtd'><a>&x;</a>"), bad(30, no));
  EXPECT_EQ(pieces("<!DOCTYPE a><a/>"), "<a></a>");
  const std::string plist =
      "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" 'http://www.apple.com/x.dtd' ><plist/>";
  xml_reader r(plist);
  EXPECT_TRUE(r.finish());
  ASSERT_TRUE(r.doctype().has_value());
  EXPECT_EQ(r.doctype()->name, "plist");
  EXPECT_EQ(r.doctype()->public_id, "-//Apple//DTD PLIST 1.0//EN");
  EXPECT_EQ(r.doctype()->system_id, "http://www.apple.com/x.dtd");

  const std::string latin = "<?xml version='1.0' encoding='iso-8859-2'?><a/>";
  EXPECT_EQ(pieces(latin).substr(0, 8), bad(0, no).substr(0, 8));
  xml_limits limits;
  limits.any_encoding = true;
  EXPECT_EQ(pieces(latin, limits), "<a></a>");
}

TEST(Xml, LimitsAndMemory) {
  xml_limits limits;
  limits.max_depth = 3;
  limits.max_attributes = 2;
  limits.max_namespaces = 2;
  const error much = error::capacity_exceeded;
  EXPECT_EQ(pieces("<a><b><c/></b></a>", limits).find("error"), std::string::npos);
  EXPECT_EQ(pieces("<a><b><c><d/></c></b></a>", limits), bad(9, much));
  EXPECT_EQ(pieces("<a x='1' y='2'/>", limits).find("error"), std::string::npos);
  EXPECT_EQ(pieces("<a x='1' y='2' z='3'/>", limits).substr(0, 9), bad(0, much).substr(0, 9));
  EXPECT_EQ(pieces("<a xmlns='1'><b xmlns='2'/><b xmlns='3'/></a>", limits).find("error"), std::string::npos);
  EXPECT_EQ(pieces("<a xmlns='1'><b xmlns='2'><c xmlns='3'/></b></a>", limits).substr(0, 9), bad(0, much).substr(0, 9));

  // Very deep: no recursion, and the memory is as large as the limit allows.
  std::string deep;
  for (int i = 0; i < 200000; ++i) {
    deep += "<a>";
  }
  EXPECT_EQ(pieces(deep), bad(3U * 256U, much));
  for (int i = 0; i < 200000; ++i) {
    deep += "</a>";
  }
  limits.max_depth = 200000;
  const auto doc = xml_document::try_parse(deep, reloco::default_allocator(), limits);
  ASSERT_TRUE(doc.has_value());
  EXPECT_EQ(doc->size(), 200000U);

  // Wherever memory runs out, it is an error.
  const std::string text = "<a xmlns:p='u' x='1' y='2'><p:b>text</p:b><p:b>text</p:b></a>";
  bool done = false;
  for (std::size_t most = 0; most < 4000 && !done; most += 8) {
    reloco::measured_allocator memory("xml", reloco::default_allocator(), most);
    const auto r = xml_document::try_parse(text, memory.ref());
    done = r.has_value();
    EXPECT_TRUE(done || r.error() == error::allocation_failed) << most;
  }
  EXPECT_TRUE(done);
}

TEST(Xml, ReadingWhatIsWanted) {
  xml_reader r("<menu>\n <dish price='7'><x><dish/></x><name>Soup &amp; <b>bread</b></name></dish>\n <note/>\n <dish "
               "price='9'/>\n"
               "</menu>\n");
  auto menu = r.next_child(0);
  ASSERT_TRUE(menu && *menu);
  std::string seen;
  for (;;) {
    const auto item = r.next_child(1);
    ASSERT_TRUE(item.has_value());
    if (!*item) {
      break;
    }
    seen += str((*item)->name);
    if (const auto price = r.attribute("price")) {
      seen += str(*price);
    }
    EXPECT_FALSE(r.attribute("cost").has_value());
    const auto name = r.next_child(2);
    ASSERT_TRUE(name.has_value());
    if (*name && (*name)->name.is("x")) {
      const auto second = r.next_child(2);
      ASSERT_TRUE(second && *second);
      reloco::string text;
      ASSERT_TRUE(r.try_text(text));
      seen += "(" + str(text.view()) + ")";
    }
    seen += ";";
  }
  EXPECT_EQ(seen, "dish7(Soup & bread);note;dish9;");
  EXPECT_EQ(r.depth(), 0U);
  const auto more = r.next_child(0);
  EXPECT_TRUE(more && !*more);
  EXPECT_TRUE(r.finish());
  EXPECT_EQ(r.line(), 6U);

  xml_reader s("<a><b><c/>1</b>2</a>");
  EXPECT_EQ(s.next_child(1).error(), error::invalid_state); // the root comes first
  ASSERT_TRUE(s.next_child(0));
  ASSERT_TRUE(s.next_child(1));
  ASSERT_TRUE(s.skip());
  const auto two = s.next();
  ASSERT_TRUE(two && two->kind == xml_kind::text);
  EXPECT_EQ(str(two->text), "2");
  EXPECT_FALSE(two->text.blank());
  EXPECT_EQ(two->depth, 1U);

  xml_reader wrong("<a><b></a>");
  ASSERT_TRUE(wrong.next_child(0));
  ASSERT_TRUE(wrong.next_child(1));
  EXPECT_FALSE(wrong.next_child(1));
  EXPECT_FALSE(wrong.next_child(0));
  EXPECT_FALSE(wrong.skip());
  EXPECT_FALSE(wrong.finish());
}

TEST(Xml, CopiesOfText) {
  xml_reader r("<a>1&lt;2</a>");
  ASSERT_TRUE(r.next());
  const auto t = r.next();
  ASSERT_TRUE(t.has_value());
  EXPECT_FALSE(t->text.plain().has_value());
  EXPECT_EQ(t->text.raw(), "1&lt;2");
  reloco::array<char, 3> room{};
  const auto n = t->text.copy_to(room.as_span());
  ASSERT_TRUE(n.has_value());
  EXPECT_EQ(*n, 3U);
  EXPECT_EQ(string_view(room.as_span()), "1<2");
  EXPECT_EQ(t->text.copy_to(room.as_span().first(2)).error(), error::out_of_bounds);
  EXPECT_FALSE(t->text == "1<");
  EXPECT_FALSE(t->text == "1<22");
}

TEST(XmlDocument, Tree) {
  const auto doc = xml_document::try_parse(
      "<net xmlns:x='u'><host name='a&amp;b' x:id='1'><port>80</port><port>81</port></host><!-- no --><x:host/>"
      "<host name='c'>t<port>&#56;2</port>u<![CDATA[<v>]]></host></net>");
  ASSERT_TRUE(doc.has_value());
  const auto root = doc->root();
  EXPECT_EQ(root.name(), "net");
  EXPECT_FALSE(root.parent().has_value());
  EXPECT_FALSE(root.next().has_value());
  EXPECT_EQ(doc->size(), 7U);
  std::string seen;
  for (const auto host : root.children("host")) {
    seen += str(*host.attribute("name")) + ":";
    for (const auto port : host.children()) {
      seen += str(port.text()) + ",";
      EXPECT_TRUE(port.parent() == host);
    }
  }
  EXPECT_EQ(seen, "a&b:80,81,c:82,");
  EXPECT_EQ(root.text(), "8081t82u<v>");
  ASSERT_TRUE(root.child("u", "host").has_value());
  EXPECT_EQ(root.child("u", "host")->prefix(), "x");
  EXPECT_EQ(root.child("u", "host")->space(), "u");
  EXPECT_TRUE(root.child("u", "host")->children().empty());
  EXPECT_FALSE(root.child("u", "net").has_value());
  ASSERT_TRUE(root.find("host/port").has_value());
  EXPECT_EQ(root.find("host/port")->text(), "80");
  EXPECT_FALSE(root.find("host//port").has_value());
  EXPECT_FALSE(root.find("host/name").has_value());
  const auto host = root.child("host");
  ASSERT_TRUE(host.has_value());
  EXPECT_EQ(*host->attribute("u", "id"), "1");
  EXPECT_FALSE(host->attribute("id").has_value());
  ASSERT_EQ(host->attribute_count(), 2U);
  EXPECT_EQ(host->attribute_at(1).space, "u");
  EXPECT_EQ(host->attribute_at(0).value, "a&b");

  std::size_t offset = 0;
  EXPECT_EQ(xml_document::try_parse("<a><b></a>", reloco::default_allocator(), {}, offset).error(), error::bad_message);
  EXPECT_EQ(offset, 6U);
}

/** What @p f writes, or its error. */
template <typename F> std::string written(F f, int indent = -1) {
  reloco::string out;
  reloco::string_sink sink(out);
  xml_writer w(sink, reloco::default_allocator(), indent);
  f(w);
  const auto r = w.finish();
  return r ? str(out.view()) : "error " + std::to_string(static_cast<int>(r.error()));
}

TEST(XmlWriter, Writes) {
  const auto f = [](xml_writer &w) {
    w.declaration().comment(" c ").begin("a").attribute("x", 7).attribute("y", "<\"&\n\t\r'>").attribute("z", true);
    w.element("b", "1 < 2").begin("c").end().begin("d").text("t").element("e", -5).text("]]>").end();
    w.instruction("p", "q").end();
  };
  EXPECT_EQ(written(f),
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?><!-- c --><a x=\"7\" y=\"&lt;&quot;&amp;&#10;&#9;&#13;'&gt;\" "
            "z=\"true\"><b>1 &lt; 2</b><c/><d>t<e>-5</e>]]&gt;</d><?p q?></a>");
  EXPECT_EQ(
      written(f, 2),
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!-- c -->\n<a x=\"7\" y=\"&lt;&quot;&amp;&#10;&#9;&#13;'&gt;\" "
      "z=\"true\">\n  <b>1 &lt; 2</b>\n  <c/>\n  <d>t<e>-5</e>]]&gt;</d>\n  <?p q?>\n</a>");
  EXPECT_EQ(written([](xml_writer &w) { w.element("a", std::numeric_limits<std::int64_t>::min()); }),
            "<a>-9223372036854775808</a>");
  EXPECT_EQ(written([](xml_writer &w) { w.element("a", std::numeric_limits<std::uint64_t>::max()); }),
            "<a>18446744073709551615</a>");
}

TEST(XmlWriter, RefusesWhatIsWrong) {
  const std::string state = "error " + std::to_string(static_cast<int>(error::invalid_state));
  const std::string argument = "error " + std::to_string(static_cast<int>(error::invalid_argument));
  EXPECT_EQ(written([](xml_writer &) {}), state);
  EXPECT_EQ(written([](xml_writer &w) { w.begin("a"); }), state);
  EXPECT_EQ(written([](xml_writer &w) { w.begin("a").end().end(); }), state);
  EXPECT_EQ(written([](xml_writer &w) { w.element("a", "").element("b", ""); }), state);
  EXPECT_EQ(written([](xml_writer &w) { w.text("x"); }), state);
  EXPECT_EQ(written([](xml_writer &w) { w.begin("a").text("x").attribute("b", "c").end(); }), state);
  EXPECT_EQ(written([](xml_writer &w) { w.begin("a").end().declaration(); }), state);
  for (const char *name : {"", "1", "a b", "a:", ":a", "a:b:c", "a>", "\xFF"}) {
    EXPECT_EQ(written([name](xml_writer &w) { w.begin(name).end(); }), argument) << name;
    EXPECT_EQ(written([name](xml_writer &w) { w.begin("a").attribute(name, "").end(); }), argument) << name;
  }
  EXPECT_EQ(
      written([](xml_writer &w) { w.begin("a").attribute("bc", "").attribute("b", "").attribute("bc", "").end(); }),
      argument);
  EXPECT_EQ(written([](xml_writer &w) { w.element("a", string_view("\0", 1)); }), argument);
  EXPECT_EQ(written([](xml_writer &w) { w.element("a", "\xEF\xBF\xBE"); }), argument);
  EXPECT_EQ(written([](xml_writer &w) { w.element("a", "").comment("a--b"); }), argument);
  EXPECT_EQ(written([](xml_writer &w) { w.element("a", "").comment("a-"); }), argument);
  EXPECT_EQ(written([](xml_writer &w) { w.element("a", "").instruction("xMl"); }), argument);
  EXPECT_EQ(written([](xml_writer &w) { w.element("a", "").instruction("a", "b?>"); }), argument);
}

} // namespace
