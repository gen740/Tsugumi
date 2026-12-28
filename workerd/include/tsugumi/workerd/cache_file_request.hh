#pragma once

#include "tsugumi/workerd/cache_relay_store.hh"
#include "tsugumi/workerd/protocol.hh"

namespace tsugumi::workerd {
inline auto cache_file_request(CacheRelay::Method method,
                               const std::string& path, uint64_t size)
    -> R::CacheFileRequestT {
  R::CacheFileRequestT body;
  switch (method) {
    case CacheRelay::Method::head:
      body.method = R::CacheMethod::Head;
      break;
    case CacheRelay::Method::get:
      body.method = R::CacheMethod::Get;
      break;
    case CacheRelay::Method::put:
      body.method = R::CacheMethod::Put;
      break;
  }
  body.path = path;
  body.size = size;
  return body;
}
}  // namespace tsugumi::workerd
