#pragma once
#include <functional>
#include <map>
#include <string>

namespace tsugumi::cli {
struct HttpRequest {
  std::string method, target, body;
  std::map<std::string, std::string> headers;
  auto Header(const std::string& name) const -> std::string {
    auto it = headers.find(name);
    return it == headers.end() ? "" : it->second;
  }
};
struct HttpResponse {
  unsigned status;
  std::string body;
  std::map<std::string, std::string> headers = {};
};
auto ServeLoopback(unsigned short port,
                   std::function<HttpResponse(const HttpRequest&)> route)
    -> int;
}  // namespace tsugumi::cli
