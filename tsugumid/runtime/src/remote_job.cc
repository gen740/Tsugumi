#include "remote_job.hh"

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "tsugumi/protocol/trace_codec.hh"
#if defined(__linux__)
#include <linux/vm_sockets.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sstream>

#include "model.hh"
#include "tsugumi/rpc/unix_socket.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/text.hh"

namespace tsugumi {
namespace {

namespace R = Tsugumi::RemoteWorker;
namespace W = Tsugumi::Worker;

auto view_uuid(const W::ViewUuid* value) -> ViewUuid {
  ViewUuid id{};
  if (value) std::ranges::copy(*value->bytes(), id.begin());
  return id;
}

auto pack_view_uuid(const ViewUuid& id) -> std::unique_ptr<W::ViewUuid> {
  return std::make_unique<W::ViewUuid>(
      flatbuffers::span<const uint8_t, 16>(id));
}

struct Connection {
  int fd;
  ~Connection() {
    if (fd >= 0) ::close(fd);
  }
};

auto check_broker_stop(std::stop_token stopped, std::stop_token cancel,
                       bool upload) -> void {
  if (stopped.stop_requested())
    throw BrokerDisconnected("execution broker stopped for shutdown");
  if (cancel.stop_requested()) {
    if (upload)
      throw Failed(FailureKind::cancelled, "remote upload cancelled");
    throw BrokerDisconnected("execution broker request interrupted");
  }
}

struct BrokerIo {
  std::stop_token stopped, cancel;
  int wake;
  bool upload;

  auto check() const -> void { check_broker_stop(stopped, cancel, upload); }

  auto wait(int fd, short events) const -> void {
    pollfd ready[]{{fd, events, 0}, {wake, POLLIN, 0}};
    int n;
    do {
      n = ::poll(ready, 2, -1);
    } while (n < 0 && errno == EINTR);
    check();
    if (n < 0)
      throw BrokerDisconnected("execution broker socket poll failed");
  }
};

auto socket_for(int family, const sockaddr* address, socklen_t length,
                const BrokerIo& io) -> int {
  io.check();
  const int fd = ::socket(family, SOCK_STREAM, 0);
  if (fd < 0) throw BrokerDisconnected("cannot open execution broker socket");
  Connection socket{fd};
  if (::fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 ||
      ::fcntl(fd, F_SETFL, O_NONBLOCK) < 0)
    throw BrokerDisconnected("cannot configure execution broker socket");
#ifdef SO_NOSIGPIPE
  const int no_sigpipe = 1;
  ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof no_sigpipe);
#endif
  bool connected = ::connect(fd, address, length) == 0;
  if (!connected && errno == EINPROGRESS) {
    io.wait(fd, POLLOUT);
    int error = 0;
    socklen_t size = sizeof error;
    connected = ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) == 0 &&
                error == 0;
  }
  if (!connected)
    throw BrokerDisconnected("cannot connect to execution broker");
  socket.fd = -1;
  return fd;
}

auto send_exact(int fd, std::string_view bytes, const BrokerIo& io) -> void {
#ifdef MSG_NOSIGNAL
  constexpr int flags = MSG_NOSIGNAL;
#else
  constexpr int flags = 0;
#endif
  while (!bytes.empty()) {
    io.check();
    const ssize_t n = ::send(fd, bytes.data(), bytes.size(), flags);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      io.wait(fd, POLLOUT);
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0)
      throw BrokerDisconnected("execution broker disconnected during request");
    bytes.remove_prefix(static_cast<size_t>(n));
  }
}

auto read_exact(int fd, char* out, size_t size, const BrokerIo& io) -> void {
  while (size > 0) {
    io.check();
    const ssize_t n = ::read(fd, out, size);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      io.wait(fd, POLLIN);
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0)
      throw BrokerDisconnected("execution broker disconnected during response");
    out += n;
    size -= static_cast<size_t>(n);
  }
}

auto environment(const char* name) -> std::string {
  const char* value = std::getenv(name);
  return value ? value : "";
}

auto connect_broker(std::string_view endpoint,
                    [[maybe_unused]] bool has_capability, const BrokerIo& io)
    -> int {
  if (endpoint.starts_with("unix:")) {
    const std::string_view path = endpoint.substr(5);
    if (path.empty() || path.front() != '/')
      throw BrokerDisconnected("invalid execution broker Unix socket path");
    sockaddr_un address{};
    try {
      address = unix_socket::Address(std::string(path));
    } catch (const std::runtime_error& error) {
      throw BrokerDisconnected(error.what());
    }
    return socket_for(AF_UNIX, reinterpret_cast<const sockaddr*>(&address),
                      sizeof address, io);
  }
#if defined(__linux__)
  if (endpoint.starts_with("vsock:")) {
    const std::string_view text = endpoint.substr(6);
    uint32_t port = 0;
    auto [end, ec] =
        std::from_chars(text.data(), text.data() + text.size(), port);
    if (ec != std::errc{} || end != text.data() + text.size() || port == 0 ||
        !has_capability)
      throw BrokerDisconnected(
          "invalid authenticated execution broker vsock endpoint");
    sockaddr_vm address{};
    address.svm_family = AF_VSOCK;
    address.svm_cid = VMADDR_CID_HOST;
    address.svm_port = port;
    return socket_for(AF_VSOCK, reinterpret_cast<const sockaddr*>(&address),
                      sizeof address, io);
  }
#endif
  throw BrokerDisconnected("no execution broker endpoint is configured");
}

template <typename T>
auto command(T body, std::string_view service = {},
             std::string_view instance = {}, std::string_view job = {})
    -> R::RequestT {
  R::RequestT q;
  q.service = service;
  q.instance_id = instance;
  q.job_id = job;
  q.body.Set(std::move(body));
  return q;
}
auto job_state(const R::ReplyT& reply) -> RemoteJobState {
  const auto* j = reply.body.AsJobStatus();
  if (!j) throw BrokerDisconnected("expected remote job status");
  const auto* name = R::EnumNameJobState(j->state);
  if (!name || !*name) throw BrokerDisconnected("unknown remote job state");
  auto state = text::lowercase(name);
  if (j->log_bytes.size() > workerd::kLogChunkBytes)
    throw BrokerDisconnected("remote log slice exceeds its limit");
  if (!j->displays.empty() && (j->displays.size() != 1 || !j->display_sequence))
    throw BrokerDisconnected("invalid remote view message sequence");
  std::vector<WorkerDisplayData> displays;
  displays.reserve(j->displays.size());
  for (const auto& display : j->displays) {
    const auto session = view_uuid(display->session.get());
    if (session == ViewUuid{} || display->bytes.size() > TSUGUMI_MESSAGE_MAX)
      throw BrokerDisconnected("invalid remote view message");
    displays.push_back(
        {session, std::string(display->bytes.begin(), display->bytes.end()),
         display->view_request_id});
  }
  std::map<ViewUuid, uint64_t> credits;
  for (const auto& entry : j->view_input_credits)
    credits.emplace(view_uuid(entry->address.get()), entry->released);
  std::optional<WorkerViewRequest> view_request;
  if (const auto& control = j->view_request) {
    if (!control->request_id || control->kind > W::ViewControlKind::MAX)
      throw BrokerDisconnected("invalid remote view control request");
    view_request =
        WorkerViewRequest{control->request_id,
                          static_cast<ViewControlKind>(control->kind),
                          control->view,
                          control->mode,
                          control->flags,
                          control->width,
                          control->height,
                          view_uuid(control->session.get()),
                          view_uuid(control->route.get()),
                          control->x,
                          control->y};
  }
  return {std::move(state),
          j->fingerprint,
          j->result_sha256,
          j->diagnostic,
          j->transfer_name,
          j->transfer_done,
          j->transfer_total,
          j->log_truncated,
          j->log_offset,
          j->log_size,
          std::string(j->log_bytes.begin(), j->log_bytes.end()),
          j->secrets_wanted,
          std::move(displays),
          j->display_pending,
          j->display_sequence,
          j->view_input_ready,
          std::move(credits),
          j->artifact_wanted,
          std::move(view_request),
          j->cache_settings_wanted,
          j->activity,
          j->activity_detail,
          j->building,
          j->cpu_ms};
}
auto require_ack(const R::ReplyT& reply) -> void {
  if (!reply.body.AsAck())
    throw BrokerDisconnected("expected remote worker acknowledgement");
}
}  // namespace

RemoteJobClient::RemoteJobClient()
    : core_life_id_(crypto::random_token(32)),
      endpoint_(environment("TSUGUMI_EXECUTION_BROKER")),
      capability_file_(
          environment("TSUGUMI_EXECUTION_BROKER_CAPABILITY_FILE")) {}

RemoteJobClient::~RemoteJobClient() { stop(); }

auto RemoteJobClient::request(R::RequestT q, std::stop_token cancel,
                              CacheRelay::Source cache_upload,
                              CacheRelay::Sink cache_download) const
    -> R::ReplyT {
  q.core_life_id = core_life_id_;
  const bool upload = q.body.type == R::RequestBody::PutBlobRequest;
  const auto* cache_file = q.body.AsCacheFileRequest();
  const uint64_t cache_size = cache_file ? cache_file->size : 0;
  int wake[2];
  if (::pipe(wake) < 0)
    throw BrokerDisconnected("cannot open execution broker wake pipe");
  Connection reader{wake[0]}, writer{wake[1]};
  if (::fcntl(reader.fd, F_SETFD, FD_CLOEXEC) < 0 ||
      ::fcntl(writer.fd, F_SETFD, FD_CLOEXEC) < 0)
    throw BrokerDisconnected("cannot configure execution broker wake pipe");
  const BrokerIo io{stopped_.get_token(), cancel, reader.fd, upload};
  const auto wake_io = [&] {
    while (::write(writer.fd, "x", 1) < 0 && errno == EINTR) {}
  };
  std::stop_callback shutdown(io.stopped, wake_io);
  std::stop_callback interrupt(io.cancel, wake_io);
  auto endpoint = endpoint_;
  if (q.body.AsCancelRequest()) {
    if (endpoint.starts_with("unix:")) endpoint += ".c";
    if (endpoint == "vsock:1027") endpoint = "vsock:1028";
  }
  Connection socket{connect_broker(endpoint, !capability_file_.empty(), io)};
  auto capability = fs::read_file(capability_file_);
  if (!capability || capability->empty() || capability->size() > 256)
    throw BrokerDisconnected("cannot read execution broker capability");
  R::BrokerRequestT broker;
  broker.capability = *capability;
  const auto* poll = q.body.AsStatusRequest();
  const bool view_message = q.body.AsViewSendRequest() ||
                            (poll && (poll->view_reply || poll->display_after ||
                                      !poll->display_credits.empty()));
  broker.request = std::make_unique<R::RequestT>(std::move(q));
  R::MessageT message;
  message.payload.Set(std::move(broker));
  const auto bytes = workerd::encode(std::move(message));
  send_exact(socket.fd,
             workerd::length_prefix(static_cast<uint32_t>(bytes.size())), io);
  send_exact(socket.fd, bytes, io);
  trace::Link link;
  if (!view_message)
    trace::Observe(link, "project core", "hostd execution broker", true, bytes,
                   &trace::kFlatBufferCodec);
  const auto receive_frame = [&] {
    std::string prefix(4, '\0');
    read_exact(socket.fd, prefix.data(), prefix.size(), io);
    std::string frame(workerd::frame_length(prefix), '\0');
    read_exact(socket.fd, frame.data(), frame.size(), io);
    return frame;
  };
  auto response = receive_frame();
  auto incoming = workerd::decode(response);
  auto* reply = incoming->payload.AsReply();
  if (!reply) throw BrokerDisconnected("expected execution broker reply");
  if (auto* file = reply->body.AsCacheFile(); file && file->status == 100) {
    if (!cache_upload)
      throw BrokerDisconnected("unexpected binary cache upload request");
    std::vector<char> chunk(
        std::min<uint64_t>(cache_size, workerd::kChunkBytes));
    for (auto remaining = cache_size; remaining > 0;) {
      const auto count = cache_upload(
          std::span(chunk).first(std::min<uint64_t>(remaining, chunk.size())));
      if (count == 0 || count > remaining || count > chunk.size())
        throw BrokerDisconnected("invalid binary cache upload size");
      send_exact(socket.fd, std::string_view(chunk.data(), count), io);
      remaining -= count;
    }
    response = receive_frame();
    incoming = workerd::decode(response);
    reply = incoming->payload.AsReply();
    if (!reply) throw BrokerDisconnected("expected binary cache upload result");
  }
  if (const auto* file = reply->body.AsCacheFile();
      file && file->status == 200 && cache_download) {
    std::vector<char> chunk(
        std::min<uint64_t>(file->size, workerd::kChunkBytes));
    for (auto remaining = file->size; remaining > 0;) {
      const auto count = std::min<uint64_t>(remaining, chunk.size());
      read_exact(socket.fd, chunk.data(), count, io);
      cache_download(std::string_view(chunk.data(), count));
      remaining -= count;
    }
  }
  const auto* status = reply->body.AsJobStatus();
  if (!view_message &&
      (!status ||
       (!status->view_request && !status->display_pending &&
        status->displays.empty() && status->view_input_credits.empty())))
    trace::Observe(link, "hostd execution broker", "project core", false,
                   response, &trace::kFlatBufferCodec);
  if (const auto* error = reply->body.AsFailure()) {
    switch (error->code) {
      case R::ErrorCode::InstanceChanged:
        throw BrokerInstanceChanged(error->message);
      case R::ErrorCode::RegistrationChanged:
        throw BrokerDisconnected(error->message);
      case R::ErrorCode::Rejected:
      case R::ErrorCode::Invalid:
        throw BrokerRequestRejected(error->message);
      default:
        throw std::runtime_error("remote worker: " + error->message);
    }
  }
  return std::move(*reply);
}
auto RemoteJobClient::forget_settings() const -> void {
  std::lock_guard lock(settings_mutex_);
  catalog_.reset();
  cache_settings_.clear();
}
auto RemoteJobClient::catalog(std::stop_token stop, bool recent) const
    -> std::vector<RemoteTarget> {
  if (!enabled()) return {};
  if (recent) {
    std::lock_guard lock(settings_mutex_);
    if (catalog_ && Clock::now() - catalog_->first < kSettingsAge)
      return catalog_->second;
  }
  const auto read_at = Clock::now();
  auto reply = request(command(R::CatalogRequestT{}), stop);
  const auto* catalog = reply.body.AsCatalog();
  if (!catalog) throw BrokerDisconnected("expected execution broker catalog");
  std::vector<RemoteTarget> targets;
  for (const auto& t : catalog->services) {
    const auto& c = *t->capabilities;
    targets.push_back({t->id,
                       c.native_system,
                       c.systems,
                       c.server_id,
                       t->available,
                       c.resource_limits,
                       c.max_jobs,
                       t->unavailable_reason,
                       false,
                       false,
                       t->probe_revision,
                       c.worker_contract.value_or(0),
                       {c.cpu_capacity_millis, c.memory_capacity_bytes},
                       kRemoteDevicesUnavailable});
  }
  if (recent) {
    std::lock_guard lock(settings_mutex_);
    catalog_.emplace(read_at, targets);
  }
  return targets;
}
auto RemoteJobClient::probe(std::string_view service,
                            std::string_view registered_server,
                            std::stop_token stop) const
    -> RemoteProbe {
  R::ReplyT reply;
  try {
    reply = request(command(R::ProbeRequestT{}, service), stop);
  } catch (const BrokerRequestRejected& error) {
    throw Failed(FailureKind::unsupported, error.what());
  } catch (const BrokerDisconnected&) {
    if (stop.stop_requested())
      throw Failed(FailureKind::cancelled, "worker selection cancelled");
    throw;
  }
  const auto* caps = reply.body.AsCapabilities();
  if (!caps) throw BrokerDisconnected("expected worker capabilities");
  const auto& c = *caps;
  // The catalog may have been replaced before the broker received this probe.
  if (c.server_id != registered_server)
    throw Failed(FailureKind::unsupported,
                 "The remote worker's server ID changed. Verify the registered "
                 "endpoint.");
  return {c.native_system, c.instance_id,
          c.systems,       c.resource_limits,
          c.max_jobs,      c.active_jobs,
          c.probe_life,    {c.cpu_capacity_millis, c.memory_capacity_bytes}};
}
auto RemoteJobClient::cache_settings(std::string_view service,
                                     std::stop_token stop) const
    -> R::CacheSettingsT {
  const auto unpack = [](const std::string& packed) {
    R::CacheSettingsT settings;
    flatbuffers::GetRoot<R::CacheSettings>(packed.data())->UnPackTo(&settings);
    return settings;
  };
  {
    std::lock_guard lock(settings_mutex_);
    if (const auto found = cache_settings_.find(service);
        found != cache_settings_.end() &&
        Clock::now() - found->second.first < kSettingsAge)
      return unpack(found->second.second);
  }
  const auto read_at = Clock::now();
  auto reply = request(command(R::CacheSettingsRequestT{}, service), stop);
  auto* settings = reply.body.AsCacheSettings();
  if (!settings || !settings->push)
    throw BrokerDisconnected("missing cache settings");
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(R::CacheSettings::Pack(builder, settings));
  std::lock_guard lock(settings_mutex_);
  cache_settings_.insert_or_assign(
      std::string(service),
      std::pair{read_at,
                std::string(reinterpret_cast<const char*>(
                                builder.GetBufferPointer()),
                            builder.GetSize())});
  return std::move(*settings);
}
auto RemoteJobClient::cache_file(std::string_view service,
                                 CacheRelay::Method method,
                                 const std::string& path, uint64_t size,
                                 CacheRelay::Source upload,
                                 CacheRelay::Sink download,
                                 std::stop_token stop) const -> bool {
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
  const auto reply = request(command(std::move(body), service), stop,
                             std::move(upload), std::move(download));
  const auto* file = reply.body.AsCacheFile();
  if (!file) throw BrokerDisconnected("expected a binary cache file reply");
  if (file->status == 404) return false;
  if (file->status != 200)
    throw BrokerRequestRejected("built-in binary cache request failed");
  return true;
}
auto RemoteJobClient::prefetch(const RemoteTarget& target,
                               Tsugumi::Data::PrefetchBatchT batch,
                               std::stop_token stop) const
    -> Tsugumi::Data::PrefetchPageT {
  const auto live = probe(target.id, target.server_id, stop);
  const auto id = batch.job_id;
  auto reply =
      request(command(std::move(batch), target.id, live.instance, id), stop);
  auto* page = reply.body.AsPrefetchPage();
  if (!page || page->job_id != id)
    throw BrokerDisconnected("Expected this worker's prefetch page");
  return std::move(*page);
}

auto RemoteJobClient::probe_lookup(std::string_view service,
                                   std::string_view key, std::string_view life,
                                   std::stop_token stop) const
    -> R::CardProbeCachedT {
  R::CardProbeLookupT query;
  query.key = key;
  query.life = life;
  auto reply = request(command(std::move(query), service), stop);
  auto* cached = reply.body.AsCardProbeCached();
  if (!cached) throw BrokerDisconnected("expected worker probe cache reply");
  return std::move(*cached);
}

auto RemoteJobClient::probe_publish(
    std::string_view service, std::string_view key, std::string_view life,
    std::string_view revision, const Tsugumi::Data::WorkerProbeResultT& result,
    const std::vector<std::string>& card, std::stop_token stop) const -> void {
  R::CardProbePublishT query;
  query.key = key;
  query.life = life;
  query.revision = revision;
  query.card = card;
  query.result = std::make_unique<Tsugumi::Data::WorkerProbeResultT>(result);
  request(command(std::move(query), service), stop);
}

auto RemoteJobClient::put_blob(std::string_view service,
                               std::string_view instance, std::string_view job,
                               std::string_view digest, uint64_t size,
                               std::istream& contents,
                               std::stop_token cancel,
                               const TransferProgress& progress) const -> void {
  if (size > workerd::kMaxBlob)
    throw std::runtime_error("upload exceeds 64 GiB");
  uint64_t offset = 0;
  if (progress) progress(0, size);
  do {
    check_broker_stop(stopped_.get_token(), cancel, true);
    R::PutBlobRequestT chunk;
    chunk.digest = digest;
    chunk.total = size;
    chunk.offset = offset;
    chunk.bytes.resize(static_cast<size_t>(
        std::min<uint64_t>(size - offset, workerd::kChunkBytes)));
    if (!chunk.bytes.empty()) {
      contents.read(reinterpret_cast<char*>(chunk.bytes.data()),
                    static_cast<std::streamsize>(chunk.bytes.size()));
      if (static_cast<size_t>(contents.gcount()) != chunk.bytes.size())
        throw std::runtime_error("truncated upload");
    }
    offset += chunk.bytes.size();
    require_ack(
        request(command(std::move(chunk), service, instance, job), cancel));
    if (progress) progress(offset, size);
  } while (offset < size);
}
auto RemoteJobClient::get_blob(std::string_view service,
                               std::string_view instance, std::string_view job,
                               std::string_view digest,
                               std::ostream& destination, uint64_t limit,
                               std::optional<uint64_t> expected_size,
                               std::stop_token stop,
                               const TransferProgress& progress) const -> void {
  crypto::Sha256 hash;
  uint64_t offset = 0, total = 0;
  do {
    check_broker_stop(stopped_.get_token(), stop, false);
    R::GetBlobRequestT chunk;
    chunk.digest = digest;
    chunk.offset = offset;
    chunk.limit = workerd::kChunkBytes;
    auto reply =
        request(command(std::move(chunk), service, instance, job), stop);
    const auto* body = reply.body.AsBlobChunk();
    if (!body || body->digest != digest || body->offset != offset ||
        (offset ? body->total != total
                : !expected_size && body->total > limit) ||
        body->bytes.size() > body->total - offset ||
        body->bytes.size() > workerd::kChunkBytes ||
        (body->bytes.empty() && offset < body->total))
      throw BrokerDisconnected("invalid remote blob chunk");
    if (!offset && expected_size && body->total != *expected_size)
      throw std::runtime_error("remote result size mismatch");
    total = body->total;
    if (progress && !offset) progress(0, total);
    hash.update(body->bytes.data(), body->bytes.size());
    destination.write(reinterpret_cast<const char*>(body->bytes.data()),
                      static_cast<std::streamsize>(body->bytes.size()));
    if (!destination) throw std::runtime_error("cannot store remote blob");
    offset += body->bytes.size();
    if (progress) progress(offset, total);
  } while (offset < total);
  if (hash.finish_hex() != digest)
    throw std::runtime_error("remote blob failed SHA-256 verification");
}
auto RemoteJobClient::submit(std::string_view service,
                             std::string_view instance, std::string_view job,
                             std::string_view spec, std::stop_token stop) const -> RemoteJobState {
  R::SubmitRequestT body;
  body.spec.assign(spec.begin(), spec.end());
  return job_state(request(command(std::move(body), service, instance, job), stop));
}
auto RemoteJobClient::deliver_artifact(std::string_view service,
                                       std::string_view instance,
                                       std::string_view job,
                                       R::JobArtifactRequestT body,
                                       std::stop_token stop) const -> void {
  require_ack(request(command(std::move(body), service, instance, job), stop));
}
auto RemoteJobClient::send_view(std::string_view service,
                                std::string_view instance,
                                std::string_view job_id,
                                const WorkerViewEvent& event, uint64_t offset,
                                std::stop_token stop) const -> void {
  R::ViewSendRequestT input;
  input.offset = offset;
  input.event = std::make_unique<W::WorkerViewEventT>();
  input.event->kind = static_cast<W::ViewEventKind>(event.kind);
  input.event->session = pack_view_uuid(event.session);
  input.event->route = pack_view_uuid(event.route);
  input.event->bytes.assign(event.bytes.begin(), event.bytes.end());
  require_ack(request(command(std::move(input), service, instance, job_id), stop));
}

auto RemoteJobClient::status(
    std::string_view service, std::string_view instance, std::string_view job,
    uint64_t log_offset, std::stop_token stop, uint64_t display_after,
    const std::map<ViewUuid, uint64_t>& credits,
    const std::optional<WorkerViewReply>& view_reply) const -> RemoteJobState {
  R::StatusRequestT body;
  body.display_after = display_after;
  for (const auto& [session, released] : credits) {
    auto entry = std::make_unique<R::DisplayCreditT>();
    entry->address = pack_view_uuid(session);
    entry->released = released;
    body.display_credits.push_back(std::move(entry));
  }
  if (view_reply) {
    body.view_reply = std::make_unique<W::WorkerViewReplyT>();
    body.view_reply->request_id = view_reply->request_id;
    body.view_reply->status = view_reply->status;
    if (view_reply->session != ViewUuid{})
      body.view_reply->session = pack_view_uuid(view_reply->session);
    if (view_reply->route != ViewUuid{})
      body.view_reply->route = pack_view_uuid(view_reply->route);
  }
  body.log_offset = log_offset;
  body.log_limit = workerd::kLogChunkBytes;
  return job_state(
      request(command(std::move(body), service, instance, job), stop));
}
auto RemoteJobClient::cancel(std::string_view service,
                             std::string_view instance, std::string_view job,
                             std::string_view fingerprint,
                             std::optional<uint64_t> log_offset) const
    -> RemoteJobState {
  R::CancelRequestT body;
  body.fingerprint = fingerprint;
  if (log_offset) {
    body.log_offset = *log_offset;
    body.log_limit = workerd::kLogChunkBytes;
  }
  return job_state(request(command(std::move(body), service, instance, job)));
}
auto RemoteJobClient::release(std::string_view service,
                              std::string_view instance, std::string_view job,
                              std::string_view fingerprint) const -> void {
  R::ReleaseRequestT body;
  body.fingerprint = fingerprint;
  require_ack(request(command(std::move(body), service, instance, job)));
}
auto RemoteJobClient::deliver_secrets(
    std::string_view service, std::string_view instance, std::string_view job,
    std::string_view fingerprint,
    std::vector<std::pair<std::string, std::string>>& secrets,
    std::stop_token stop) const -> void {
  R::JobSecretsRequestT body;
  body.fingerprint = fingerprint;
  for (auto& [name, value] : secrets) {
    auto secret = std::make_unique<R::CardSecretT>();
    secret->name = name;
    secret->value = std::move(value);
    workerd::clear_secret(value);
    body.secrets.push_back(std::move(secret));
  }
  secrets.clear();
  require_ack(request(command(std::move(body), service, instance, job), stop));
}
auto RemoteJobClient::card_secrets(const std::vector<std::string>& names,
                                   std::stop_token stop) const
    -> std::vector<std::pair<std::string, std::string>> {
  if (!enabled())
    throw BrokerDisconnected("this project has no connection to hostd");
  R::CardSecretsRequestT body;
  body.names = names;
  auto reply = request(command(std::move(body)), stop);
  auto* secrets = reply.body.AsCardSecrets();
  if (!secrets) throw BrokerDisconnected("expected Card secrets");
  std::vector<std::pair<std::string, std::string>> out;
  for (auto& secret : secrets->secrets)
    if (std::ranges::contains(names, secret->name))
      out.emplace_back(std::move(secret->name), std::move(secret->value));
  return out;
}
}  // namespace tsugumi
