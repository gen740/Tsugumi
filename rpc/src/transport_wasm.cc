#include <emscripten/eventloop.h>
#include <emscripten/websocket.h>

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

#include "tsugumi/rpc/client_transport.hh"

namespace tsugumi::client {
namespace {

class BrowserTransport final : public Transport {
  struct State : std::enable_shared_from_this<State> {
    explicit State(TransportOptions value) : options(std::move(value)) {}
    TransportOptions options;
    TransportEvents events;
    EMSCRIPTEN_WEBSOCKET_T socket = 0;
    using Clock = std::chrono::steady_clock;
    std::optional<Clock::time_point> armed;
    int timer = 0;
    bool opened = false;
    bool closed = false;

    auto Arm() -> void {
      if (closed) return;
      const auto next = events.deadline ? events.deadline() : std::nullopt;
      if (next == armed) return;
      if (armed) emscripten_clear_timeout(timer);
      armed = next;
      if (!next) return;
      const auto ms = std::chrono::ceil<std::chrono::milliseconds>(*next - Clock::now());
      timer = emscripten_set_timeout(
          +[](void* context) {
            auto current = static_cast<State*>(context)->shared_from_this();
            current->armed.reset();
            if (current->events.tick) current->events.tick();
            current->Arm();
          },
          std::clamp<int64_t>(ms.count(), 0, std::numeric_limits<int>::max()), this);
    }

    auto End(Error error) -> void {
      if (closed) return;
      closed = true;
      opened = false;
      if (armed) {
        emscripten_clear_timeout(timer);
        armed.reset();
      }
      if (socket > 0) {
        emscripten_websocket_set_onopen_callback(socket, nullptr, nullptr);
        emscripten_websocket_set_onmessage_callback(socket, nullptr, nullptr);
        emscripten_websocket_set_onerror_callback(socket, nullptr, nullptr);
        emscripten_websocket_set_onclose_callback(socket, nullptr, nullptr);
        emscripten_websocket_close(socket, 1000, "");
        emscripten_websocket_delete(socket);
        socket = 0;
      }
      if (events.closed) events.closed(std::move(error));
    }
  };

 public:
  explicit BrowserTransport(TransportOptions options)
      : state_(std::make_shared<State>(std::move(options))) {}
  ~BrowserTransport() override { Close(); }

  auto Start(TransportEvents events) -> void override {
    auto state = state_;
    if (state->socket || state->closed)
      throw std::runtime_error("transport already started");
    if (!emscripten_websocket_is_supported())
      throw std::runtime_error("WebSocket is unavailable");
    state->events = std::move(events);
    const auto& protocol = state->options.subprotocol;
    EmscriptenWebSocketCreateAttributes attributes{};
    attributes.url = state->options.endpoint.c_str();
    attributes.protocols = protocol.c_str();
    attributes.createOnMainThread = false;
    state->socket = emscripten_websocket_new(&attributes);
    if (state->socket <= 0)
      throw std::runtime_error("cannot create browser WebSocket");
    emscripten_websocket_set_onopen_callback(
        state->socket, state.get(),
        +[](int, const EmscriptenWebSocketOpenEvent*, void* context) {
          auto current = static_cast<State*>(context)->shared_from_this();
          if (!current->closed) {
            current->opened = true;
            if (current->events.opened) current->events.opened();
          }
          return true;
        });
    emscripten_websocket_set_onmessage_callback(
        state->socket, state.get(),
        +[](int, const EmscriptenWebSocketMessageEvent* event, void* context) {
          auto current = static_cast<State*>(context)->shared_from_this();
          if (current->closed) return true;
          if (event->isText || !event->numBytes ||
              event->numBytes > current->options.max_frame_bytes) {
            current->End(
                {ErrorCode::Protocol, "invalid WebSocket RPC message"});
          } else if (current->events.received) {
            current->events.received(
                Bytes(event->data, event->data + event->numBytes));
            current->Arm();
          }
          return true;
        });
    emscripten_websocket_set_onerror_callback(
        state->socket, state.get(),
        +[](int, const EmscriptenWebSocketErrorEvent*, void* context) {
          auto current = static_cast<State*>(context)->shared_from_this();
          current->End({ErrorCode::Transport, "WebSocket connection failed"});
          return true;
        });
    emscripten_websocket_set_onclose_callback(
        state->socket, state.get(),
        +[](int, const EmscriptenWebSocketCloseEvent*, void* context) {
          auto current = static_cast<State*>(context)->shared_from_this();
          current->End({ErrorCode::Closed, "WebSocket connection closed"});
          return true;
        });
  }

  auto DeadlineChanged() -> void override { state_->Arm(); }

  auto Send(Bytes bytes) -> Error override {
    if (!state_->opened || state_->closed)
      return {ErrorCode::Closed, "WebSocket is not open"};
    if (bytes.empty() || bytes.size() > state_->options.max_frame_bytes)
      return {ErrorCode::InvalidArgument, "RPC message exceeds its limit"};
    if (emscripten_websocket_send_binary(state_->socket, bytes.data(),
                                         static_cast<uint32_t>(bytes.size())) !=
        EMSCRIPTEN_RESULT_SUCCESS)
      return {ErrorCode::Transport, "WebSocket send failed"};
    return {};
  }

  auto Close() -> void override {
    auto state = state_;
    state->End({ErrorCode::Closed, "RPC connection closed"});
  }

 private:
  std::shared_ptr<State> state_;
};

}  // namespace

auto MakeTransport(const TransportOptions& options)
    -> std::shared_ptr<Transport> {
  if (!options.endpoint.starts_with("ws://") &&
      !options.endpoint.starts_with("wss://"))
    throw std::invalid_argument("browser RPC requires a WebSocket endpoint");
  return std::make_shared<BrowserTransport>(options);
}

}  // namespace tsugumi::client
