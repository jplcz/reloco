// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// firmware_update.hpp, on memory that loses power at every step in turn, and flash_settings.hpp.

#include "flash_sim.hpp"

#include <gtest/gtest.h>

#include <reloco/allocator.hpp>
#include <reloco/firmware_update.hpp>
#include <reloco/flash_settings.hpp>
#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)
#include <reloco/int_ops.hpp>
#include <reloco/signature.hpp>
#endif

#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace firmware_tests {

using reloco::error;
using reloco::firmware_header;
using reloco::firmware_info;
using reloco::firmware_layout;
using reloco::flash_geometry;
using reloco::result;
using reloco::span;
using bytes = std::vector<std::byte>;

/** Not a signature at all, but fast: what matters here is that a header can be wrong. */
struct quick_seal {
  using signature_type = reloco::array<std::byte, 64>;

  [[nodiscard]] result<signature_type> sign(span<const std::byte> message) const noexcept {
    signature_type out{};
    const std::uint32_t sum = reloco::crc32::compute(message);
    for (std::size_t i = 0; i < out.size(); ++i) {
      out[i] = static_cast<std::byte>((sum >> (i % 32U)) & 0xFFU);
    }
    return out;
  }
  [[nodiscard]] result<void> verify(span<const std::byte> message, const signature_type &signature) const noexcept {
    const auto expected = sign(message);
    return expected && *expected == signature ? result<void>()
                                              : result<void>(reloco::unexpected(error::security_violation));
  }
};
using slots = reloco::firmware_slots<flash_sim_driver, quick_seal>;

span<const std::byte> view(const bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }

struct release {
  bytes image;
  firmware_header header{};
};
release make(std::uint32_t version, std::size_t size, std::uint32_t product = 7) {
  std::mt19937 random(version);
  release out;
  out.image.resize(size);
  for (std::byte &b : out.image) {
    b = random() % 4U == 0 ? std::byte{0xFF} : static_cast<std::byte>(random() & 0xFFU);
  }
  const auto digest = reloco::sha256(view(out.image));
  EXPECT_TRUE(digest);
  quick_seal signer;
  const auto header = reloco::make_firmware_header(
      firmware_info{product, version, static_cast<std::uint32_t>(size), digest.value_or(reloco::sha256_digest{})},
      signer);
  EXPECT_TRUE(header);
  out.header = header.value_or(firmware_header{});
  return out;
}

firmware_layout layout_for(const flash_geometry &shape) {
  firmware_layout out;
  out.sectors = shape.sector_count / 2U;
  out.first_sector = {0, out.sectors};
  out.image_offset = 128;
  out.product = 7;
  return out;
}

const std::vector<flash_geometry> shapes{
    {256, 24, 1}, {512, 12, 8}, {1024, 8, 32}, {384, 18, 16, std::byte{0}}, {4096, 6, 4}};

/** Puts an image there as the factory does. */
void factory(const flash_memory &memory, const firmware_layout &layout, std::size_t slot, const release &r) {
  RELOCO_UNSAFE("test code: iterators and indexes stay within the live containers the test made") {
    const std::size_t from = layout.first_sector[slot] * memory->shape.sector_size;
    const std::size_t size = reloco::saturating_product(layout.sectors, memory->shape.sector_size);
    for (std::size_t i = 0; i < size; ++i) {
      const std::size_t image = i - layout.image_offset;
      memory->bytes[from + i] = i < r.header.size()                                  ? r.header[i]
                                : i >= layout.image_offset && image < r.image.size() ? r.image[image]
                                                                                     : memory->shape.erased;
      memory->programmed[(from + i) / memory->shape.program_size] =
          i < reloco::saturating_sum(layout.image_offset, r.image.size());
    }
  }
}
/** Whether the image that the boot loader would start is @p r, byte by byte. */
bool holds(const flash_memory &memory, const reloco::firmware_image &image, const release &r) {
  RELOCO_UNSAFE("test code: iterators and indexes stay within the live containers the test made") {
    return image.info.size == r.image.size() &&
           std::equal(r.image.begin(), r.image.end(), memory->bytes.begin() + static_cast<std::ptrdiff_t>(image.at));
  }
}

struct bench {
  bench(const flash_geometry &shape, unsigned seed) : memory(shape, seed), layout(layout_for(shape)) {}
  [[nodiscard]] slots open() const RELOCO_LIFETIMEBOUND { return slots(flash_sim_driver(memory), layout, *seal); }

  flash_memory memory;
  firmware_layout layout;
  test_cell<quick_seal> seal;
};

result<reloco::firmware_image> boot(const bench &b) {
  reloco::array<std::byte, 100> work{};
  auto s = b.open();
  return s.choose(work.as_span());
}
/** The slot it starts from, or 9. */
std::size_t booted(const bench &b) {
  const auto image = boot(b);
  return image ? image->slot : 9U;
}
bool is_confirmed(const bench &b, std::size_t slot) {
  auto s = b.open();
  const auto image = s.info(slot);
  return image && image->confirmed;
}
/** Sends @p r in pieces, from where it was. */
result<void> download(const bench &b, std::size_t running, const release &r, std::size_t piece = 77) {
  auto s = b.open();
  const auto from = s.begin(running, r.header);
  if (!from) {
    return reloco::unexpected(from.error());
  }
  for (span<const std::byte> rest = view(r.image).subspan(*from); !rest.empty();) {
    const std::size_t n = std::min(piece, rest.size());
    if (auto w = s.write(rest.first(n)); !w) {
      return w;
    }
    rest = rest.subspan(n);
  }
  reloco::array<std::byte, 64> work{};
  return s.finish(work.as_span());
}

TEST(FirmwareUpdate, NewVersionStartsAndStays) {
  for (const flash_geometry &shape : shapes) {
    bench b(shape, 1);
    EXPECT_EQ(boot(b).error(), error::not_found);
    const std::size_t room = b.open().capacity();
    ASSERT_GT(room, 0U);
    const release one = make(1, room);
    const release two = make(2, room - 5U);
    const release three = make(3, 1);
    factory(b.memory, b.layout, 0, one);
    auto image = boot(b);
    ASSERT_TRUE(image);
    EXPECT_EQ(image->slot, 0U);
    EXPECT_FALSE(image->confirmed);
    EXPECT_TRUE(holds(b.memory, *image, one));
    EXPECT_EQ(download(b, 0, two).error(), error::invalid_state); // not before it is confirmed
    ASSERT_TRUE(b.open().confirm(0));
    ASSERT_TRUE(b.open().confirm(0));

    for (const bool second : {true, false}) {
      const release &next = second ? two : three;
      const std::size_t running = image->slot;
      ASSERT_TRUE(download(b, running, next));
      image = boot(b);
      ASSERT_TRUE(image);
      EXPECT_NE(image->slot, running);
      EXPECT_FALSE(image->confirmed);
      EXPECT_TRUE(holds(b.memory, *image, next));
      ASSERT_TRUE(b.open().confirm(image->slot));
      image = boot(b);
      ASSERT_TRUE(image);
      EXPECT_TRUE(image->confirmed);
      EXPECT_TRUE(holds(b.memory, *image, next));
    }
    EXPECT_EQ(b.memory->mistakes, 0U);
  }
}

TEST(FirmwareUpdate, GoesBackIfNotConfirmed) {
  bench b(shapes.at(0), 2);
  const release one = make(1, 300);
  const release two = make(2, 700);
  factory(b.memory, b.layout, 0, one);
  ASSERT_TRUE(b.open().confirm(0));
  ASSERT_TRUE(download(b, 0, two));
  for (std::uint32_t trial = 0; trial < b.layout.max_trials; ++trial) {
    const auto image = boot(b);
    ASSERT_TRUE(image);
    EXPECT_EQ(image->slot, 1U) << trial;
  }
  for (int again = 0; again < 3; ++again) {
    const auto image = boot(b);
    ASSERT_TRUE(image);
    EXPECT_TRUE(holds(b.memory, *image, one));
  }
  EXPECT_EQ(download(b, 0, two).error(), error::permission_denied); // not the same one over and over
  ASSERT_TRUE(b.open().forget(0));
  ASSERT_TRUE(download(b, 0, two));
  EXPECT_EQ(booted(b), 1U);
  const release three = make(3, 100);
  ASSERT_TRUE(b.open().confirm(1));
  ASSERT_TRUE(download(b, 1, three));
  EXPECT_EQ(b.memory->mistakes, 0U);
}

TEST(FirmwareUpdate, StartsSomethingRatherThanNothing) {
  bench b(shapes.at(0), 3);
  factory(b.memory, b.layout, 0, make(1, 300)); // never confirmed, and nothing else is there
  for (int i = 0; i < 12; ++i) {
    ASSERT_TRUE(boot(b)) << i;
  }
}

TEST(FirmwareUpdate, Refuses) {
  bench b(shapes.at(0), 4);
  const std::size_t room = b.open().capacity();
  factory(b.memory, b.layout, 0, make(5, 300));
  ASSERT_TRUE(b.open().confirm(0));
  auto s = b.open();
  EXPECT_EQ(s.begin(0, make(5, 10).header).error(), error::already_exists);
  EXPECT_EQ(s.begin(0, make(4, 10).header).error(), error::permission_denied);
  EXPECT_EQ(s.begin(0, make(6, 10, 8).header).error(), error::invalid_argument);
  EXPECT_EQ(s.begin(0, make(6, room + 1U).header).error(), error::file_too_large);
  EXPECT_EQ(s.begin(0, firmware_header{}).error(), error::bad_message);
  EXPECT_EQ(s.begin(2, make(6, 10).header).error(), error::invalid_argument);
  release six = make(6, 1000);
  auto forged = six.header;
  forged[8] ^= std::byte{1};
  EXPECT_EQ(s.begin(0, forged).error(), error::security_violation);
  EXPECT_EQ(s.write(view(six.image)).error(), error::invalid_state);
  EXPECT_FALSE(s.info(1));

  ASSERT_TRUE(s.begin(0, six.header));
  EXPECT_EQ(s.missing(), 1000U);
  reloco::array<std::byte, 64> work{};
  EXPECT_EQ(s.finish(work.as_span()).error(), error::invalid_state);
  const bytes more(1001);
  EXPECT_EQ(s.write(view(more)).error(), error::message_too_large);
  ASSERT_TRUE(s.write(view(six.image)));

  six.image.at(999) ^= std::byte{1}; // not what was signed
  EXPECT_EQ(download(b, 0, six).error(), error::security_violation);
  EXPECT_EQ(booted(b), 0U);
  six.image.at(999) ^= std::byte{1};
  ASSERT_TRUE(download(b, 0, six));
  EXPECT_EQ(booted(b), 1U);
  EXPECT_EQ(b.memory->mistakes, 0U);
}

TEST(FirmwareUpdate, DamagedImageIsNotStarted) {
  bench b(shapes.at(1), 5);
  factory(b.memory, b.layout, 0, make(1, 300));
  ASSERT_TRUE(b.open().confirm(0));
  ASSERT_TRUE(download(b, 0, make(2, 900)));
  auto image = b.open().info(1);
  ASSERT_TRUE(image);
  b.memory->bytes.at(image->at + 5U) ^= std::byte{0x10};
  EXPECT_EQ(booted(b), 0U);
}

TEST(FirmwareUpdate, RefusesLayouts) {
  const auto room = [](const flash_geometry &shape, const firmware_layout &layout) {
    const flash_memory memory(shape, 1U);
    test_cell<quick_seal> seal;
    return slots(flash_sim_driver(memory), layout, *seal).capacity();
  };
  const flash_geometry shape{512, 12, 8};
  const firmware_layout good = layout_for(shape);
  EXPECT_EQ(room(shape, good), 5U * 512U - 128U);
  firmware_layout bad = good;
  bad.first_sector = {0, 5}; // one over the other
  EXPECT_EQ(room(shape, bad), 0U);
  bad.first_sector = {0, 7};
  EXPECT_EQ(room(shape, bad), 0U);
  bad = good;
  bad.image_offset = 100;
  EXPECT_EQ(room(shape, bad), 0U);
  bad.image_offset = 1024;
  EXPECT_EQ(room(shape, bad), 0U);
  bad = good;
  bad.max_trials = 0;
  EXPECT_EQ(room(shape, bad), 0U);
  bad = good;
  bad.sectors = 1;
  EXPECT_EQ(room(shape, bad), 0U);
}

TEST(FirmwareUpdate, GoesOnAfterALossOfPowerAtEveryStep) {
  for (const bool ecc : {false, true}) {
    for (const flash_geometry &shape : shapes) {
      const std::size_t stride = shape.program_size < 8 ? 7 : 1;
      std::size_t resumed = 0;
      bool done = false;
      for (std::size_t steps = 0; !done; steps += stride) {
        bench b(shape, static_cast<unsigned>(steps));
        const release one = make(1, 500);
        const release two = make(2, std::min(b.open().capacity(), shape.sector_size + 900U));
        factory(b.memory, b.layout, 0, one);
        ASSERT_TRUE(b.open().confirm(0));
        b.memory->ecc = ecc;
        b.memory->steps_left = steps;
        done = download(b, 0, two).has_value();
        std::size_t running = 0;
        for (int tries = 0; !done; ++tries) {
          ASSERT_LT(tries, 4);
          ASSERT_TRUE(b.memory->off);
          b.memory->off = false; // back for a while, and then for good
          b.memory->steps_left = tries == 0 ? steps % 13U : ~std::size_t{0};
          const auto image = boot(b);
          if (!image) {
            ASSERT_TRUE(b.memory->off); // while it counted the trial
            continue;
          }
          running = image->slot;
          ASSERT_TRUE(holds(b.memory, *image, running == 0 ? one : two)) << steps;
          if (running == 1) {
            break; // the last mark was there after all
          }
          {
            auto s = b.open();
            const auto from = s.begin(0, two.header);
            resumed += from && *from != 0 ? 1U : 0U;
          }
          if (download(b, 0, two)) {
            break;
          }
        }
        b.memory->off = false;
        b.memory->steps_left = ~std::size_t{0};
        const auto image = boot(b);
        ASSERT_TRUE(image);
        ASSERT_TRUE(holds(b.memory, *image, two)) << "steps " << steps;
        ASSERT_TRUE(b.open().confirm(1));
        ASSERT_TRUE(is_confirmed(b, 1));
        ASSERT_EQ(b.memory->mistakes, 0U) << "steps " << steps;
      }
      EXPECT_GT(resumed, 0U);
    }
  }
}

#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)
template <reloco::detail::pk_kind Kind> void with_signatures() {
  if constexpr (reloco::detail::pk_engine<Kind>::signs) {
    reloco::array<std::byte, 32> secret{};
    secret.fill(std::byte{0x42});
    reloco::detail::signer<Kind> maker(secret.as_span());
    const release plain = make(1, 400);
    const auto info = reloco::read_firmware_header(plain.header);
    ASSERT_TRUE(info);
    const auto header = reloco::make_firmware_header(*info, maker);
    ASSERT_TRUE(header);
    const auto key = maker.public_key();
    ASSERT_TRUE(key);
    reloco::detail::verifier<Kind> check(*key);
    const flash_geometry shape{512, 12, 8};
    const flash_memory memory(shape, 1U);
    reloco::firmware_slots<flash_sim_driver, reloco::detail::verifier<Kind>> s(flash_sim_driver(memory),
                                                                               layout_for(shape), check);
    EXPECT_EQ(s.begin(0, plain.header).error(), error::security_violation);
    ASSERT_TRUE(s.begin(0, *header));
    ASSERT_TRUE(s.write(view(plain.image)));
    reloco::array<std::byte, 64> work{};
    ASSERT_TRUE(s.finish(work.as_span()));
    const auto image = s.choose(work.as_span());
    ASSERT_TRUE(image);
    EXPECT_EQ(image->slot, 1U);
    EXPECT_EQ(image->info, *info);
  } else {
    GTEST_SKIP() << "no such signatures here";
  }
}
TEST(FirmwareUpdate, WithEd25519) { with_signatures<reloco::detail::pk_kind::ed25519>(); }
#endif

// ---- flash_settings.hpp ----

struct wifi_settings {
  std::uint32_t channel{1};
  bool hidden{false};
  reloco::array<std::uint8_t, 4> address{};
};
RELOCO_JSON_FIELDS_WITH_DEFAULTS(wifi_settings, channel, hidden, address)
struct old_wifi_settings {
  std::uint32_t channel{0};
};
RELOCO_JSON_FIELDS_WITH_DEFAULTS(old_wifi_settings, channel)

TEST(FlashSettings, KeepsValuesOfOwnTypes) {
  const flash_memory memory(flash_geometry{512, 3, 4}, 1U);
  auto store = reloco::flash_store<flash_sim_driver>::open(flash_sim_driver(memory));
  ASSERT_TRUE(store);
  const reloco::allocator_ref alloc = reloco::default_allocator();
  reloco::array<std::byte, 64> work{};
  wifi_settings w;
  w.channel = 3;
  EXPECT_FALSE(reloco::load_setting(*store, "net.wifi", w, work.as_span(), alloc).value_or(true));
  EXPECT_EQ(w.channel, 3U);

  old_wifi_settings old;
  old.channel = 11;
  ASSERT_TRUE(reloco::save_setting(*store, "net.wifi", old, work.as_span(), alloc));
  w.hidden = true;
  EXPECT_TRUE(reloco::load_setting(*store, "net.wifi", w, work.as_span(), alloc).value_or(false));
  EXPECT_EQ(w.channel, 11U);
  EXPECT_TRUE(w.hidden); // the old program knew nothing of it
  w.address = {1, 2, 3, 4};
  ASSERT_TRUE(reloco::save_setting(*store, "net.wifi", w, work.as_span(), alloc));
  wifi_settings again;
  EXPECT_TRUE(reloco::load_setting(*store, "net.wifi", again, work.as_span(), alloc).value_or(false));
  EXPECT_TRUE(again.channel == 11 && again.hidden && again.address == w.address);

  const auto before = memory->bytes;
  ASSERT_TRUE(reloco::save_setting(*store, "net.wifi", w, work.as_span(), alloc));
  EXPECT_EQ(memory->bytes, before);

  ASSERT_TRUE(reloco::save_setting(*store, "name", std::uint32_t{5}, work.as_span(), alloc));
  EXPECT_FALSE(reloco::load_setting(*store, "name", w, work.as_span(), alloc));
  int seen = 0;
  ASSERT_TRUE(reloco::for_each_setting(*store, "net.", [&seen](reloco::string_view name, std::size_t) noexcept {
    EXPECT_TRUE(name == "net.wifi");
    ++seen;
  }));
  EXPECT_EQ(seen, 1);
  EXPECT_EQ(reloco::save_setting(*store, "net.wifi", w, work.as_span().first(3), alloc).error(),
            error::capacity_exceeded);
}

} // namespace firmware_tests
