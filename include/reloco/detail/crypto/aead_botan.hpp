// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file aead_botan.hpp
 * @brief Botan 2 or 3, by its C interface, which does not throw, behind `aead.hpp`. */

#include "../../array.hpp"
#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "aead_kind.hpp"

#include <botan/ffi.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class botan_aead_engine {
public:
  static constexpr const char *name = "Botan";
  [[nodiscard]] static constexpr bool supports(aead_kind) noexcept { return true; }

  botan_aead_engine() noexcept = default;
  botan_aead_engine(const botan_aead_engine &) = delete;
  botan_aead_engine &operator=(const botan_aead_engine &) = delete;
  ~botan_aead_engine() {
    RELOCO_UNSAFE("each is null or what botan_cipher_init gave, freed and wiped here only") {
      (void)::botan_cipher_destroy(seal_);
      (void)::botan_cipher_destroy(open_);
    }
  }

  [[nodiscard]] bool begin(aead_kind kind, span<const std::byte> key) noexcept {
    const char *const what = kind == aead_kind::aes_128_gcm   ? "AES-128/GCM"
                             : kind == aead_kind::aes_256_gcm ? "AES-256/GCM"
                                                              : "ChaCha20Poly1305";
    RELOCO_UNSAFE("the objects are written on success only, and key is read for its size") {
      return ::botan_cipher_init(&seal_, what, BOTAN_CIPHER_INIT_FLAG_ENCRYPT) == 0 &&
             ::botan_cipher_init(&open_, what, BOTAN_CIPHER_INIT_FLAG_DECRYPT) == 0 &&
             ::botan_cipher_set_key(seal_, bytes(key), key.size()) == 0 &&
             ::botan_cipher_set_key(open_, bytes(key), key.size()) == 0 &&
             ::botan_cipher_get_update_granularity(seal_, &seal_step_) == 0 && seal_step_ != 0 &&
             seal_step_ <= max_step && ::botan_cipher_get_update_granularity(open_, &open_step_) == 0 &&
             open_step_ != 0 && open_step_ <= max_step;
    }
  }
  [[nodiscard]] bool seal(span<const std::byte> nonce, span<const std::byte> with, span<std::byte> data,
                          span<std::byte> tag) noexcept {
    array<std::byte, max_step + aead_tag_size> last{};
    const std::size_t whole = data.size() - data.size() % seal_step_;
    const span<std::byte> rest = data.subspan(whole);
    const span<std::byte> out = last.as_span().first(rest.size() + aead_tag_size);
    if (!run(seal_, nonce, with, data.first(whole), rest, out)) {
      return false;
    }
    rest.copy_from(out.first(rest.size()));
    tag.copy_from(out.subspan(rest.size()));
    return true;
  }
  [[nodiscard]] bool open(span<const std::byte> nonce, span<const std::byte> with, span<std::byte> data,
                          span<const std::byte> tag) noexcept {
    array<std::byte, max_step + aead_tag_size> last{};
    const std::size_t whole = data.size() - data.size() % open_step_;
    const span<std::byte> rest = data.subspan(whole);
    const span<std::byte> in = last.as_span().first(rest.size() + aead_tag_size);
    in.first(rest.size()).copy_from(rest);
    in.subspan(rest.size()).copy_from(tag);
    return run(open_, nonce, with, data.first(whole), in, rest);
  }

private:
  static constexpr std::size_t max_step = 64;

  /** @brief @p whole in place, a multiple of the step, and then @p in to @p out, whose sizes differ by the tag. */
  [[nodiscard]] bool run(::botan_cipher_t c, span<const std::byte> nonce, span<const std::byte> with,
                         span<std::byte> whole, span<const std::byte> in, span<std::byte> out) const noexcept {
    RELOCO_UNSAFE(
        "a cipher with its key; the library copies the input before it writes the output, each for at most the "
        "size given; an empty output still has an address") {
      std::uint8_t none = 0;
      std::size_t written = 0;
      std::size_t consumed = 0;
      if (::botan_cipher_reset(c) != 0 ||
          ::botan_cipher_set_associated_data(c, with.empty() ? &none : bytes(with), with.size()) != 0 ||
          ::botan_cipher_start(c, bytes(nonce), nonce.size()) != 0) {
        return false;
      }
      while (!whole.empty()) {
        auto *const at = reinterpret_cast<std::uint8_t *>(whole.data());
        if (::botan_cipher_update(c, 0, at, whole.size(), &written, bytes(whole), whole.size(), &consumed) != 0 ||
            written != consumed || consumed == 0) {
          return false;
        }
        whole = whole.subspan(consumed);
      }
      auto *const to = out.empty() ? &none : reinterpret_cast<std::uint8_t *>(out.data());
      return ::botan_cipher_update(c, BOTAN_CIPHER_UPDATE_FLAG_FINAL, to, out.size(), &written, bytes(in), in.size(),
                                   &consumed) == 0 &&
             written == out.size();
    }
  }
  [[nodiscard]] static const std::uint8_t *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const std::uint8_t *>(v.data()); }
  }

  ::botan_cipher_t seal_{nullptr};
  ::botan_cipher_t open_{nullptr};
  std::size_t seal_step_{1};
  std::size_t open_step_{1};
};

} // namespace reloco::detail
