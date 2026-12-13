#pragma once

#include <zstd.h>

#include <string>
#include <string_view>

#include "tsugumi/util/sqlite.hh"

namespace tsugumi::history_zstd {

inline auto compress(std::string_view bytes, int level) -> std::string {
  std::string packed;
  size_t n = 0;
  packed.resize_and_overwrite(ZSTD_compressBound(bytes.size()),
                              [&](char* data, size_t capacity) noexcept {
    n = ZSTD_compress(data, capacity, bytes.data(), bytes.size(), level);
    return ZSTD_isError(n) ? size_t{0} : n;
  });
  if (ZSTD_isError(n)) throw sql::Error(ZSTD_getErrorName(n));
  return packed;
}

inline auto decompress(std::string_view packed, size_t size, const char* error)
    -> std::string {
  std::string plain;
  size_t n = 0;
  plain.resize_and_overwrite(size, [&](char* data, size_t) noexcept {
    n = ZSTD_decompress(data, size, packed.data(), packed.size());
    return n == size ? size : 0;
  });
  if (n != size || ZSTD_isError(n)) throw sql::Error(error);
  return plain;
}

}  // namespace tsugumi::history_zstd
