// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file wasi_module.hpp
 * @brief For test_wasm_wasi.cpp and its fuzzer: a module that gives out every function of WASI as its own, so that each
 * can be called with any arguments. */

#include <reloco/wasm_wasi.hpp>

#include <cstddef>
#include <vector>

namespace wasi_module {

using bytes = std::vector<std::byte>;

/** @brief Appends a number in the way of WebAssembly (LEB128). */
inline void put_number(bytes &out, std::size_t n) {
  do {
    out.push_back(static_cast<std::byte>((n & 127U) | (n > 127U ? 128U : 0U)));
    n >>= 7U;
  } while (n != 0);
}
inline void put_text(bytes &out, reloco::string_view s) {
  put_number(out, s.size());
  for (const std::byte b : s.as_bytes()) {
    out.push_back(b);
  }
}
inline void put_section(bytes &out, unsigned id, const bytes &body) {
  out.push_back(static_cast<std::byte>(id));
  put_number(out, body.size());
  for (const std::byte b : body) {
    out.push_back(b);
  }
}
/** @brief Appends a type of functions, from the letters of `host_function::signature`. */
inline void put_type(bytes &out, reloco::string_view letters) {
  out.push_back(std::byte{0x60});
  const std::size_t middle = letters.find('>');
  for (const reloco::string_view side : {letters.substr(0, middle), letters.substr(middle).substr(1)}) {
    put_number(out, side.size());
    for (const char c : side) {
      out.push_back(c == 'I' ? std::byte{0x7E} : std::byte{0x7F});
    }
  }
}

/** @brief The module. It has a memory of one page, which cannot grow. */
inline bytes make() {
  const auto &all = reloco::wasm::wasi::functions;
  bytes types;
  bytes imports;
  bytes exports;
  put_number(types, all.size());
  put_number(imports, all.size());
  put_number(exports, all.size());
  for (std::size_t i = 0; i < all.size(); ++i) {
    put_type(types, all[i].signature);
    put_text(imports, all[i].module);
    put_text(imports, all[i].name);
    imports.push_back(std::byte{0});
    put_number(imports, i);
    put_text(exports, all[i].name);
    exports.push_back(std::byte{0});
    put_number(exports, i);
  }
  bytes out;
  for (const unsigned b : {0U, 0x61U, 0x73U, 0x6DU, 1U, 0U, 0U, 0U}) {
    out.push_back(static_cast<std::byte>(b));
  }
  put_section(out, 1, types);
  put_section(out, 2, imports);
  put_section(out, 5, {std::byte{1}, std::byte{1}, std::byte{1}, std::byte{1}});
  put_section(out, 7, exports);
  return out;
}

} // namespace wasi_module
