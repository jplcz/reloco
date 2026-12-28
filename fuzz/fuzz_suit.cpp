// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// suit.hpp: any bytes as an envelope, and as the sequences of a manifest with a good signature.
//
// Checked: an envelope with another signature is refused; a manifest that is signed runs to an end, in a number of
// steps that its size limits; the device is asked who it is before it does anything, and gets only components, slots
// and texts that lie in the manifest.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/suit.hpp>

#include <cstdint>

namespace {

using reloco::error;
using reloco::result;
using reloco::span;
using reloco::suit_component;
using reloco::suit_parameters;

constexpr reloco::array<std::byte, 1> key{std::byte{7}};
constexpr std::size_t components = 3;

struct device : reloco::suit_device {
  span<const std::byte> manifest{};
  bool asked_vendor{false};
  bool asked_class{false};
  std::size_t calls{0};

  void within(span<const std::byte> part) const noexcept {
    RELOCO_FUZZ_CHECK(part.empty() || (part.data() >= manifest.data() &&
                                       part.data() + part.size() <= manifest.data() + manifest.size()));
  }
  result<void> act(const suit_component &c, const suit_parameters *p) noexcept {
    RELOCO_FUZZ_CHECK(asked_vendor && asked_class && c.index < components);
    within(c.name);
    if (p != nullptr) {
      within(p->uri.as_bytes());
      within(p->invoke_arguments);
      within(p->fetch_arguments);
    }
    // Some fail, some are to be tried again.
    ++calls;
    return calls % 7 == 0   ? result<void>(reloco::unexpected(error::io_error))
           : calls % 3 == 0 ? result<void>(reloco::unexpected(error::try_again))
                            : result<void>();
  }

  bool has(const suit_component &) noexcept { return true; }
  bool is(reloco::suit_identity what, span<const std::byte> id) noexcept {
    RELOCO_FUZZ_CHECK(id.size() == 16);
    asked_vendor = asked_vendor || what == reloco::suit_identity::vendor;
    asked_class = asked_class || what == reloco::suit_identity::device_class;
    return id[0] != std::byte{0};
  }
  result<bool> is_slot(const suit_component &, std::uint64_t slot) noexcept { return slot == 1; }
  result<std::uint64_t> size(const suit_component &c) noexcept { return c.index * 20; }
  result<void> read(const suit_component &, std::uint64_t at, span<std::byte> out) noexcept {
    if (at > 1000) {
      return reloco::unexpected(error::io_error);
    }
    out.fill(std::byte{1});
    return {};
  }
  result<void> fetch(const suit_component &c, const suit_parameters &p) noexcept { return act(c, &p); }
  result<void> copy(const suit_component &c, const suit_component &from, const suit_parameters &p) noexcept {
    RELOCO_FUZZ_CHECK(from.index < components);
    return act(c, &p);
  }
  result<void> swap(const suit_component &c, const suit_component &from, const suit_parameters &p) noexcept {
    return copy(c, from, p);
  }
  result<void> write(const suit_component &c, span<const std::byte> content) noexcept {
    within(content);
    return act(c, nullptr);
  }
  result<void> invoke(const suit_component &c, const suit_parameters &p) noexcept { return act(c, &p); }
  result<void> custom(const suit_component &c, std::int64_t command, const reloco::cbor_item &argument) noexcept {
    RELOCO_FUZZ_CHECK(command < 0);
    within(argument.whole);
    return act(c, nullptr);
  }
};

void play(span<const std::byte> manifest) {
  static reloco::array<std::byte, 5000> out;
  const auto sealed = reloco::suit_sign_mac(manifest, key.as_span(), out.as_span());
  RELOCO_FUZZ_CHECK(sealed.has_value());
  const auto m = reloco::suit_open_mac(*sealed, key.as_span(), 0);
  if (!m) {
    return;
  }
  reloco::array<std::byte, 24> work{};
  for (const auto what : {reloco::suit_procedure::update, reloco::suit_procedure::boot}) {
    device d;
    d.manifest = *sealed;
    reloco::suit_processor<device, components> run(*m, work.as_span());
    auto r = run.run(d, what);
    for (std::size_t tries = 0; !r && r.error() == error::try_again; ++tries) {
      RELOCO_FUZZ_CHECK(tries < 500000);
      r = run.resume(d);
    }
    RELOCO_FUZZ_CHECK(run.resume(d).error() == error::invalid_state);
  }
}

/** Sequences for a manifest whose frame is always right. */
void sequences(span<const std::byte> in) {
  static reloco::array<std::byte, 4600> out;
  if (in.size() < 3) {
    return;
  }
  const std::size_t cut = std::to_integer<std::size_t>(in[0]) * (in.size() - 2) / 256;
  const span<const std::byte> shared = in.subspan(2, cut);
  const span<const std::byte> own = in.subspan(2 + cut);
  const unsigned count = 1 + std::to_integer<unsigned>(in[1]) % components;
  reloco::cbor_item_writer w(out.as_span());
  w.map(5).integer(1).integer(1).integer(2).integer(1).integer(3);
  const std::size_t common = w.size();
  w.map(2).integer(2).array(count);
  for (unsigned i = 0; i < count; ++i) {
    w.array(1).integer(-1); // replaced below
  }
  const std::size_t names = w.size();
  out[names - 1] = std::byte{0x40};
  if (count > 1) {
    out[names - 3] = std::byte{0x40};
  }
  if (count > 2) {
    out[names - 5] = std::byte{0x40};
  }
  w.integer(4);
  const std::size_t list = w.size();
  // As many items as there are, with the checks in front that every manifest needs.
  std::uint64_t items = 0;
  reloco::cbor_item_reader r(shared);
  while (!r.at_end() && r.next().has_value()) {
    ++items;
  }
  const span<const std::byte> good = shared.first(shared.size() - r.rest().size());
  const reloco::array<std::byte, 16> id{std::byte{1}};
  w.array(8 + items).integer(12).integer(0);
  w.integer(20).map(2).integer(1).bytes(id.as_span()).integer(2).bytes(id.as_span());
  w.integer(1).integer(15).integer(2).integer(15).raw(good).wrap(list).wrap(common);
  for (const int section : {7, 20}) {
    w.integer(section);
    const std::size_t at = w.size();
    items = 0;
    reloco::cbor_item_reader o(own);
    while (!o.at_end() && o.next().has_value()) {
      ++items;
    }
    w.array(items).raw(own.first(own.size() - o.rest().size())).wrap(at);
  }
  const auto all = w.finish();
  RELOCO_FUZZ_CHECK(all.has_value());
  play(*all);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const span<const std::byte> all(reinterpret_cast<const std::byte *>(data), size < 2048 ? size : 2048);
  RELOCO_FUZZ_CHECK(!reloco::suit_open_mac(all, key.as_span(), 0).has_value() || all.size() > 60);
  play(all);
  sequences(all);
  return 0;
}
