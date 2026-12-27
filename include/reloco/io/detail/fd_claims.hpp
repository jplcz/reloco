// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file fd_claims.hpp
 * @brief Whose registrations the kernel has, for the platforms where it knows them by the descriptor's number.
 *
 * When a descriptor is closed, the kernel drops its registration, and the number is soon used again. The watch that was
 * registered does not notice: were it to remove "its" registration later, it would remove that of whoever has the
 * number now. So a watch may only change a registration while it holds the claim to it, which it loses to the next one
 * that registers the same number.
 */

#include "../../intrusive_rbtree.hpp"
#include "../../lifetime.hpp"
#include "../../mem.hpp"

#include <cstdint>
#include <memory>

namespace reloco::io::detail {

/** @brief A registration of a descriptor with the kernel, embedded in the watch it belongs to. */
class fd_claim {
public:
  [[nodiscard]] bool held() const noexcept { return hook_.is_linked(); }

private:
  friend class fd_claims;
  struct key_of {
    [[nodiscard]] std::int64_t operator()(const fd_claim &c) const noexcept { return c.key_; }
  };
  std::int64_t key_{0};
  intrusive_rbtree_hook<fd_claim> hook_{};
};

/** @brief The claims of one reactor, used under its lock. @p kind tells registrations of one descriptor apart. */
class fd_claims {
public:
  /** @brief @p c has just been registered; whoever held the claim has lost it. */
  void take(fd_claim &c, int fd, unsigned kind) noexcept {
    drop(c);
    c.key_ = std::int64_t{fd} * kinds + std::int64_t{kind};
    RELOCO_UNSAFE("a claim is part of a watch, which does not move, and which gives it up (drop) before it goes: the "
                  "links keep no borrow, like Rust's Pin + Drop; and old is in this tree") {
      if (auto old = claims_.try_find(c.key_); old) {
        claims_.remove(*old);
      }
      (void)claims_.try_insert(*unsafe_unbound(std::addressof(c))); // nobody has the key now
    }
  }
  void drop(fd_claim &c) noexcept {
    if (c.held()) {
      RELOCO_UNSAFE("only the reactor of its watch takes a claim, so it is in this tree") {
        claims_.remove(*unsafe_unbound(std::addressof(c)));
      }
    }
  }

private:
  static constexpr std::int64_t kinds = 4;
  intrusive_rbtree<fd_claim, &fd_claim::hook_, fd_claim::key_of> claims_;
};

} // namespace reloco::io::detail
