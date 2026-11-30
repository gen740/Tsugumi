// The HTTPS proxy forwards to this dedicated loopback listener. Each connection carries one
// bounded HTTP exchange. Beast parses framing before the router sees it.
#include "mcp_http_io.hh"

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <chrono>
#include <semaphore>

namespace tsugumi::cli {
namespace {
namespace net = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
using tcp = net::ip::tcp;

auto Exchange(net::io_context& io, tcp::socket socket,
              const std::function<HttpResponse(const HttpRequest&)>& route)
    -> void {
  beast::tcp_stream stream(std::move(socket));
  beast::flat_buffer buffer;
  http::request_parser<http::string_body> parser;
  parser.header_limit(16384);
  parser.body_limit(1024 * 1024);
  stream.expires_after(std::chrono::seconds(10));
  boost::system::error_code ec;
  http::async_read(stream, buffer, parser, [&](auto e, auto) { ec = e; });
  io.run();
  if (ec) return;
  const auto& in = parser.get();
  HttpRequest request{
      std::string(in.method_string()), std::string(in.target()), in.body(), {}};
  HttpResponse response{400, ""};
  bool valid = true;
  for (auto& field : in) {
    std::string name(field.name_string());
    for (auto& c : name)
      if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (!request.headers.emplace(name, std::string(field.value())).second)
      valid = false;
  }
  if (valid) {
    try {
      response = route(request);
    } catch (const std::exception&) {
      response = {503, ""};
    }
  }
  http::response<http::string_body> out{
      static_cast<http::status>(response.status), 11};
  out.set(http::field::cache_control, "no-store");
  out.set("Referrer-Policy", "no-referrer");
  out.set("X-Content-Type-Options", "nosniff");
  out.set("Content-Security-Policy",
          "default-src 'none'; base-uri 'none'; frame-ancestors 'none'");
  out.set(http::field::content_type, "application/json");
  for (const auto& [name, value] : response.headers) out.set(name, value);
  out.keep_alive(false);
  out.body() = std::move(response.body);
  out.prepare_payload();
  io.restart();
  stream.expires_after(std::chrono::seconds(30));
  http::async_write(stream, out, [](auto, auto) {});
  io.run();
}
}  // namespace

auto ServeLoopback(unsigned short port,
                   std::function<HttpResponse(const HttpRequest&)> route)
    -> int {
  net::io_context listener;
  tcp::acceptor acceptor(listener, {net::ip::address_v4::loopback(), port});
  constexpr int kConcurrent = 24;
  std::counting_semaphore<kConcurrent> slots(kConcurrent);
  net::thread_pool pool(kConcurrent);
  for (;;) {
    slots.acquire();
    auto io = std::make_unique<net::io_context>();
    tcp::socket socket(*io);
    acceptor.accept(socket);
    net::post(pool,
              [&, io = std::move(io), socket = std::move(socket)]() mutable {
                try {
                  Exchange(*io, std::move(socket), route);
                } catch (const std::exception&) {
                }
                slots.release();
              });
  }
}
}  // namespace tsugumi::cli
