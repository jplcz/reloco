// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/metrics.hpp>

#include <string>
#include <vector>

namespace metrics_tests {

using reloco::error;
using reloco::metric_label;
using reloco::prometheus_writer;

std::string text(reloco::string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}
using buffer = reloco::array<char, 2048>;
std::string done(const prometheus_writer &w) {
  const auto r = w.finish();
  return r ? text(*r) : "error";
}

TEST(Metrics, CountersAndGauges) {
  const reloco::counter c;
  c.add();
  c.add(41);
  const reloco::gauge g;
  g.set(5);
  g.sub(7);
  {
    const reloco::gauge_guard one(g);
    EXPECT_EQ(g.value(), -1);
  }
  EXPECT_EQ(g.value(), -2);
  buffer room{};
  prometheus_writer w(room.as_span());
  w.counter("requests_total", "All of them.\nReally \\o/", c);
  w.gauge("level", "", g);
  EXPECT_EQ(done(w), "# HELP requests_total All of them.\\nReally \\\\o/\n# TYPE requests_total counter\n"
                     "requests_total 42\n# HELP level \n# TYPE level gauge\nlevel -2\n");
}

TEST(Metrics, LabelsAndFractions) {
  buffer room{};
  prometheus_writer w(room.as_span());
  const reloco::array<metric_label, 2> a{metric_label{"port", "80"}, metric_label{"path", "/\"x\"\n"}};
  const reloco::array<metric_label, 1> b{metric_label{"port", "81"}};
  w.gauge("t", "Temperature.", 2150, a.as_span(), 2);
  w.gauge("t", "Temperature.", -5, b.as_span(), 3);
  w.gauge("t", "Temperature.", 300, {}, 2);
  w.gauge("t", "Temperature.", -9223372036854775807LL - 1, {}, 18);
  EXPECT_EQ(done(w), "# HELP t Temperature.\n# TYPE t gauge\nt{port=\"80\",path=\"/\\\"x\\\"\\n\"} 21.5\n"
                     "t{port=\"81\"} -0.005\nt 3\nt -9.223372036854775808\n");
}

TEST(Metrics, Histogram) {
  static const reloco::histogram<> h;
  for (const std::uint64_t v : {1'000'000U, 2'000'000U, 40'000'000U, 3'000'000'000U}) {
    h.record(v);
  }
  buffer room{};
  prometheus_writer w(room.as_span());
  const reloco::array<std::uint64_t, 3> bounds{5'000'000, 10'000'000, 1'000'000'000};
  const reloco::array<metric_label, 1> l{metric_label{"m", "get"}};
  w.histogram("s", "Time.", h, bounds.as_span(), 9, l.as_span());
  const std::string got = done(w);
  EXPECT_NE(got.find("# TYPE s histogram\ns_bucket{m=\"get\",le=\"0.005\"} 2\ns_bucket{m=\"get\",le=\"0.01\"} 2\n"
                     "s_bucket{m=\"get\",le=\"1\"} 3\ns_bucket{m=\"get\",le=\"+Inf\"} 4\ns_sum{m=\"get\"} "),
            std::string::npos)
      << got;
  EXPECT_NE(got.find("s_count{m=\"get\"} 4\n"), std::string::npos);
  const std::size_t sum = got.find("s_sum{m=\"get\"} ");
  ASSERT_NE(sum, std::string::npos);
  EXPECT_NEAR(std::stod(got.substr(sum).substr(15)), 3.043, 3.043 / 32);
}

TEST(Metrics, Mistakes) {
  buffer room{};
  prometheus_writer w(room.as_span());
  w.counter("no spaces", "", std::uint64_t{1});
  EXPECT_EQ(w.finish().error(), error::invalid_argument);
  prometheus_writer small(room.as_span().first(20));
  small.counter("a", "", std::uint64_t{1});
  EXPECT_EQ(small.finish().error(), error::capacity_exceeded);
}

} // namespace metrics_tests
