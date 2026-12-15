// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// json.hpp: the `json` document value built from untrusted JSON text or CBOR, with allocation failures injected.
// Built twice: as fuzz_json_value, and with RELOCO_ENABLE_FLOAT as fuzz_json_value_float.
//
// Input: [mode] [allocation budget, 2 bytes LE] payload.
//   mode bit 0: 0 parses the payload as JSON text, 1 reads it as CBOR.
//   mode bit 1: for CBOR, ignore tags instead of refusing them.
//   mode bits 2..4: the indent used when dumping (0 = compact).
//   budget: how many allocations succeed before every later one fails; 0xFFFF means no limit.
// Every allocation goes through a counting allocator: once the values are gone nothing may be left allocated,
// whether the calls succeeded or failed. A parsed value must survive try_clone, dump and to_cbor, and reading
// those back must give an equal value.

#include "fuzz_common.hpp"

#include <reloco/json.hpp>

#include <cstdlib>

namespace {

struct fuzz_allocator_tag {};

/** @brief Allocations left before failing; negative means unlimited. */
long budget = -1;
/** @brief Allocations not yet freed. */
long outstanding = 0;

} // namespace

template <> struct reloco::allocator_traits<fuzz_allocator_tag> {
  using context_type = void;
  static reloco::result<reloco::mem_block> allocate(std::size_t bytes, std::size_t alignment) noexcept {
    if (budget == 0) {
      return reloco::unexpected(reloco::error::allocation_failed);
    }
    if (budget > 0) {
      --budget;
    }
    void *p = alignment <= alignof(std::max_align_t) ? std::malloc(bytes == 0 ? 1 : bytes) : nullptr;
    if (p == nullptr) {
      return reloco::unexpected(reloco::error::allocation_failed);
    }
    ++outstanding;
    return reloco::mem_block{p, bytes};
  }
  static void deallocate(void *p, std::size_t) noexcept {
    --outstanding;
    std::free(p);
  }
};

namespace {

using reloco::error;
using reloco::json;
using reloco_fuzz::input;

reloco::allocator<fuzz_allocator_tag> alloc;

/**
 * @brief Errors reading untrusted input may report besides `bad_message`: memory, nesting depth, values the build
 * cannot represent (floats without RELOCO_ENABLE_FLOAT, CBOR tags, integer map keys, integers below INT64_MIN,
 * numbers that overflow a double).
 */
bool read_error(error e) noexcept {
  return e == error::allocation_failed || e == error::capacity_exceeded || e == error::unsupported_operation ||
         e == error::out_of_range;
}

/**
 * @brief Errors writing a document as JSON text may report. Without RELOCO_ENABLE_FLOAT, floats outside
 * 2^-70..2^64 cannot be written, and floats written cannot be read back.
 */
bool float_limit_error(error e) noexcept {
#if defined(RELOCO_ENABLE_FLOAT)
  static_cast<void>(e);
  return false;
#else
  return e == error::unsupported_operation;
#endif
}

/**
 * @brief Whether @p a and @p b hold the same data. `==` follows IEEE rules (NaN is unequal to everything, itself
 * included), so values holding a NaN read from CBOR are compared by their encodings instead.
 */
bool equivalent(const json &a, const json &b) {
  if (a == b) {
    return true;
  }
  const long saved = budget;
  budget = -1;
  auto x = a.to_cbor(alloc.ref());
  auto y = b.to_cbor(alloc.ref());
  budget = saved;
  RELOCO_FUZZ_CHECK(x.has_value() && y.has_value());
  return x->size() == y->size() && reloco_fuzz::same(x->data(), y->data(), x->size());
}

/** @brief Converts @p doc every way and reads each result back. */
void exercise(const json &doc, bool from_text, int indent) {
  auto clone = doc.try_clone();
  if (clone) {
    RELOCO_FUZZ_CHECK(equivalent(*clone, doc));
  } else {
    RELOCO_FUZZ_CHECK(clone.error() == error::allocation_failed);
  }

  // CBOR carries everything a json value holds, so it must read back equal.
  auto cbor = doc.to_cbor(alloc.ref());
  if (cbor) {
    const reloco::span<const std::byte> bytes(cbor->data(), cbor->size());
    auto back = json::from_cbor(bytes, alloc.ref());
    if (back) {
      RELOCO_FUZZ_CHECK(equivalent(*back, doc));
    } else {
      // Its own encoding: nothing to refuse, only memory to run out of.
      RELOCO_FUZZ_CHECK(back.error() == error::allocation_failed);
    }

    // The fixed-buffer form writes the same bytes, and needs no more room than that.
    std::vector<std::byte> exact(cbor->size());
    const auto n = doc.to_cbor(reloco::span<std::byte>(exact.data(), exact.size()));
    RELOCO_FUZZ_CHECK(n.has_value() && *n == cbor->size());
    RELOCO_FUZZ_CHECK(reloco_fuzz::same(exact.data(), cbor->data(), exact.size()));
  } else {
    RELOCO_FUZZ_CHECK(cbor.error() == error::allocation_failed);
  }

  // JSON text loses CBOR-only items (byte strings become base64url, undefined becomes null), so only a value that
  // came from JSON text must read back equal.
  auto text = doc.dump(alloc.ref(), indent);
  if (text) {
    auto back = json::parse(text->view(), alloc.ref());
    if (back) {
      if (from_text) {
        RELOCO_FUZZ_CHECK(*back == doc);
      }
    } else {
      RELOCO_FUZZ_CHECK(back.error() == error::allocation_failed || float_limit_error(back.error()));
    }

    std::vector<char> exact(text->size());
    const auto n = doc.dump(reloco::span<char>(exact.data(), exact.size()), indent);
    RELOCO_FUZZ_CHECK(n.has_value() && *n == text->size());
    RELOCO_FUZZ_CHECK(reloco_fuzz::same(exact.data(), text->data(), exact.size()));
    if (!exact.empty()) {
      const auto short_n = doc.dump(reloco::span<char>(exact.data(), exact.size() - 1), indent);
      RELOCO_FUZZ_CHECK(!short_n.has_value() && short_n.error() == error::capacity_exceeded);
    }
  } else {
    RELOCO_FUZZ_CHECK(text.error() == error::allocation_failed || float_limit_error(text.error()));
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  const std::uint8_t mode = in.take_byte();
  const std::uint16_t limit = in.take_u16();
  const bool cbor = (mode & 1U) != 0;
  const auto tags = (mode & 2U) != 0 ? reloco::json_cbor_tags::ignore : reloco::json_cbor_tags::error;
  const int indent = static_cast<int>((mode >> 2U) & 7U);

  outstanding = 0;
  budget = limit == 0xFFFF ? -1 : static_cast<long>(limit);
  {
    auto doc = cbor ? json::from_cbor(in.bytes(), alloc.ref(), tags) : json::parse(in.text(), alloc.ref());
    if (doc) {
      exercise(*doc, !cbor, indent == 0 ? -1 : indent);
    } else {
      RELOCO_FUZZ_CHECK(doc.error() == error::bad_message || read_error(doc.error()));
    }
  }
  budget = -1;
  RELOCO_FUZZ_CHECK(outstanding == 0);
  return 0;
}
