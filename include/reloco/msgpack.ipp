// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file msgpack.ipp
 * @brief Out-of-line bodies for `msgpack.hpp`. Included from it inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS`. Never included directly.
 */

// ---- writer ---------------------------------------------------------------------------------------------------

RELOCO_API void msgpack_writer::emit(span<const std::byte> bytes) noexcept {
  if (status_) {
    if (auto r = sink_(bytes); !r) {
      status_ = r;
    }
  }
}
RELOCO_API void msgpack_writer::head(unsigned code, std::uint64_t v, std::size_t size) noexcept {
  array<std::byte, 9> b{};
  b[0] = static_cast<std::byte>(code);
  for (std::size_t i = 0; i < size; ++i) {
    b[1 + i] = static_cast<std::byte>(v >> (8U * (size - 1 - i)) & 0xFFU);
  }
  emit(b.as_span().first(std::min<std::size_t>(size, 8) + 1));
}
RELOCO_API void msgpack_writer::length(unsigned code, std::size_t n) noexcept {
  if (n <= 0xFFU) {
    head(code, n, 1);
  } else if (n <= 0xFFFFU) {
    head(code + 1U, n, 2);
  } else if (n <= 0xFFFFFFFFU) {
    head(code + 2U, n, 4);
  } else {
    fail(error::message_too_large);
  }
}
RELOCO_API void msgpack_writer::open(bool object, std::size_t count) noexcept {
  if (depth_ >= data_max_depth) {
    fail(error::capacity_exceeded);
    return;
  }
  if (count < 16) {
    head((object ? 0x80U : 0x90U) | static_cast<unsigned>(count), 0, 0);
  } else if (count <= 0xFFFFU) {
    head(object ? 0xDEU : 0xDCU, count, 2);
  } else if (count <= 0xFFFFFFFFU) {
    head(object ? 0xDFU : 0xDDU, count, 4);
  } else {
    fail(error::message_too_large);
  }
  objects_.set(depth_, object);
  ++depth_;
}
RELOCO_API void msgpack_writer::close(bool object) noexcept {
  if (!status_) {
    return;
  }
  if (depth_ == 0 || objects_.get(depth_ - 1) != object) {
    fail(error::invalid_state);
    return;
  }
  --depth_;
}

RELOCO_API msgpack_writer &msgpack_writer::null() noexcept {
  head(0xC0, 0, 0);
  return *this;
}
RELOCO_API msgpack_writer &msgpack_writer::boolean(bool v) noexcept {
  head(v ? 0xC3 : 0xC2, 0, 0);
  return *this;
}
RELOCO_API msgpack_writer &msgpack_writer::unsigned_integer(std::uint64_t v) noexcept {
  if (v < 0x80) {
    head(static_cast<unsigned>(v), 0, 0);
  } else if (v <= 0xFFU) {
    head(0xCC, v, 1);
  } else if (v <= 0xFFFFU) {
    head(0xCD, v, 2);
  } else if (v <= 0xFFFFFFFFU) {
    head(0xCE, v, 4);
  } else {
    head(0xCF, v, 8);
  }
  return *this;
}
RELOCO_API msgpack_writer &msgpack_writer::integer(std::int64_t v) noexcept {
  const auto bits = static_cast<std::uint64_t>(v);
  if (v >= 0) {
    return unsigned_integer(bits);
  }
  if (v >= -32) {
    head(static_cast<unsigned>(bits & 0xFFU), 0, 0);
  } else if (v >= INT8_MIN) {
    head(0xD0, bits, 1);
  } else if (v >= INT16_MIN) {
    head(0xD1, bits, 2);
  } else if (v >= INT32_MIN) {
    head(0xD2, bits, 4);
  } else {
    head(0xD3, bits, 8);
  }
  return *this;
}
RELOCO_API msgpack_writer &msgpack_writer::float_bits(std::uint64_t double_bits) noexcept {
  const detail::cbor_float_encoding f = detail::cbor_shortest_float(double_bits);
  if (f.width == 8) {
    head(0xCB, double_bits, 8);
    return *this;
  }
  // There is no half here: what is one is a single too.
  std::uint64_t bits = f.bits;
  if (f.width == 2) {
    const std::uint64_t mant = double_bits & ((std::uint64_t{1} << 52U) - 1U);
    const std::uint64_t exp = double_bits >> 52U & 0x7FFU;
    bits = double_bits >> 63U << 31U | mant >> 29U;
    if (exp == 0x7FF) {
      bits |= std::uint64_t{0xFF} << 23U;
    } else if (exp != 0) {
      bits |= (exp - 1023U + 127U) << 23U;
    }
  }
  head(0xCA, bits, 4);
  return *this;
}
RELOCO_API msgpack_writer &msgpack_writer::string(string_view s) noexcept {
  if (!s.is_valid_utf8()) {
    fail(error::invalid_argument);
    return *this;
  }
  if (s.size() < 32) {
    head(0xA0U | static_cast<unsigned>(s.size()), 0, 0);
  } else {
    length(0xD9, s.size());
  }
  emit(s.as_bytes());
  return *this;
}
RELOCO_API msgpack_writer &msgpack_writer::bytes(span<const std::byte> b) noexcept {
  length(0xC4, b.size());
  emit(b);
  return *this;
}
RELOCO_API msgpack_writer &msgpack_writer::begin_array(std::size_t count) noexcept {
  open(false, count);
  return *this;
}
RELOCO_API msgpack_writer &msgpack_writer::end_array() noexcept {
  close(false);
  return *this;
}
RELOCO_API msgpack_writer &msgpack_writer::begin_object(std::size_t count) noexcept {
  open(true, count);
  return *this;
}
RELOCO_API msgpack_writer &msgpack_writer::end_object() noexcept {
  close(true);
  return *this;
}
RELOCO_API msgpack_writer &msgpack_writer::extension(std::int8_t type, span<const std::byte> data) noexcept {
  switch (data.size()) {
  case 1:
    head(0xD4, 0, 0);
    break;
  case 2:
    head(0xD5, 0, 0);
    break;
  case 4:
    head(0xD6, 0, 0);
    break;
  case 8:
    head(0xD7, 0, 0);
    break;
  case 16:
    head(0xD8, 0, 0);
    break;
  default:
    length(0xC7, data.size());
  }
  head(static_cast<std::uint8_t>(type), 0, 0);
  emit(data);
  return *this;
}
RELOCO_API msgpack_writer &msgpack_writer::timestamp(const civil_time &t) noexcept {
  array<std::byte, 12> b{};
  auto put = [&b](std::uint64_t v, std::size_t at, std::size_t size) noexcept {
    for (std::size_t i = 0; i < size; ++i) {
      b[at + i] = static_cast<std::byte>(v >> (8U * (size - 1 - i)) & 0xFFU);
    }
  };
  const auto seconds = static_cast<std::uint64_t>(t.unix_seconds());
  if (seconds >> 34U != 0) { // before 1970 too
    put(t.nanosecond(), 0, 4);
    put(seconds, 4, 8);
    return extension(-1, b.as_span());
  }
  if (t.nanosecond() == 0 && seconds <= 0xFFFFFFFFU) {
    put(seconds, 0, 4);
    return extension(-1, b.as_span().first(4));
  }
  put(std::uint64_t{t.nanosecond()} << 34U | seconds, 0, 8);
  return extension(-1, b.as_span().first(8));
}

RELOCO_API result<civil_time> msgpack_timestamp(span<const std::byte> data) noexcept {
  const auto get = [&data](std::size_t at, std::size_t size) noexcept {
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < size; ++i) {
      v = v << 8U | std::to_integer<std::uint64_t>(data[at + i]);
    }
    return v;
  };
  std::uint64_t seconds = 0;
  std::uint64_t nanos = 0;
  switch (data.size()) {
  case 4:
    seconds = get(0, 4);
    break;
  case 8:
    nanos = get(0, 8) >> 34U;
    seconds = get(0, 8) & ((std::uint64_t{1} << 34U) - 1U);
    break;
  case 12:
    nanos = get(0, 4);
    seconds = get(4, 8);
    break;
  default:
    return reloco::unexpected(error::bad_message);
  }
  if (nanos > 999'999'999U) {
    return reloco::unexpected(error::bad_message);
  }
  return civil_time::from_unix(static_cast<std::int64_t>(seconds), static_cast<std::uint32_t>(nanos));
}

// ---- reader ---------------------------------------------------------------------------------------------------

RELOCO_API result<data_event> msgpack_reader::next() noexcept {
  if (failed_) {
    return reloco::unexpected(error_);
  }
  auto e = read();
  if (!e) {
    failed_ = true;
    error_ = e.error();
  }
  return e;
}
RELOCO_API result<std::uint64_t> msgpack_reader::number(std::size_t size) noexcept {
  if (in_.size() - pos_ < size) {
    return reloco::unexpected(error::bad_message);
  }
  std::uint64_t v = 0;
  for (std::size_t i = 0; i < size; ++i) {
    v = v << 8U | std::to_integer<std::uint64_t>(in_[pos_ + i]);
  }
  pos_ += size;
  return v;
}
RELOCO_API result<data_event> msgpack_reader::string(data_kind kind, std::uint64_t size) noexcept {
  if (size > in_.size() - pos_) {
    return reloco::unexpected(error::bad_message);
  }
  data_event e;
  e.kind = kind;
  e.value = size;
  e.raw = in_.subspan(pos_, static_cast<std::size_t>(size));
  if (kind == data_kind::text && !e.text().is_valid_utf8()) {
    return reloco::unexpected(error::bad_message);
  }
  pos_ += static_cast<std::size_t>(size);
  count_item();
  return e;
}
RELOCO_API result<data_event> msgpack_reader::container(bool object, std::uint64_t count) noexcept {
  if (depth_ >= data_max_depth) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  // Every item takes at least one byte, so a count that the rest of the input cannot hold is malformed.
  const std::uint64_t items = object ? count * 2U : count;
  if (items > in_.size() - pos_) {
    return reloco::unexpected(error::bad_message);
  }
  if (items > 0xFFFFFFFFU) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  if (depth_ != 0) {
    --count_[depth_ - 1];
  }
  objects_.set(depth_, object);
  count_[depth_] = static_cast<std::uint32_t>(items);
  ++depth_;
  data_event e;
  e.kind = object ? data_kind::begin_object : data_kind::begin_array;
  e.sized = true;
  e.value = count;
  return e;
}
RELOCO_API result<data_event> msgpack_reader::extension(std::uint64_t size) noexcept {
  const auto type = number(1);
  if (!type || size > in_.size() - pos_) {
    return reloco::unexpected(error::bad_message);
  }
  tagged_ = true;
  extension_ = static_cast<std::size_t>(size);
  data_event e;
  e.kind = data_kind::tag;
  e.value = *type < 0x80 ? *type : *type | ~std::uint64_t{0xFF};
  return e;
}

RELOCO_API result<data_event> msgpack_reader::read() noexcept {
  data_event e;
  if (tagged_) {
    tagged_ = false;
    return string(data_kind::bytes, extension_);
  }
  if (depth_ != 0 && count_[depth_ - 1] == 0) {
    --depth_;
    e.kind = objects_.get(depth_) ? data_kind::end_object : data_kind::end_array;
    done_ = depth_ == 0;
    return e;
  }
  if (done_) {
    return e;
  }
  const auto first = number(1);
  if (!first) {
    return reloco::unexpected(first.error());
  }
  const auto code = static_cast<unsigned>(*first);
  if (code < 0x80) {
    e.kind = data_kind::unsigned_integer;
    e.value = code;
    count_item();
    return e;
  }
  if (code >= 0xE0) {
    e.kind = data_kind::integer;
    e.value = std::uint64_t{code} | ~std::uint64_t{0xFF};
    count_item();
    return e;
  }
  if (code < 0xA0) {
    return container(code < 0x90, code & 0x0FU);
  }
  if (code < 0xC0) {
    return string(data_kind::text, code & 0x1FU);
  }
  if (code >= 0xD4 && code <= 0xD8) {
    return extension(std::uint64_t{1} << (code - 0xD4U));
  }

  // What follows the code: nothing, or a number of so many bytes.
  static constexpr array<std::uint8_t, 32> sizes{0, 0, 0, 0, 1, 2, 4, 1, 2, 4, 4, 8, 1, 2, 4, 8,
                                                 1, 2, 4, 8, 0, 0, 0, 0, 0, 1, 2, 4, 2, 4, 2, 4};
  const std::size_t size = sizes[code - 0xC0U];
  const auto n = number(size);
  if (!n) {
    return reloco::unexpected(n.error());
  }
  switch (code) {
  case 0xC0:
    e.kind = data_kind::null;
    break;
  case 0xC1: // never used
    return reloco::unexpected(error::bad_message);
  case 0xC2:
  case 0xC3:
    e.kind = data_kind::boolean;
    e.boolean = code == 0xC3;
    break;
  case 0xC4:
  case 0xC5:
  case 0xC6:
    return string(data_kind::bytes, *n);
  case 0xC7:
  case 0xC8:
  case 0xC9:
    return extension(*n);
  case 0xCA:
    e.kind = data_kind::float_bits;
    e.value = detail::cbor_single_to_double(static_cast<std::uint32_t>(*n));
    break;
  case 0xCB:
    e.kind = data_kind::float_bits;
    e.value = *n;
    break;
  case 0xD9:
  case 0xDA:
  case 0xDB:
    return string(data_kind::text, *n);
  case 0xDC:
  case 0xDD:
    return container(false, *n);
  case 0xDE:
  case 0xDF:
    return container(true, *n);
  default: { // 0xCC to 0xD3: integers, of which the second half has a sign
    const bool negative = code >= 0xD0 && (*n >> (8U * size - 1U)) != 0;
    e.kind = negative ? data_kind::integer : data_kind::unsigned_integer;
    e.value = negative && size < 8 ? *n | (~std::uint64_t{0} << (8U * size)) : *n;
  }
  }
  count_item();
  return e;
}

RELOCO_API result<void> msgpack_reader::skip() noexcept {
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
RELOCO_API result<std::size_t> msgpack_reader::decode_string(const data_event &e, span<std::byte> out) noexcept {
  if (e.raw.size() > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  out.first(e.raw.size()).copy_from(e.raw);
  return e.raw.size();
}
