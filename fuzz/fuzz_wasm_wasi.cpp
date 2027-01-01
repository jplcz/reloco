// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// wasm_wasi.hpp.
//
// Input: [how the host behaves] then calls: [function] [8 bytes for each argument, where two bytes say what is near:
// numbers as they are, or addresses near the end of memory], and at last what is in the memory.
// Checked: whatever a program asks for, it gets an answer that WASI has, or waits; nothing outside its memory and its
// files is read or written; and the host gets only what lies in the memory.

#include "fuzz_common.hpp"

#include "../tests/wasi_module.hpp"

#include <reloco/wasm_wasi.hpp>

#include <vector>

namespace {
using reloco::error;
using reloco::result;
using reloco::span;
namespace wasm = reloco::wasm;
namespace wasi = reloco::wasm::wasi;

struct host {
  unsigned behaves;
  unsigned calls{0};
  std::uint64_t time{1000};
  std::uint64_t sum{0};

  [[nodiscard]] bool fails() noexcept { return (behaves & 1U) != 0 && ++calls % 3U == 0; }
  result<std::size_t> write(unsigned stream, span<const std::byte> b) noexcept {
    RELOCO_FUZZ_CHECK(stream == 1 || stream == 2);
    RELOCO_FUZZ_CHECK(!b.empty() && b.size() <= 65536);
    for (const std::byte x : b) { // all of it can be read
      sum += std::to_integer<std::uint64_t>(x);
    }
    if (fails()) {
      return reloco::unexpected((behaves & 2U) != 0 ? error::try_again : error::io_error);
    }
    return (behaves & 4U) != 0 ? b.size() / 2U : b.size();
  }
  result<std::size_t> read(span<std::byte> b) noexcept {
    b.fill(std::byte{1});
    if (fails()) {
      return reloco::unexpected(error::try_again);
    }
    return (behaves & 8U) != 0 ? b.size() + 5U : b.size() / 2U; // more than there is: not believed
  }
  result<void> random(span<std::byte> b) noexcept {
    b.fill(std::byte{7});
    return {};
  }
  std::uint64_t now(wasi::clock) noexcept { return time += 1000; }
};
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  static const std::vector<std::byte> code = wasi_module::make();
  reloco_fuzz::input in(data, size);
  host h{in.take_byte()};
  const unsigned count = in.take_byte() % 16U;
  std::vector<std::vector<std::uint64_t>> calls;
  std::vector<std::size_t> which;
  for (unsigned n = 0; n < count; ++n) {
    which.push_back(in.take_byte() % wasi::functions.size());
    std::vector<std::uint64_t> with;
    for (std::size_t a = wasi::functions[which.back()].signature.find('>'); a-- != 0;) {
      const unsigned near = in.take_byte();
      const std::uint64_t v = in.take_u16();
      with.push_back(near % 4U == 0 ? v : near % 4U == 1 ? v % 8U : near % 4U == 2 ? 65536U - v % 128U : ~(v % 256U));
    }
    calls.push_back(with);
  }
  std::vector<std::byte> memory(65536);
  const span<const std::byte> rest = in.bytes();
  for (std::size_t i = 0; i < rest.size() && i < memory.size(); ++i) {
    memory.at(i) = rest[i];
  }
  std::vector<std::uint64_t> notes(1000);
  const auto program = wasm::program::load(span<const std::byte>(code), span<std::uint64_t>(notes));
  RELOCO_FUZZ_CHECK(program.has_value());
  std::vector<std::uint64_t> words(static_cast<std::size_t>(program->words_for(100)));
  auto run = wasm::instance::make(*program, {wasi::functions}, span<std::uint64_t>(words), span<std::byte>(memory));
  RELOCO_FUZZ_CHECK(run.has_value());

  static constexpr reloco::array<reloco::string_view, 2> texts{"prog", "A=b"};
  static constexpr reloco::string_view content("some text");
  const reloco::array<wasi::file, 2> files{{{"a", content.as_bytes()}, {"b/c", span<const std::byte>()}}};
  wasi::process<host, 2> p(h, {texts, texts, files});
  for (std::size_t n = 0; n < calls.size(); ++n) {
    const auto &f = wasi::functions[which.at(n)];
    std::vector<wasm::value> with;
    for (std::size_t a = 0; a < calls.at(n).size(); ++a) {
      const std::uint64_t v = calls.at(n).at(a);
      with.push_back(f.signature[a] == 'I' ? wasm::value(v) : wasm::value(static_cast<std::uint32_t>(v)));
    }
    const auto id = program->find_function(f.name);
    RELOCO_FUZZ_CHECK(id.has_value());
    RELOCO_FUZZ_CHECK(run->begin(*id, span<const wasm::value>(with)).has_value());
    wasi::state s = p.run(*run, 100);
    for (unsigned again = 0; s == wasi::state::waits && again < 4; ++again) {
      h.time += p.delay() ? p.delay()->as_nanos() : 0U;
      s = p.run(*run, 100);
    }
    if (s == wasi::state::done) {
      RELOCO_FUZZ_CHECK(run->returned<std::uint32_t>().value_or(999) <= 76U);
    } else {
      RELOCO_FUZZ_CHECK(s == wasi::state::waits || s == wasi::state::exited);
      run->abandon();
    }
  }
  return 0;
}
