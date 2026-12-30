// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file cbor.ipp
 * @brief Out-of-line bodies for `cbor.hpp`: the CBOR writer and reader. Included from `cbor.hpp` inside
 * `namespace reloco`, guarded on `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never
 * included directly.
 */

namespace detail {

/** @brief Reads the argument of a head whose additional information is @p info (0-27) at @p p; advances @p p. */
inline bool cbor_argument(span<const std::byte> in, std::size_t &p, unsigned info, std::uint64_t &arg) noexcept {
  if (info < 24) {
    arg = info;
    return true;
  }
  if (info > 27) {
    return false;
  }
  const std::size_t n = std::size_t{1} << (info - 24);
  if (in.size() - p < n) {
    return false;
  }
  arg = 0;
  for (std::size_t i = 0; i < n; ++i) {
    arg = (arg << 8U) | static_cast<std::uint64_t>(in[p + i]);
  }
  p += n;
  return true;
}

/** @brief Whether the bytes are valid UTF-8. */
inline bool cbor_valid_utf8(span<const std::byte> bytes) noexcept {
  data_event e;
  e.raw = bytes;
  return e.text().is_valid_utf8();
}

} // namespace detail

// ---- writer ---------------------------------------------------------------------------------------------------

RELOCO_API void cbor_writer::emit(span<const std::byte> bytes) noexcept {
  if (status_) {
    if (auto r = sink_(bytes); !r) {
      status_ = r;
    }
  }
}

RELOCO_API void cbor_writer::head(unsigned major, std::uint64_t arg) noexcept {
  array<std::byte, 9> b{};
  std::size_t n = 1;
  unsigned info = 0;
  if (arg < 24) {
    info = static_cast<unsigned>(arg);
  } else if (arg <= 0xFFU) {
    info = 24;
    n = 2;
  } else if (arg <= 0xFFFFU) {
    info = 25;
    n = 3;
  } else if (arg <= 0xFFFFFFFFU) {
    info = 26;
    n = 5;
  } else {
    info = 27;
    n = 9;
  }
  b[0] = static_cast<std::byte>((major << 5U) | info);
  for (std::size_t i = 1; i < n; ++i) {
    b[i] = static_cast<std::byte>(arg >> (8U * (n - 1 - i)));
  }
  emit(b.as_span().first(n));
}

RELOCO_API void cbor_writer::open(bool object, bool indefinite) noexcept {
  if (depth_ >= data_max_depth) {
    fail(error::capacity_exceeded);
    return;
  }
  objects_.set(depth_, object);
  indefinite_.set(depth_, indefinite);
  ++depth_;
}

RELOCO_API void cbor_writer::close(bool object) noexcept {
  if (!status_) {
    return;
  }
  if (depth_ == 0 || objects_.get(depth_ - 1) != object) {
    fail(error::invalid_state);
    return;
  }
  --depth_;
  if (indefinite_.get(depth_)) {
    const array<std::byte, 1> brk{std::byte{0xFF}};
    emit(brk.as_span());
  }
}

RELOCO_API cbor_writer &cbor_writer::null() noexcept { return simple(22); }
RELOCO_API cbor_writer &cbor_writer::undefined() noexcept { return simple(23); }
RELOCO_API cbor_writer &cbor_writer::boolean(bool v) noexcept { return simple(v ? 21 : 20); }

RELOCO_API cbor_writer &cbor_writer::integer(std::int64_t v) noexcept {
  if (v >= 0) {
    head(0, static_cast<std::uint64_t>(v));
  } else {
    head(1, ~static_cast<std::uint64_t>(v)); // -1 - v
  }
  return *this;
}

RELOCO_API cbor_writer &cbor_writer::unsigned_integer(std::uint64_t v) noexcept {
  head(0, v);
  return *this;
}

RELOCO_API cbor_writer &cbor_writer::float_bits(std::uint64_t double_bits) noexcept {
  const detail::cbor_float_encoding f = detail::cbor_shortest_float(double_bits);
  array<std::byte, 9> b{};
  b[0] = static_cast<std::byte>(f.width == 2 ? 0xF9U : f.width == 4 ? 0xFAU : 0xFBU);
  for (std::size_t i = 0; i < f.width; ++i) {
    b[1 + i] = static_cast<std::byte>(f.bits >> (8U * (f.width - 1 - i)));
  }
  emit(b.as_span().first(std::min<std::size_t>(f.width, 8) + 1));
  return *this;
}

RELOCO_API cbor_writer &cbor_writer::string(string_view s) noexcept {
  if (!s.is_valid_utf8()) {
    fail(error::invalid_argument);
    return *this;
  }
  head(3, s.size());
  emit(s.as_bytes());
  return *this;
}

RELOCO_API cbor_writer &cbor_writer::bytes(span<const std::byte> b) noexcept {
  head(2, b.size());
  emit(b);
  return *this;
}

RELOCO_API cbor_writer &cbor_writer::begin_array() noexcept {
  open(false, true);
  const array<std::byte, 1> b{std::byte{0x9F}};
  emit(b.as_span());
  return *this;
}

RELOCO_API cbor_writer &cbor_writer::begin_array(std::size_t count) noexcept {
  open(false, false);
  head(4, count);
  return *this;
}

RELOCO_API cbor_writer &cbor_writer::end_array() noexcept {
  close(false);
  return *this;
}

RELOCO_API cbor_writer &cbor_writer::begin_object() noexcept {
  open(true, true);
  const array<std::byte, 1> b{std::byte{0xBF}};
  emit(b.as_span());
  return *this;
}

RELOCO_API cbor_writer &cbor_writer::begin_object(std::size_t count) noexcept {
  open(true, false);
  head(5, count);
  return *this;
}

RELOCO_API cbor_writer &cbor_writer::end_object() noexcept {
  close(true);
  return *this;
}

RELOCO_API cbor_writer &cbor_writer::tag(std::uint64_t number) noexcept {
  head(6, number);
  return *this;
}

RELOCO_API cbor_writer &cbor_writer::simple(std::uint8_t v) noexcept {
  if (v >= 24 && v < 32) {
    fail(error::invalid_argument);
    return *this;
  }
  head(7, v);
  return *this;
}

// ---- reader ---------------------------------------------------------------------------------------------------

RELOCO_API data_event cbor_reader::close() noexcept {
  --depth_;
  data_event e;
  e.kind = objects_.get(depth_) ? data_kind::end_object : data_kind::end_array;
  if (depth_ == 0) {
    done_ = true;
  }
  return e;
}

RELOCO_API void cbor_reader::count_item() noexcept {
  if (depth_ == 0) {
    return;
  }
  if (indefinite_.get(depth_ - 1)) {
    ++count_[depth_ - 1];
  } else {
    --count_[depth_ - 1];
  }
}

RELOCO_API result<data_event> cbor_reader::next() noexcept {
  if (failed_) {
    return reloco::unexpected(error_);
  }
  auto e = read();
  if (!e) {
    // Final, whatever the failing path had already consumed.
    failed_ = true;
    error_ = e.error();
  }
  return e;
}

RELOCO_API result<data_event> cbor_reader::read() noexcept {
  data_event e;
  if (done_) {
    return e;
  }
  if (depth_ > 0 && !indefinite_.get(depth_ - 1) && count_[depth_ - 1] == 0 && !tagged_) {
    return close();
  }
  if (pos_ >= in_.size()) {
    return reloco::unexpected(error::bad_message); // truncated
  }
  const auto initial = static_cast<unsigned>(in_[pos_]);
  if (initial == 0xFFU) { // break
    if (depth_ == 0 || !indefinite_.get(depth_ - 1) || tagged_ ||
        (objects_.get(depth_ - 1) && (count_[depth_ - 1] & 1U) != 0)) {
      return reloco::unexpected(error::bad_message);
    }
    ++pos_;
    return close();
  }
  const unsigned major = initial >> 5U;
  const unsigned info = initial & 0x1FU;
  std::size_t p = pos_ + 1;
  std::uint64_t arg = 0;
  const bool indefinite = info == 31;
  if (indefinite) {
    if (major < 2 || major > 5) {
      return reloco::unexpected(error::bad_message); // also a break with major type 7 handled above
    }
  } else if (!detail::cbor_argument(in_, p, info, arg)) {
    return reloco::unexpected(error::bad_message);
  }
  if (major == 6) {
    e.kind = data_kind::tag;
    e.value = arg;
    tagged_ = true;
    pos_ = p;
    return e;
  }
  const std::size_t left = in_.size() - p;
  switch (major) {
  case 0:
    e.kind = data_kind::unsigned_integer;
    e.value = arg;
    break;
  case 1:
    if (arg > static_cast<std::uint64_t>(INT64_MAX)) {
      return reloco::unexpected(error::out_of_range);
    }
    e.kind = data_kind::integer;
    e.value = ~arg; // -1 - arg, two's complement
    break;
  case 2:
  case 3: {
    e.kind = major == 2 ? data_kind::bytes : data_kind::text;
    if (!indefinite) {
      if (arg > left) {
        return reloco::unexpected(error::bad_message);
      }
      e.raw = in_.subspan(p, static_cast<std::size_t>(arg));
      if (major == 3 && !detail::cbor_valid_utf8(e.raw)) {
        return reloco::unexpected(error::bad_message);
      }
      e.value = arg;
      p += static_cast<std::size_t>(arg);
      break;
    }
    const std::size_t start = p;
    std::uint64_t total = 0;
    for (;;) {
      if (p >= in_.size()) {
        return reloco::unexpected(error::bad_message);
      }
      const auto b = static_cast<unsigned>(in_[p]);
      if (b == 0xFFU) {
        break;
      }
      std::uint64_t len = 0;
      ++p;
      if ((b >> 5U) != major || !detail::cbor_argument(in_, p, b & 0x1FU, len) || len > in_.size() - p) {
        return reloco::unexpected(error::bad_message); // a chunk of another type, nested indefinite, or truncated
      }
      if (major == 3 && !detail::cbor_valid_utf8(in_.subspan(p, static_cast<std::size_t>(len)))) {
        return reloco::unexpected(error::bad_message);
      }
      p += static_cast<std::size_t>(len);
      total += len;
    }
    e.raw = in_.subspan(start, p - start);
    e.encoded = true;
    e.value = total;
    ++p; // the break
    break;
  }
  case 4:
  case 5: {
    if (depth_ >= data_max_depth) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const bool object = major == 5;
    e.kind = object ? data_kind::begin_object : data_kind::begin_array;
    std::uint64_t items = 0;
    if (!indefinite) {
      // Every item takes at least one byte, so a count the rest of the input cannot hold is malformed.
      if (arg > left || (object && arg > left / 2)) {
        return reloco::unexpected(error::bad_message);
      }
      items = object ? arg * 2 : arg;
      if (items > 0xFFFFFFFFU) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      e.sized = true;
      e.value = arg;
    }
    count_item();
    tagged_ = false;
    objects_.set(depth_, object);
    indefinite_.set(depth_, indefinite);
    count_[depth_] = static_cast<std::uint32_t>(items);
    ++depth_;
    pos_ = p;
    return e;
  }
  default: // 7
    switch (info) {
    case 20:
    case 21:
      e.kind = data_kind::boolean;
      e.boolean = info == 21;
      break;
    case 22:
      e.kind = data_kind::null;
      break;
    case 23:
      e.kind = data_kind::undefined;
      break;
    case 24:
      if (arg < 32) {
        return reloco::unexpected(error::bad_message);
      }
      e.kind = data_kind::simple;
      e.value = arg;
      break;
    case 25:
      e.kind = data_kind::float_bits;
      e.value = detail::cbor_half_to_double(static_cast<std::uint16_t>(arg));
      break;
    case 26:
      e.kind = data_kind::float_bits;
      e.value = detail::cbor_single_to_double(static_cast<std::uint32_t>(arg));
      break;
    case 27:
      e.kind = data_kind::float_bits;
      e.value = arg;
      break;
    default: // 0-19
      e.kind = data_kind::simple;
      e.value = arg;
      break;
    }
    break;
  }
  count_item();
  tagged_ = false;
  pos_ = p;
  if (depth_ == 0) {
    done_ = true;
  }
  return e;
}

RELOCO_API result<void> cbor_reader::skip() noexcept {
  if (depth_ == 0) {
    return {};
  }
  const std::size_t target = depth_ - 1;
  while (depth_ > target) {
    if (auto e = next(); !e) {
      return reloco::unexpected(e.error());
    }
  }
  return {};
}

RELOCO_API result<std::size_t> cbor_reader::decode_string(const data_event &e, span<std::byte> out) noexcept {
  if (e.value > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  if (!e.encoded) {
    out.first(e.raw.size()).copy_from(e.raw);
    return e.raw.size();
  }
  std::size_t n = 0;
  std::size_t p = 0;
  while (p < e.raw.size()) {
    const auto b = static_cast<unsigned>(e.raw[p++]);
    std::uint64_t len = 0;
    if (!detail::cbor_argument(e.raw, p, b & 0x1FU, len) || len > e.raw.size() - p || len > out.size() - n) {
      return reloco::unexpected(error::invalid_argument); // not an event of this reader
    }
    out.subspan(n, static_cast<std::size_t>(len)).copy_from(e.raw.subspan(p, static_cast<std::size_t>(len)));
    n += static_cast<std::size_t>(len);
    p += static_cast<std::size_t>(len);
  }
  return n;
}
