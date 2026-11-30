#pragma once

#include <zstd.h>

#include <string>
#include <string_view>

#include "tsugumi/util/sqlite.hh"

namespace tsugumi::history_zstd {

inline auto compress(std::string_view bytes, int level) -> std::string {
  std::string packed(ZSTD_compressBound(bytes.size()), '\0');
  const auto n = ZSTD_compress(packed.data(), packed.size(), bytes.data(),
                               bytes.size(), level);
  if (ZSTD_isError(n)) throw sql::Error(ZSTD_getErrorName(n));
  packed.resize(n);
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
