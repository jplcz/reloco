// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Definitions apart from the declarations in D4_named_lifetimes.cpp, as a library's source file would hold them.

namespace d4 {
inline const char *plain_reader::peek() const { return at_; }
inline const char *reader::peek() const { return at_; }
inline const char *buffer::first() const { return in_ != nullptr ? in_ : own_; }
inline const char *named_buffer::first() const { return in_ != nullptr ? in_ : own_; }
inline const char *pool_reader::peek() const { return at_; }
inline std::string_view first_text(std::span<const op> ops) { return ops.empty() ? std::string_view{} : ops[0].text; }
inline std::string_view named_text(std::span<const op> ops) { return ops.empty() ? std::string_view{} : ops[0].text; }
inline const op &first_op(std::span<const op> ops) { return ops[0]; }
} // namespace d4

namespace d4v {
inline std::string_view view::text() const { return {memory_.data(), memory_.size() - 1U}; }
} // namespace d4v

namespace d4 {
inline std::span<const int> pair_reader::left() const { return left_; }
inline std::span<const int> pair_reader::right() const { return right_; }
} // namespace d4
