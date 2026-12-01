// The listener's relay of one job's binary cache file requests to its host.
#include "cache_file_relay.hh"

#include <poll.h>

#include <algorithm>
#include <cerrno>
#include <stdexcept>
#include <string>

#include "tsugumi/rpc/frame.hh"
#include "tsugumi/workerd/protocol.hh"

namespace tsugumi::workerd {

auto relay_cache_files(int channel, int stopping_fd, peer_tls::Stream& tls)
    -> void {
  namespace frame = tsugumi::rpc::frame;
  const auto response = [&] {
    auto bytes = tls.Read(frame_length(tls.Read(4)));
    auto message = decode(bytes);
    const auto* reply = message->payload.AsReply();
    const auto* file = reply ? reply->body.AsCacheFile() : nullptr;
    frame::Write(channel, bytes, kMaxFrame);
    if (!file) throw std::runtime_error("binary cache relay ended");
    return *file;
  };
  for (;;) {
    pollfd wait[]{{channel, POLLIN, 0}, {stopping_fd, POLLIN, 0}};
    const auto signalled = ::poll(wait, 2, -1);
    if (signalled < 0 && errno == EINTR) continue;
    if (signalled <= 0 || wait[1].revents) return;
    auto bytes = frame::Read(channel, kMaxFrame);
    if (!bytes) return;
    auto message = decode(*bytes);
    auto* request = message->payload.AsRequest();
    auto* file = request ? request->body.AsCacheFileRequest() : nullptr;
    if (!file) throw std::runtime_error("invalid binary cache relay request");
    tls.Write(length_prefix(static_cast<uint32_t>(bytes->size())) + *bytes);
    auto result = response();
    if (file->method == R::CacheMethod::Put && result.status == 100) {
      std::string chunk;
      for (auto remaining = file->size; remaining > 0;) {
        chunk.resize(std::min<uint64_t>(remaining, kChunkBytes));
        if (frame::ReadExact(channel, chunk.data(), chunk.size()) !=
            chunk.size())
          throw std::runtime_error("incomplete binary cache upload");
        tls.Write(chunk);
        remaining -= chunk.size();
      }
      result = response();
    } else if (file->method == R::CacheMethod::Get && result.status == 200) {
      for (auto remaining = result.size; remaining > 0;) {
        const auto chunk = tls.Read(std::min<uint64_t>(remaining, kChunkBytes));
        frame::WriteAll(channel, chunk.data(), chunk.size());
        remaining -= chunk.size();
      }
    }
  }
}

}  // namespace tsugumi::workerd
