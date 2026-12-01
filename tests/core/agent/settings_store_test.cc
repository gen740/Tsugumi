// The service uses the same explicit input/reply tables with a secret-store
// double. No platform Keychain or credential file is involved. Context-budget
// scenarios below use an external streaming HTTP fixture.
#include <gtest/gtest.h>

#include <algorithm>
#include <future>
#include <thread>

#include "../agent_fixture_server.hh"
#include "agent/runtime.hh"
#include "host/credentials.hh"
#include "host/models.hh"
#include "host/settings.hh"
#include "host/skills.hh"
#include "host/store.hh"
#include "oauth_provider.hh"
#include "settings_values.hh"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::test {
namespace {
namespace H = Tsugumi::Host;
auto ReadSettingsRevision(host::Settings& service) -> std::string {
  flatbuffers::FlatBufferBuilder b;
  const auto get = H::CreateSettingsGetRequest(b, b.CreateString("desktop"));
  b.Finish(
      H::CreateRequest(b, H::RequestPayload::SettingsGetRequest, get.Union()));
  const auto reply = service.Handle(
      *flatbuffers::GetRoot<H::Request>(b.GetBufferPointer()), 1);
  return H::GetMessage(reply.data())
      ->payload_as_Reply()
      ->value_as_Settings()
      ->revision()
      ->str();
}
class MemorySecrets final : public host::SecretStore {
 public:
  std::map<std::string, std::string> values;
  bool fail = false;
  auto Get(const std::string& id) -> std::string override { return values[id]; }
  auto Put(const std::string& id, const std::string& secret) -> void override {
    if (fail) throw std::runtime_error(secret);
    values[id] = secret;
  }
  auto Erase(const std::string& id) -> void override { values.erase(id); }
  auto Keys(const std::string& prefix) -> std::vector<std::string> override {
    std::vector<std::string> keys;
    for (const auto& [key, value] : values)
      if (key.starts_with(prefix) && !value.empty()) keys.push_back(key);
    return keys;
  }
};
TEST(HostSettingsStore, CachePushTargetKeepsCredentialsWriteOnly) {
  TemporaryDirectory directory;
  host::StateGate gate;
  host::HostStore store{directory.path};
  host::Credentials credentials{gate, store.db, {}};
  host::Settings settings(directory.path, credentials);
  constexpr std::string_view token = "fixture-cache-token";
  auto call = [&](auto value) {
    flatbuffers::FlatBufferBuilder b;
    H::RequestT request;
    request.value.Set(std::move(value));
    b.Finish(H::Request::Pack(b, &request));
    auto reply = settings.Handle(
        *flatbuffers::GetRoot<H::Request>(b.GetBufferPointer()), 1);
    EXPECT_FALSE(reply.contains(token));
    return std::unique_ptr<H::ReplyT>(
        H::GetMessage(reply.data())->payload_as_Reply()->UnPack());
  };
  auto reply = call(H::CachePushTargetGetRequestT{});
  ASSERT_NE(reply->value.AsCachePushTarget(), nullptr);
  EXPECT_EQ(reply->value.AsCachePushTarget()->kind, H::CachePushKind::Own);
  EXPECT_FALSE(reply->value.AsCachePushTarget()->has_credentials);

  H::CachePushTargetPutRequestT put;
  put.kind = H::CachePushKind::Attic;
  put.endpoint = "https://attic.example";
  put.cache_name = "team";
  put.credential_secret = token;
  reply = call(put);
  ASSERT_NE(reply->value.AsCachePushTarget(), nullptr);
  EXPECT_TRUE(reply->value.AsCachePushTarget()->has_credentials);
  auto rows = store.db.prepare("SELECT value FROM secrets");
  ASSERT_TRUE(rows.step());
  EXPECT_EQ(rows.text(0), token);
  EXPECT_FALSE(rows.step());

  put.credential_secret.clear();
  reply = call(put);
  ASSERT_NE(reply->value.AsCachePushTarget(), nullptr);
  EXPECT_TRUE(reply->value.AsCachePushTarget()->has_credentials);
  put.endpoint = "https://user:fixture-cache-token@attic.example";
  EXPECT_NE(call(put)->value.AsFailure(), nullptr);

  put.endpoint = "https://other.example";
  reply = call(put);
  ASSERT_NE(reply->value.AsCachePushTarget(), nullptr);
  EXPECT_FALSE(reply->value.AsCachePushTarget()->has_credentials);
  EXPECT_FALSE(store.db.prepare("SELECT value FROM secrets").step());
}
TEST(HostSettingsStore, SignInSetupFailureClosesListener) {
  TemporaryDirectory directory;
  host::StateGate gate;
  host::HostStore store{directory.path};
  host::Credentials credentials{gate, store.db, {}};
  host::Settings settings(directory.path, credentials,
                          std::make_unique<MemorySecrets>());
  store.db.exec(R"(CREATE TRIGGER reject_oauth_host
                   BEFORE INSERT ON oauth_hosts
                   BEGIN SELECT RAISE(ABORT, 'injected setup failure'); END)");
  flatbuffers::FlatBufferBuilder b;
  H::SignInBeginRequestT begin;
  begin.profile = "desktop";
  H::RequestT request;
  request.value.Set(std::move(begin));
  b.Finish(H::Request::Pack(b, &request));
  const auto descriptor_count = [] {
    return std::distance(std::filesystem::directory_iterator("/dev/fd"),
                         std::filesystem::directory_iterator{});
  };
  const auto before = descriptor_count();
  const auto response = settings.Handle(
      *flatbuffers::GetRoot<H::Request>(b.GetBufferPointer()), 1);
  EXPECT_NE(
      H::GetMessage(response.data())->payload_as_Reply()->value_as_Failure(),
      nullptr);
  EXPECT_EQ(descriptor_count(), before);
}
TEST(HostSettingsStore, SignInCompletionNotifiesAfterWorkerExit) {
  TemporaryDirectory directory;
  host::StateGate gate;
  host::HostStore store{directory.path};
  host::Credentials credentials{gate, store.db, {}};
  OAuthProvider oauth;
  const auto caller = std::this_thread::get_id();
  bool exited = false;
  bool notified = false;
  std::promise<bool> completed;
  auto completion = completed.get_future();
  host::Settings settings(directory.path, credentials,
                          std::make_unique<MemorySecrets>(),
                          [&](const std::string& bytes) {
    if (std::this_thread::get_id() == caller) return;
    const auto* event = H::GetMessage(bytes.data())->payload_as_Event();
    if (event->value_as_ProviderChanged()) {
      // The worker publishes account changes. Its thread-local object also
      // exercises taking the settings mutex while the reaper joins it.
      thread_local const std::shared_ptr<void> on_exit(nullptr, [&](void*) {
        std::lock_guard lock(gate.mutex);
        exited = true;
      });
    } else if (event->value_as_SignInChanged()) {
      std::lock_guard lock(gate.mutex);
      if (!std::exchange(notified, true)) completed.set_value(exited);
    }
  });
  const auto call = [&](auto value) {
    H::RequestT request;
    request.value.Set(std::move(value));
    flatbuffers::FlatBufferBuilder b;
    b.Finish(H::Request::Pack(b, &request));
    return settings.Handle(
        *flatbuffers::GetRoot<H::Request>(b.GetBufferPointer()), 1);
  };
  const auto begin = [&] {
    H::SignInBeginRequestT value;
    value.profile = "desktop";
    value.issuer = oauth.server.URL();
    value.resource = value.issuer;
    return call(std::move(value));
  };
  const auto first = begin();
  const auto* attempt = H::GetMessage(first.data())->payload_as_Reply()
                            ->value_as_SignInBegin();
  ASSERT_NE(attempt, nullptr);
  oauth.Authorize(attempt->url()->str(), "fixture-client");
  ASSERT_EQ(completion.wait_for(std::chrono::seconds(5)),
            std::future_status::ready);
  EXPECT_TRUE(completion.get());

  const auto second = begin();
  ASSERT_NE(
      H::GetMessage(second.data())->payload_as_Reply()->value_as_SignInBegin(),
      nullptr);
  H::SignInStatusRequestT status;
  status.profile = "desktop";
  status.attempt_id = attempt->attempt_id()->str();
  const auto reply = call(std::move(status));
  const auto* result = H::GetMessage(reply.data())->payload_as_Reply()
                           ->value_as_SignInStatus();
  ASSERT_NE(result, nullptr);
  EXPECT_EQ(result->state(), H::SignInState::complete);
  EXPECT_EQ(result->client_id()->str(), "fixture-client");
  EXPECT_EQ(result->welcome()->str(), "fixture-client");
  EXPECT_TRUE(result->plan_enabled());
}
TEST(HostSettingsStore,
     ProviderAvailabilityChangesNotifyWithoutProvisioningLoops) {
  TemporaryDirectory directory;
  host::StateGate settings_gate;
  host::HostStore settings_store{directory.path};
  host::Credentials credentials{settings_gate, settings_store.db, {}};
  std::vector<std::string> changed;
  host::Settings service(
      directory.path, credentials,
      std::make_unique<MemorySecrets>(),
      [&](const std::string& bytes) {
        const auto* event = H::GetMessage(bytes.data())->payload_as_Event();
        ASSERT_NE(event, nullptr);
        const auto* provider = event->value_as_ProviderChanged();
        ASSERT_NE(provider, nullptr);
        changed.push_back(provider->profile()->str());
      });
  const auto put = [&](bool remove) {
    H::ProviderSetRequestT value;
    value.profile = "desktop";
    value.id = Tsugumi::Service::ProviderId::anthropic;
    value.remove = remove;
    value.provider = std::make_unique<H::ProviderInputT>();
    value.provider->api_key = "FIXTURE_KEY";
    H::RequestT request;
    request.value.Set(std::move(value));
    flatbuffers::FlatBufferBuilder b;
    b.Finish(H::Request::Pack(b, &request));
    return service.Handle(
        *flatbuffers::GetRoot<H::Request>(b.GetBufferPointer()), 1);
  };
  put(false);
  EXPECT_EQ(changed, std::vector<std::string>{"desktop"});
  put(false);
  EXPECT_EQ(changed.size(), 1u);
  put(true);
  EXPECT_EQ(changed, (std::vector<std::string>{"desktop", "desktop"}));
}
TEST(HostSettingsStore, AgentAnimationIsValidatedAndSurvivesReopening) {
  TemporaryDirectory directory;
  host::StateGate settings_gate;
  host::HostStore settings_store{directory.path};
  host::Credentials credentials{settings_gate, settings_store.db, {}};
  const auto make = [&] {
    return std::make_unique<host::Settings>(
        directory.path, credentials,
        std::make_unique<MemorySecrets>());
  };
  auto service = make();
  auto call = [&](H::RequestT request) {
    flatbuffers::FlatBufferBuilder b;
    H::MessageT message;
    message.request_id = 1;
    message.payload.Set(std::move(request));
    H::FinishMessageBuffer(b, H::Message::Pack(b, &message));
    return service->Handle(
        *H::GetMessage(b.GetBufferPointer())->payload_as_Request(), 1);
  };
  auto get = [&] {
    H::RequestT request;
    H::SettingsGetRequestT value;
    value.profile = "desktop";
    request.value.Set(std::move(value));
    return call(std::move(request));
  };
  auto animation = [](const std::string& reply) {
    for (const auto* item : *H::GetMessage(reply.data())
                                 ->payload_as_Reply()
                                 ->value_as_Settings()
                                 ->values())
      if (item->key()->str() == "agent.animateWork")
        return SettingText({item->value()->data(), item->value()->size()});
    return std::string{};
  };
  auto update = [&](std::vector<uint8_t> bytes) {
    const auto before = get();
    H::SettingsUpdateRequestT value;
    value.profile = "desktop";
    value.revision = H::GetMessage(before.data())
                         ->payload_as_Reply()
                         ->value_as_Settings()
                         ->revision()
                         ->str();
    auto item = std::make_unique<H::SettingT>();
    item->key = "agent.animateWork";
    item->value = std::move(bytes);
    value.changes.push_back(std::move(item));
    H::RequestT request;
    request.value.Set(std::move(value));
    return call(std::move(request));
  };
  EXPECT_EQ(animation(get()), "true");
  const auto invalid = update(SettingBytes(Quote("false")));
  EXPECT_NE(
      H::GetMessage(invalid.data())->payload_as_Reply()->value_as_Failure(),
      nullptr);
  EXPECT_EQ(animation(get()), "true");
  H::StructuredValueT hidden;
  hidden.kind = H::ValueKind::BooleanFalse;
  hidden.text.assign(65537, 'x');
  const auto bytes = flat::encode<H::StructuredValue>(hidden);
  const auto malformed = update({bytes.begin(), bytes.end()});
  EXPECT_NE(
      H::GetMessage(malformed.data())->payload_as_Reply()->value_as_Failure(),
      nullptr);
  EXPECT_EQ(animation(get()), "true");
  EXPECT_EQ(animation(update(SettingBytes("false"))), "false");
  service.reset();
  service = make();
  EXPECT_EQ(animation(get()), "false");
}
TEST(HostSettingsStore,
     ProviderInputsStayInTheSecretStoreAndFailuresAreSanitized) {
  TemporaryDirectory directory;
  host::StateGate settings_gate;
  host::HostStore settings_store{directory.path};
  host::Credentials credentials{settings_gate, settings_store.db, {}};
  auto memory = std::make_unique<MemorySecrets>();
  auto* observed = memory.get();
  host::Settings service(
      directory.path, credentials,
      std::move(memory));
  const auto put = [&](const std::string& secret) {
    flatbuffers::FlatBufferBuilder b;
    Tsugumi::Host::ProviderInputT value;
    value.api_key = secret;
    const auto p = H::CreateProviderSetRequest(
        b, b.CreateString("desktop"), Tsugumi::Service::ProviderId::anthropic,
        Tsugumi::Host::ProviderInput::Pack(b, &value));
    const auto req =
        H::CreateRequest(b, H::RequestPayload::ProviderSetRequest, p.Union());
    H::FinishMessageBuffer(
        b, H::CreateMessage(b, 1, H::Payload::Request, req.Union()));
    return service.Handle(
        *H::GetMessage(b.GetBufferPointer())->payload_as_Request(), 1);
  };
  const auto reply = put("STORE_SECRET_SENTINEL");
  EXPECT_TRUE(H::GetMessage(reply.data())
                  ->payload_as_Reply()
                  ->value_as_ProviderStatus()
                  ->configured());
  EXPECT_EQ(reply.find("STORE_SECRET_SENTINEL"), reply.npos);
  EXPECT_EQ(observed->values.at("desktop:anthropic"), "STORE_SECRET_SENTINEL");
  const auto config = service.Resolve({});
  EXPECT_EQ(config.credential, "STORE_SECRET_SENTINEL");
  EXPECT_EQ(service.Redact("echo STORE_SECRET_SENTINEL"), "echo [redacted]");
  EXPECT_EQ(service
                .Resolve({.profile = "desktop",
                          .provider_id = Tsugumi::Service::ProviderId::anthropic})
                .credential,
            "STORE_SECRET_SENTINEL");
  observed->fail = true;
  const auto failed = put("SECOND_SECRET_SENTINEL");
  EXPECT_NE(
      H::GetMessage(failed.data())->payload_as_Reply()->value_as_Failure(),
      nullptr);
  EXPECT_EQ(failed.find("SECOND_SECRET_SENTINEL"), failed.npos);
}
}  // namespace
}  // namespace tsugumi::test

namespace tsugumi::test {
TEST(HostSettingsStore, VMSizeFollowsTheDefaultsUntilSetWithinLimits) {
  TemporaryDirectory directory;
  host::StateGate settings_gate;
  host::HostStore settings_store{directory.path};
  host::Credentials credentials{settings_gate, settings_store.db, {}};
  host::Settings service(
      directory.path, credentials,
      std::make_unique<MemorySecrets>());
  const auto update = [&](const std::string& profile, const std::string& key,
                          const std::string& raw) {
    H::SettingsGetRequestT get;
    get.profile = profile;
    H::RequestT read;
    read.value.Set(std::move(get));
    flatbuffers::FlatBufferBuilder rb;
    rb.Finish(H::Request::Pack(rb, &read));
    const auto before = service.Handle(
        *flatbuffers::GetRoot<H::Request>(rb.GetBufferPointer()), 1);
    H::SettingsUpdateRequestT value;
    value.profile = profile;
    value.revision = H::GetMessage(before.data())
                         ->payload_as_Reply()
                         ->value_as_Settings()
                         ->revision()
                         ->str();
    auto item = std::make_unique<H::SettingT>();
    item->key = key;
    item->value = SettingBytes(raw);
    value.changes.push_back(std::move(item));
    H::RequestT request;
    request.value.Set(std::move(value));
    flatbuffers::FlatBufferBuilder b;
    b.Finish(H::Request::Pack(b, &request));
    const auto reply = service.Handle(
        *flatbuffers::GetRoot<H::Request>(b.GetBufferPointer()), 1);
    return H::GetMessage(reply.data())
               ->payload_as_Reply()
               ->value_as_Failure() == nullptr;
  };
  const auto defaults = host::VMDefaultResources();
  const auto limits = host::VMResourceLimits();
  EXPECT_GE(defaults.cpus, 2u);
  EXPECT_LE(defaults.cpus, std::min(8u, limits.cpus));
  EXPECT_GE(defaults.memory_gib, 4u);
  EXPECT_LE(defaults.memory_gib, 16u);
  EXPECT_EQ(defaults.store_gib, 64u);
  EXPECT_EQ(service.VMResources().cpus, defaults.cpus);
  EXPECT_TRUE(update("desktop", "vm.cpus", "1"));
  EXPECT_TRUE(update("desktop", "vm.storeGiB", "128"));
  EXPECT_EQ(service.VMResources().cpus, 1u);
  EXPECT_EQ(service.VMResources().store_gib, 128u);
  EXPECT_EQ(service.VMResources().memory_gib, defaults.memory_gib);
  EXPECT_FALSE(update("desktop", "vm.cpus", std::to_string(limits.cpus + 1)));
  EXPECT_FALSE(update("desktop", "vm.memoryGiB", "1"));
  EXPECT_FALSE(update("desktop", "vm.storeGiB", "8"));
  EXPECT_FALSE(update("desktop", "vm.storeGiB", Quote("64")));
  EXPECT_TRUE(update("web:/somewhere", "vm.cpus", "2"));
  EXPECT_EQ(service.VMResources().cpus, 2u);
  EXPECT_FALSE(update("desktop", "vm.other", "2"));
  EXPECT_TRUE(update("desktop", "vm.cpus", "0"));
  EXPECT_EQ(service.VMResources().cpus, defaults.cpus);
}
}  // namespace tsugumi::test

namespace tsugumi::test {
namespace {
class HostPolicyTest : public ::testing::Test {
 protected:
  TemporaryDirectory directory;
  host::StateGate settings_gate;
  host::HostStore settings_store{directory.path};
  host::Credentials credentials{settings_gate, settings_store.db, {}};
  std::unique_ptr<host::Settings> service;
  MemorySecrets* secrets = nullptr;
  std::string revision;
  auto Open() -> void {
    auto store = std::make_unique<MemorySecrets>();
    secrets = store.get();
    service = std::make_unique<host::Settings>(
        directory.path, credentials,
        std::move(store));
    revision = ReadSettingsRevision(*service);
  }
  template <typename T>
  auto Call(T value) -> std::unique_ptr<H::ReplyT> {
    H::RequestT request;
    request.value.Set(std::move(value));
    flatbuffers::FlatBufferBuilder builder;
    const auto packed = H::Request::Pack(builder, &request);
    builder.Finish(packed);
    const auto bytes = service->Handle(
        *flatbuffers::GetRoot<H::Request>(builder.GetBufferPointer()), 1);
    return std::unique_ptr<H::ReplyT>(
        H::GetMessage(bytes.data())->payload_as_Reply()->UnPack());
  }
  auto Set(const std::string& key, const std::string& value) -> void {
    H::SettingsUpdateRequestT request;
    request.profile = "desktop";
    request.revision = revision;
    auto change = std::make_unique<H::SettingT>();
    change->key = key;
    change->value = SettingBytes(Quote(value));
    request.changes.push_back(std::move(change));
    const auto reply = Call(std::move(request));
    ASSERT_NE(reply->value.AsSettings(), nullptr);
    revision = reply->value.AsSettings()->revision;
  }
  auto Status() -> H::ProviderStatusT {
    H::ProviderStatusRequestT request;
    request.profile = "desktop";
    request.id = Tsugumi::Service::ProviderId::anthropic;
    return *Call(std::move(request))->value.AsProviderStatus();
  }
  auto Resolve() -> agent::ProviderConfig {
    return service->Resolve({.profile = "desktop"});
  }
};
TEST_F(HostPolicyTest, HostPathBindingsAreScopedAndSurviveReopening) {
  Open();
  H::HostPathListRequestT list;
  list.project_id = "abcdef";
  const auto initial = Call(list);
  ASSERT_NE(initial->value.AsHostPathBindings(), nullptr);
  EXPECT_TRUE(initial->value.AsHostPathBindings()->bindings.empty());
  H::HostPathSetRequestT bind;
  bind.project_id = list.project_id;
  bind.scope = "externals/child/";
  bind.name = "data";
  bind.path = "relative";
  EXPECT_NE(Call(bind)->value.AsFailure(), nullptr);
  bind.path = directory.path.string();
  ASSERT_NE(Call(bind)->value.AsHostPathBindings(), nullptr);
  Open();
  const auto stored = Call(list);
  ASSERT_NE(stored->value.AsHostPathBindings(), nullptr);
  const auto& bindings = stored->value.AsHostPathBindings()->bindings;
  ASSERT_EQ(bindings.size(), 1u);
  EXPECT_EQ(bindings.front()->scope, bind.scope);
  EXPECT_EQ(bindings.front()->name, bind.name);
  EXPECT_EQ(bindings.front()->path,
            std::filesystem::canonical(directory.path).string());
  list.project_id = "ghjkmp";
  EXPECT_TRUE(Call(list)->value.AsHostPathBindings()->bindings.empty());
  bind.remove = true;
  EXPECT_TRUE(Call(bind)->value.AsHostPathBindings()->bindings.empty());
}
TEST_F(HostPolicyTest, HostDeviceBindingsAreScopedAndCheckedByKind) {
  using Kind = Tsugumi::Document::DeviceKind;
  Open();
  H::HostDeviceListRequestT list;
  list.project_id = "abcdef";
  const auto initial = Call(list);
  ASSERT_NE(initial->value.AsHostDevices(), nullptr);
  EXPECT_TRUE(initial->value.AsHostDevices()->bindings.empty());
  H::HostDeviceSetRequestT serial;
  serial.project_id = list.project_id;
  serial.name = "console";
  serial.kind = Kind::serial;
  // A serial binding names a character device of this host.
  serial.device = "relative";
  EXPECT_NE(Call(serial)->value.AsFailure(), nullptr);
  serial.device = directory.path.string();
  EXPECT_NE(Call(serial)->value.AsFailure(), nullptr);
  serial.device = "/dev/null";
  ASSERT_NE(Call(serial)->value.AsHostDevices(), nullptr);
  H::HostDeviceSetRequestT usb;
  usb.project_id = list.project_id;
  usb.scope = "externals/child/";
  usb.name = "jtag";
  usb.kind = Kind::usb;
  for (const auto* invalid : {"0403", "0403:60100", "0403:6010:", "ABCD:6010",
                              "0403:6010:has space"}) {
    usb.device = invalid;
    EXPECT_NE(Call(usb)->value.AsFailure(), nullptr) << invalid;
  }
  // A USB device need not be connected when it is bound.
  usb.device = "0403:6010:210251A08870";
  ASSERT_NE(Call(usb)->value.AsHostDevices(), nullptr);
  Open();
  const auto stored = Call(list);
  ASSERT_NE(stored->value.AsHostDevices(), nullptr);
  const auto& bindings = stored->value.AsHostDevices()->bindings;
  ASSERT_EQ(bindings.size(), 2u);
  EXPECT_EQ(bindings[0]->scope, "");
  EXPECT_EQ(bindings[0]->name, "console");
  EXPECT_EQ(bindings[0]->kind, Kind::serial);
  EXPECT_EQ(bindings[0]->device, "/dev/null");
  EXPECT_EQ(bindings[1]->scope, "externals/child/");
  EXPECT_EQ(bindings[1]->kind, Kind::usb);
  EXPECT_EQ(bindings[1]->device, "0403:6010:210251A08870");
  // What the environment writes for a core carries no available devices.
  EXPECT_TRUE(service->HostDevices(list.project_id).available.empty());
  list.project_id = "ghjkmp";
  EXPECT_TRUE(Call(list)->value.AsHostDevices()->bindings.empty());
  usb.remove = true;
  EXPECT_EQ(Call(usb)->value.AsHostDevices()->bindings.size(), 1u);
}
TEST_F(HostPolicyTest, KeysAreStoredInHostdAndStatusAgreesWithResolution) {
  Open();
  EXPECT_FALSE(Status().configured);
  try {
    Resolve();
    FAIL();
  } catch (const std::runtime_error& error) {
    EXPECT_EQ(error.what(), Status().message);
  }
  H::ProviderSetRequestT request;
  request.profile = "desktop";
  request.id = Tsugumi::Service::ProviderId::anthropic;
  request.provider = std::make_unique<Tsugumi::Host::ProviderInputT>();
  request.provider->api_key = "STORED_KEY";
  ASSERT_NE(Call(std::move(request))->value.AsProviderStatus(), nullptr);
  EXPECT_EQ(secrets->values["desktop:anthropic"], "STORED_KEY");
  EXPECT_TRUE(Status().configured);
  EXPECT_EQ(Status().source, H::ProviderSource::hostd);
  EXPECT_EQ(Resolve().credential, "STORED_KEY");
  H::ProviderSetRequestT remove;
  remove.profile = "desktop";
  remove.id = Tsugumi::Service::ProviderId::anthropic;
  remove.remove = true;
  ASSERT_NE(Call(std::move(remove))->value.AsProviderStatus(), nullptr);
  EXPECT_FALSE(Status().configured);
}
TEST_F(HostPolicyTest, GuideAndSummaryModelsAreVisibleSettings) {
  using Tsugumi::Service::ModelPurpose;
  Open();
  const auto selected = [&](ModelPurpose purpose) {
    return service->ModelSelection("desktop", purpose).model;
  };
  EXPECT_EQ(selected(ModelPurpose::guide), "claude-haiku-5-5");
  EXPECT_EQ(selected(ModelPurpose::summary), "claude-haiku-5-5");
  Set("agent.summaryModel", "custom-summary");
  EXPECT_EQ(selected(ModelPurpose::summary), "custom-summary");
  EXPECT_EQ(selected(ModelPurpose::guide), "claude-haiku-5-5");
  secrets->values["desktop:anthropic"] = "STORED_KEY";
  auto config = service->Resolve({.profile = "desktop",
                                  .model = "ignored-client-model",
                                  .purpose = ModelPurpose::summary});
  EXPECT_EQ(config.model, "custom-summary");
  Set("agent.provider", "openai");
  EXPECT_EQ(selected(ModelPurpose::guide), "gpt-6.1-sol");
  Set("agent.guideModel.openai", "small-openai");
  EXPECT_EQ(selected(ModelPurpose::guide), "small-openai");
  EXPECT_EQ(selected(ModelPurpose::summary), "gpt-6.1-sol");
  Set("agent.provider", "chatgpt");
  EXPECT_EQ(selected(ModelPurpose::guide), "gpt-6.1-luna");
  Set("agent.summaryModel.chatgpt", "gpt-6.1-terra");
  H::ModelSelectionRequestT request;
  request.profile = "desktop";
  request.purpose = ModelPurpose::summary;
  const auto reply = Call(std::move(request));
  ASSERT_NE(reply->value.AsModelSelection(), nullptr);
  EXPECT_EQ(reply->value.AsModelSelection()->provider->provider_id,
            Tsugumi::Service::ProviderId::chatgpt);
  EXPECT_EQ(reply->value.AsModelSelection()->provider->model, "gpt-6.1-terra");
  EXPECT_THROW(service->ModelSelection("desktop", ModelPurpose::none),
               std::runtime_error);
  Set("agent.provider", "fixture");
  EXPECT_EQ(selected(ModelPurpose::summary), "fixture");
  // A model setting is never empty, and the retired hidden keys are gone.
  for (const auto* key : {"agent.model", "agent.guideModel.openai",
                          "agent.summaryModel.chatgpt"}) {
    H::SettingsUpdateRequestT empty;
    empty.profile = "desktop";
    empty.revision = revision;
    auto change = std::make_unique<H::SettingT>();
    change->key = key;
    change->value = SettingBytes(Quote(""));
    empty.changes.push_back(std::move(change));
    EXPECT_NE(Call(std::move(empty))->value.AsFailure(), nullptr) << key;
  }
  for (const auto* key : {"agent.thoughtModel", "agent.thoughtModel.openai",
                          "agent.speechModel.chatgpt", "agent.oauthHostID"}) {
    H::SettingsUpdateRequestT hidden;
    hidden.profile = "desktop";
    hidden.revision = revision;
    auto change = std::make_unique<H::SettingT>();
    change->key = key;
    change->value = SettingBytes(Quote("hidden"));
    hidden.changes.push_back(std::move(change));
    EXPECT_NE(Call(std::move(hidden))->value.AsFailure(), nullptr) << key;
  }
}

// These requests use the real runtime and external streaming HTTP provider.
class ContextBudget : public testing::Test {
 protected:
  ModelServer model;
  agent::ProviderConfig config;
  agent::ContextUsage context;
  std::vector<agent::Message> messages;
  std::vector<Tsugumi::Agent::EventKind> events;
  agent::RuntimeHooks hooks;
  ContextBudget() {
    config.base_url = model.URL();
    config.auth = agent::ProviderAuth::None;
    config.model = "fixture";
    config.context_window_tokens = 200000;
    hooks.checkpoint = [](const auto&) {};
    hooks.event = [this](const auto& event) {
      events.push_back(event.kind);
      if (event.kind == Tsugumi::Agent::EventKind::error)
        failure = event.error.code;
    };
  }
  Tsugumi::Service::FailureCode failure{};
  auto Add(std::string text, std::string role = "user") -> void {
    agent::ContentBlock block;
    block.text = std::move(text);
    agent::Message message;
    message.role = std::move(role);
    message.content.push_back(std::move(block));
    messages.push_back(std::move(message));
  }
  auto Run(std::string_view system = "system",
           const std::vector<agent::ToolSpec>& tools = {}) -> void {
    const auto result = agent::Runtime().Run(config, system, messages, tools,
                                             {}, hooks, &context);
    ASSERT_EQ(result.outcome, agent::RunOutcome::Finished) << result.error;
  }
  auto Compacted() -> bool {
    return std::ranges::contains(events, Tsugumi::Agent::EventKind::compacted);
  }
};

TEST_F(ContextBudget, InternalToolFailureIsTheCallsResultAndTheTurnContinues) {
  Add("Implement the Draft");
  model.Queue(AnthropicTool("edit", "project_edit", "{}"));
  model.Queue(AnthropicText("done"));
  int calls = 0;
  hooks.execute_tool = [&](const auto&, auto) {
    ++calls;
    return agent::ToolResult{
        R"({"reply":"Failure","value":{"kind":"internal_error","diagnostic":"HOST_IDENTITY_SENTINEL"}})",
        true,
        {},
        {}};
  };
  const auto result = agent::Runtime().Run(config, "system", messages,
                                           {{"project_edit", "edit", "{}"}}, {},
                                           hooks, &context);
  EXPECT_EQ(result.outcome, agent::RunOutcome::Finished) << result.error;
  EXPECT_EQ(calls, 1);
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 2u);
  EXPECT_TRUE(requests[1].contains("HOST_IDENTITY_SENTINEL"));
}

TEST_F(ContextBudget, RepairableRefusalsAndNonJsonErrorsRemainToolResults) {
  for (
      const auto* text :
      {R"({"reply":"Failure","value":{"kind":"validation_failed","diagnostic":"write to.port"}})",
       "{incomplete tool output"}) {
    messages.clear();
    Add("Implement the Draft");
    model.Queue(AnthropicTool("edit", "project_edit", "{}"));
    model.Queue(AnthropicText("done"));
    hooks.execute_tool = [text](const auto&, auto) {
      return agent::ToolResult{text, true, {}, {}};
    };
    const auto result = agent::Runtime().Run(config, "system", messages,
                                             {{"project_edit", "edit", "{}"}},
                                             {}, hooks, &context);
    EXPECT_EQ(result.outcome, agent::RunOutcome::Finished) << result.error;
  }
  EXPECT_EQ(model.Requests().size(), 4u);
}

TEST_F(ContextBudget, ConsecutiveRequestsHaveByteIdenticalCachedPrefixes) {
  for (const auto api : {agent::ProviderAPI::AnthropicMessages,
                         agent::ProviderAPI::OpenAIResponses}) {
    config.api = api;
    messages.clear();
    context = {};
    Add("Keep the original request and its stable identifiers.");
    for (int step = 1; step <= 2; ++step) {
      const auto id = "stable-call-" + std::to_string(step);
      if (api == agent::ProviderAPI::AnthropicMessages) {
        model.Queue(AnthropicTool(id, "read", "{}"));
      } else {
        const auto item = "{\"type\":\"function_call\",\"id\":\"fc_" + id +
                          "\",\"call_id\":\"" + id +
                          "\",\"name\":\"read\",\"arguments\":\"{}\"}";
        model.Queue(
            "event: response.output_item.added\ndata: "
            "{\"type\":\"response.output_item.added\",\"output_index\":0,"
            "\"item\":" +
            item +
            "}\n\nevent: response.completed\ndata: "
            "{\"type\":\"response.completed\",\"response\":{\"output\":[" +
            item + "]}}\n\n");
      }
    }
    model.Queue(api == agent::ProviderAPI::AnthropicMessages
                    ? AnthropicText("done")
                    : ResponsesText("done"));
    hooks.execute_tool = [](const auto&, auto) {
      return agent::ToolResult{"stable result", false, {}, {}};
    };
    const auto start = model.Requests().size();
    Run("stable system", {{"z_read", "last", "{}"}, {"read", "read", "{}"}});
    const auto requests = model.Requests();
    ASSERT_EQ(requests.size(), start + 3);
    if (api == agent::ProviderAPI::OpenAIResponses) {
      // Responses keeps nothing at the provider and streams its reply.
      EXPECT_FALSE(JsonBool(requests[start], "/store"));
      EXPECT_TRUE(JsonBool(requests[start], "/stream"));
    }
    for (size_t step = start; step < start + 2; ++step) {
      const auto first = ::tsugumi::json::Object(requests[step]);
      const auto second = ::tsugumi::json::Object(requests[step + 1]);
      const auto field =
          api == agent::ProviderAPI::AnthropicMessages ? "messages" : "input";
      const auto prefix = ::tsugumi::json::Get(first, field);
      const auto marker = ::tsugumi::json::Quote(field) + ":" + prefix;
      const auto at = requests[step].find(marker);
      ASSERT_NE(at, std::string::npos);
      const auto end = at + marker.size() - 1;
      EXPECT_EQ(requests[step + 1].substr(0, end),
                requests[step].substr(0, end));
      for (const auto* key : {"tools", "system", "instructions", "model"})
        EXPECT_EQ(::tsugumi::json::Get(first, key),
                  ::tsugumi::json::Get(second, key));
      if (api == agent::ProviderAPI::AnthropicMessages)
        EXPECT_EQ(
            ::tsugumi::json::Text(
                ::tsugumi::json::Object(first.at("cache_control")), "type"),
            "ephemeral");
    }
  }
}

TEST_F(ContextBudget, ProviderCatalogPreservesReportedWindowsAndMissingValues) {
  model.QueueHTTP(
      R"({"data":[{"id":"reported","max_input_tokens":1000000},{"id":"absent"},{"id":"null","max_input_tokens":null}]})");
  const auto catalog = agent::ListModels(config, {});
  ASSERT_EQ(catalog.size(), 3u);
  EXPECT_EQ(catalog[0].context_window_tokens, 1000000u);
  EXPECT_EQ(catalog[1].context_window_tokens, 0u);
  EXPECT_EQ(catalog[2].context_window_tokens, 0u);
}

TEST_F(ContextBudget, ChatGPTCatalogUsesTheAccountsActiveWindow) {
  config.auth = agent::ProviderAuth::ChatGPT;
  config.credential = "TEST_TOKEN";
  model.QueueHTTP(
      R"({"models":[{"slug":"gpt-6.1-sol","display_name":"Sol","visibility":"list","context_window":500000,"max_context_window":1050000},{"slug":"other","visibility":"list","context_window":null,"max_context_window":272000},{"slug":"hidden","visibility":"hide","context_window":1000000}]})");
  const auto catalog = agent::ListModels(config, {});
  ASSERT_EQ(catalog.size(), 2u);
  EXPECT_EQ(catalog[0].id, "gpt-6.1-sol");
  EXPECT_EQ(catalog[0].context_window_tokens, 500000u);
  EXPECT_EQ(catalog[1].context_window_tokens, 272000u);
}

// A summary reply that fills compaction-prompt.md's format.
auto SummaryReply(uint64_t input_tokens = 12) -> std::string {
  return AnthropicText(
      "## Goal\nContinue the work.\n\n## Next Steps\n1. Go on.", input_tokens);
}

TEST_F(ContextBudget, UsageCoversTheRequestAndItsReply) {
  // Quoted tool/code-like text is counted as characters, not JSON escapes.
  std::string quoted;
  for (int i = 0; i < 30000; ++i) quoted += "\"\\\n";
  for (int i = 0; i < 6; ++i) Add(quoted.substr(0, 15000));
  model.Queue(AnthropicText(std::string(110000, 'a'), 1000));
  Run();
  ASSERT_FALSE(Compacted());
  EXPECT_EQ(context.tokens, 1004u);  // Input and the fixture's 4 output.
  Add("continue");
  model.Queue(AnthropicText("done", 5000));
  Run();
  EXPECT_FALSE(Compacted());
  EXPECT_EQ(model.Requests().size(), 2u);
  EXPECT_EQ(context.tokens, 5004u);
  // A reply without usage leaves nothing measured.
  Add("again");
  model.Queue(AnthropicText("done", 0));
  Run();
  EXPECT_EQ(context.tokens, 0u);
}

TEST_F(ContextBudget, EstimatesCountCharactersOverFour) {
  EXPECT_EQ(agent::EstimateTextTokens(""), 0u);
  EXPECT_EQ(agent::EstimateTextTokens("abcd"), 1u);
  EXPECT_EQ(agent::EstimateTextTokens("abcde"), 2u);
  // Characters, not UTF-8 bytes; outside the BMP a character is two units.
  EXPECT_EQ(agent::EstimateTextTokens("実験実験"), 1u);
  EXPECT_EQ(agent::EstimateTextTokens("\xF0\x9F\x98\x80\xF0\x9F\x98\x80"), 1u);
  agent::Message message;
  agent::ContentBlock block;
  block.text = "abcd";
  block.images.push_back({"image/png", std::string(100000, 'i')});
  message.content.push_back(block);
  EXPECT_EQ(agent::EstimateMessageTokens(message), 1u + 1500u);
}

TEST_F(ContextBudget, CeilingReservesFifteenPercentOrSixteenThousand) {
  EXPECT_EQ(agent::CompactionCeiling(1000000), 850000u);
  EXPECT_EQ(agent::CompactionCeiling(200000), 170000u);
  EXPECT_EQ(agent::CompactionCeiling(100000), 84000u);
  EXPECT_EQ(agent::CompactionCeiling(32000), 16000u);
  EXPECT_EQ(agent::CompactionCeiling(20000), 17000u);
  EXPECT_EQ(agent::CompactionCeiling(0), UINT64_MAX);
}

TEST_F(ContextBudget, ReportedUsageAndLaterEstimatesTriggerCompaction) {
  config.context_window_tokens = 200000;
  for (int i = 0; i < 6; ++i) Add("earlier decision");
  // 169990 + 4 output + "go" stays below the 170000 ceiling.
  model.Queue(AnthropicText("first", 169990));
  Run();
  Add("go");
  model.Queue(AnthropicText("second", 169990));
  Run();
  ASSERT_FALSE(Compacted());
  ASSERT_EQ(model.Requests().size(), 2u);
  // Ten more estimated tokens reach it.
  Add(std::string(40, 'x'));
  model.Queue(SummaryReply());
  model.Queue(AnthropicText("done", 3000));
  Run();
  ASSERT_TRUE(Compacted());
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 4u);
  EXPECT_EQ(context.tokens, 3004u);  // Summary usage is not the baseline.
  // Everything fits in the kept tokens, so the person's latest message is
  // kept.
  ASSERT_EQ(messages.size(), 3u);
  EXPECT_TRUE(messages[0].context_summary);
  EXPECT_EQ(messages[1].content[0].text, std::string(40, 'x'));
  EXPECT_EQ(messages[2].content[0].text, "done");
}

TEST_F(ContextBudget, OutputLimitIsClampedToTheRoomLeft) {
  config.context_window_tokens = 100000;
  Add("start");
  model.Queue(AnthropicText("first", 80000));
  Run();
  Add("go");
  model.Queue(AnthropicText("done"));
  Run();
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 2u);
  EXPECT_EQ(JsonUInt(requests[0], "/max_tokens"), 32768u);
  // 100000 - (80000 + 4 output) - ceil(1.15 * 1 estimated token).
  EXPECT_EQ(JsonUInt(requests[1], "/max_tokens"), 19994u);
}

TEST_F(ContextBudget, SummaryRequestIsTheSentRequestPlusThePrompt) {
  config.context_window_tokens = 200000;
  config.effort = "max";
  for (int i = 0; i < 6; ++i) Add(std::string(40000, 'x'));
  for (int i = 0; i < 30; ++i) Add(std::string(180, 'r'));
  messages[1].role = "assistant";
  messages[1].provider_content =
      R"([{"type":"thinking","thinking":"retained reasoning","signature":"signed-block"},{"type":"text","text":"original answer"}])";
  std::string visible;
  hooks.event = [&](const auto& event) {
    events.push_back(event.kind);
    if (event.kind == Tsugumi::Agent::EventKind::text ||
        event.kind == Tsugumi::Agent::EventKind::toolInput)
      visible += event.text;
  };
  model.Queue(SummaryReply());
  ASSERT_TRUE(agent::Runtime().Compact(config, "unchanged system", messages,
                                       {{"inspect", "Inspect", "{}"}}, {},
                                       hooks, &context));
  EXPECT_TRUE(Compacted());
  EXPECT_TRUE(visible.empty());
  auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 1u);
  const auto summary = ::tsugumi::json::Object(requests[0]);
  EXPECT_EQ(::tsugumi::json::Array(summary.at("messages")).size(), 37u);
  EXPECT_TRUE(requests[0].contains("signed-block"));
  EXPECT_TRUE(requests[0].contains("unchanged system"));
  EXPECT_TRUE(requests[0].contains("\"name\":\"inspect\""));
  EXPECT_EQ(JsonString(requests[0], "/output_config/effort"), "max");
  const auto instruction =
      JsonString(requests[0], "/messages/36/content/0/text");
  EXPECT_TRUE(instruction.starts_with("Write a checkpoint"));
  EXPECT_TRUE(instruction.contains("## Critical Context"));
  // The newest messages within 15000 tokens stay: the last 40000-character
  // message (10000) and the 30 short ones.
  ASSERT_EQ(messages.size(), 32u);
  EXPECT_TRUE(messages[0].context_summary);
  EXPECT_TRUE(messages[0].content[0].text.contains("## Goal"));
  EXPECT_EQ(messages[1].content[0].text, std::string(40000, 'x'));
  EXPECT_EQ(messages.back().content[0].text, std::string(180, 'r'));
  // The next compaction updates the summary.
  Add(std::string(60000, 'n'));
  model.Queue(SummaryReply());
  ASSERT_TRUE(agent::Runtime().Compact(config, "unchanged system", messages,
                                       {{"inspect", "Inspect", "{}"}}, {},
                                       hooks, &context));
  requests = model.Requests();
  ASSERT_EQ(requests.size(), 2u);
  const auto messages_sent = ::tsugumi::json::Array(
      ::tsugumi::json::Object(requests[1]).at("messages"));
  EXPECT_TRUE(JsonString(requests[1],
                         "/messages/" +
                             std::to_string(messages_sent.size() - 1) +
                             "/content/0/text")
                  .contains("opens with the checkpoint"));
  // A failed summary leaves the transcript untouched and passes the
  // provider's error on.
  Add("later");
  const auto saved = agent::SerializeMessages(messages);
  model.QueueHTTP(R"({"error":{"message":"fixture refusal"}})", 400);
  try {
    static_cast<void>(
        agent::Runtime().Compact(config, "unchanged system", messages,
                                 {{"inspect", "Inspect", "{}"}}, {}, hooks));
    ADD_FAILURE() << "compaction succeeded";
  } catch (const agent::ProviderError& error) {
    EXPECT_STREQ(error.what(), "model returned HTTP 400: fixture refusal");
  }
  EXPECT_EQ(agent::SerializeMessages(messages), saved);
}

TEST_F(ContextBudget, SummaryOutputKeepsTheFloorWhenRoomAllows) {
  config.context_window_tokens = 100000;
  for (int i = 0; i < 6; ++i) Add(std::string(40000, 'x'));
  model.Queue(SummaryReply());
  ASSERT_TRUE(agent::Runtime().Compact(config, "system", messages, {}, {},
                                       hooks, &context));
  // The 15% margin would leave about 30000; the floor gives 32000.
  EXPECT_EQ(JsonUInt(model.Requests()[0], "/max_tokens"), 32000u);
}

TEST_F(ContextBudget, ASingleMessageIsSummarizedAndNoMessagesIsReported) {
  config.context_window_tokens = 200000;
  EXPECT_FALSE(agent::Runtime().Compact(config, "system", messages, {}, {},
                                        hooks, &context));
  EXPECT_TRUE(model.Requests().empty());
  EXPECT_FALSE(Compacted());
  Add("only request");
  model.Queue(SummaryReply());
  ASSERT_TRUE(agent::Runtime().Compact(config, "system", messages, {}, {},
                                       hooks, &context));
  ASSERT_EQ(messages.size(), 1u);
  EXPECT_TRUE(messages[0].context_summary);
}

TEST_F(ContextBudget, SummaryWithoutTheFormatGetsOneNudge) {
  config.context_window_tokens = 200000;
  for (int i = 0; i < 3; ++i) Add("earlier " + std::to_string(i));
  model.Queue(AnthropicText("free prose"));
  model.Queue(SummaryReply());
  ASSERT_TRUE(agent::Runtime().Compact(config, "system", messages, {}, {},
                                       hooks, &context));
  auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 2u);
  EXPECT_EQ(JsonString(requests[1], "/messages/4/content/0/text"),
            "free prose");
  EXPECT_TRUE(JsonString(requests[1], "/messages/5/content/0/text")
                  .contains("did not use the sections"));
  // A second reply without it fails compaction and changes nothing.
  for (int i = 0; i < 3; ++i) Add("later " + std::to_string(i));
  const auto saved = agent::SerializeMessages(messages);
  model.Queue(AnthropicText("free prose"));
  model.Queue(AnthropicText("still prose"));
  try {
    static_cast<void>(
        agent::Runtime().Compact(config, "system", messages, {}, {}, hooks));
    ADD_FAILURE() << "compaction succeeded";
  } catch (const std::runtime_error& error) {
    EXPECT_STREQ(error.what(),
                 "the conversation summary has none of the headings of "
                 "compaction-prompt.md");
  }
  EXPECT_EQ(model.Requests().size(), 4u);
  EXPECT_EQ(agent::SerializeMessages(messages), saved);
}

TEST_F(ContextBudget, SummaryCutAtTheOutputLimitFailsCompaction) {
  config.context_window_tokens = 200000;
  for (int i = 0; i < 3; ++i) Add("earlier " + std::to_string(i));
  auto cut = SummaryReply();
  const std::string end_turn = "\"stop_reason\":\"end_turn\"";
  cut.replace(cut.find(end_turn), end_turn.size(),
              "\"stop_reason\":\"max_tokens\"");
  model.Queue(cut);
  const auto saved = agent::SerializeMessages(messages);
  try {
    static_cast<void>(
        agent::Runtime().Compact(config, "system", messages, {}, {}, hooks));
    ADD_FAILURE() << "compaction succeeded";
  } catch (const std::runtime_error& error) {
    EXPECT_STREQ(error.what(),
                 "the conversation summary stopped with max_tokens");
  }
  EXPECT_EQ(agent::SerializeMessages(messages), saved);
}

TEST_F(ContextBudget, KeptMessagesStartAfterAClosedToolExchange) {
  config.context_window_tokens = 200000;
  Add(std::string(70000, 'p'));
  agent::ContentBlock first, second;
  first.type = second.type = "tool_use";
  first.id = "first";
  second.id = "second";
  first.name = second.name = "inspect";
  messages.push_back({"assistant",
                      {first, second},
                      {},
                      {},
                      agent::ProviderAPI::AnthropicMessages});
  first.type = second.type = "tool_result";
  first.text = second.text = std::string(20000, 'x');
  for (const auto& block : {first, second})
    messages.push_back(
        {"user", {block}, {}, {}, agent::ProviderAPI::AnthropicMessages});
  Add(std::string(36000, 'r'));
  // 15000 tokens reach into the second result; its call is still open there.
  model.Queue(SummaryReply());
  ASSERT_TRUE(agent::Runtime().Compact(config, "system", messages,
                                       {{"inspect", "Inspect", "{}"}}, {},
                                       hooks, &context));
  ASSERT_EQ(messages.size(), 2u);
  EXPECT_TRUE(messages[0].context_summary);
  EXPECT_EQ(messages[1].content[0].text, std::string(36000, 'r'));
}

TEST_F(ContextBudget, ATooLargeRequestIsSummarizedAsATextTranscript) {
  // Ceiling 24000; the summary request must leave 16000 of 40000.
  config.context_window_tokens = 40000;
  Add("start");
  agent::ContentBlock call;
  call.type = "tool_use";
  call.id = "large";
  call.name = "inspect";
  messages.push_back(
      {"assistant", {call}, {}, {}, agent::ProviderAPI::AnthropicMessages});
  call.type = "tool_result";
  call.text = "HEAD" + std::string(40000, 'y') + "TAIL";
  messages.push_back(
      {"user", {call}, {}, {}, agent::ProviderAPI::AnthropicMessages});
  for (int i = 0; i < 4; ++i) Add(std::to_string(i) + std::string(19990, 'z'));
  model.Queue(SummaryReply());
  model.Queue(AnthropicText("done"));
  Run("system", {{"inspect", "Inspect", "{}"}});
  ASSERT_TRUE(Compacted());
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 2u);
  EXPECT_FALSE(requests[0].contains("\"tools\""));
  EXPECT_TRUE(requests[1].contains("\"tools\""));
  const auto sent = ::tsugumi::json::Array(
      ::tsugumi::json::Object(requests[0]).at("messages"));
  ASSERT_EQ(sent.size(), 1u);
  const auto transcript = JsonString(requests[0], "/messages/0/content/0/text");
  EXPECT_TRUE(transcript.starts_with("The conversation so far"));
  EXPECT_TRUE(transcript.contains("[tool call large inspect]"));
  EXPECT_TRUE(transcript.contains("[tool result large]\nHEAD"));
  EXPECT_TRUE(transcript.contains("TAIL"));
  EXPECT_TRUE(transcript.contains("[38008 characters omitted]"));
  EXPECT_TRUE(transcript.contains("0zzz"));
  EXPECT_FALSE(transcript.contains("1zzz"));
  EXPECT_TRUE(JsonString(requests[0], "/messages/0/content/1/text")
                  .starts_with("Write a checkpoint"));
  // The newest three messages fit in 15000 tokens and stay as they were.
  ASSERT_EQ(messages.size(), 5u);
  EXPECT_TRUE(messages[1].content[0].text.starts_with("1zzz"));
  EXPECT_EQ(messages[3].content[0].text.substr(0, 1), "3");
}

TEST_F(ContextBudget, ATranscriptThatDoesNotFitEndsTheTurnUnsent) {
  config.context_window_tokens = 20000;
  // The two older messages leave no room for the summary in 20000.
  Add(std::string(20000, 'a'));
  Add(std::string(20000, 'a'));
  Add(std::string(40000, 'b'));
  Add("latest");
  const auto original = agent::SerializeMessages(messages);
  const auto result =
      agent::Runtime().Run(config, "system", messages, {}, {}, hooks, &context);
  EXPECT_EQ(result.outcome, agent::RunOutcome::Failed);
  EXPECT_TRUE(result.error.starts_with(
      "the conversation summary request needs about "));
  EXPECT_TRUE(
      result.error.ends_with("the model's context window is 20000 tokens"));
  EXPECT_EQ(failure, Tsugumi::Service::FailureCode::context_full);
  EXPECT_TRUE(model.Requests().empty());
  EXPECT_EQ(agent::SerializeMessages(messages), original);
}

TEST_F(ContextBudget, ContextRefusalCompactsOnceThenEndsWithContextFull) {
  // An unknown window: only the provider's refusal limits the request.
  config.context_window_tokens = 0;
  for (int i = 0; i < 3; ++i) Add("earlier " + std::to_string(i));
  model.QueueHTTP(R"({"error":{"message":"prompt is too long"}})", 400);
  model.Queue(SummaryReply());
  model.Queue(AnthropicText("done"));
  Run();
  ASSERT_TRUE(Compacted());
  auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 3u);
  // The refused conversation goes as text.
  EXPECT_TRUE(JsonString(requests[1], "/messages/0/content/0/text")
                  .contains("[user]\nearlier 0"));
  EXPECT_EQ(JsonString(requests[2], "/messages/1/content/0/text"), "earlier 2");
  // A refusal after compaction ends the turn with the provider's message.
  events.clear();
  for (int i = 0; i < 3; ++i) Add("later " + std::to_string(i));
  model.QueueHTTP(R"({"error":{"message":"prompt is too long"}})", 400);
  model.Queue(SummaryReply());
  model.QueueHTTP(R"({"error":{"message":"prompt is too long"}})", 400);
  const auto result =
      agent::Runtime().Run(config, "system", messages, {}, {}, hooks, &context);
  EXPECT_EQ(result.outcome, agent::RunOutcome::Failed);
  EXPECT_EQ(result.error, "model returned HTTP 400: prompt is too long");
  EXPECT_EQ(failure, Tsugumi::Service::FailureCode::context_full);
  EXPECT_EQ(model.Requests().size(), requests.size() + 3);
}

auto StoreModelWindow(sql::Db& db, std::string_view provider,
                      std::string_view profile, std::string_view account,
                      std::string id, uint32_t tokens) -> void {
  namespace HS = Tsugumi::HostState;
  HS::ModelCatalogT catalog;
  auto& model =
      catalog.models.emplace_back(std::make_unique<HS::CatalogModelT>());
  model->id = std::move(id);
  model->context_window_tokens = tokens;
  db.prepare("INSERT OR REPLACE INTO model_lists VALUES(?,?,?,?)")
      .bind(1, provider)
      .bind(2, profile)
      .bind(3, account)
      .bind_blob(4, flat::encode<HS::ModelCatalog>(catalog))
      .run();
}

TEST(HostContextWindow, CatalogOverridesTheFallbackBudget) {
  TemporaryDirectory directory;
  host::HostStore home(directory.path);
  host::StateGate settings_gate;
  host::Credentials credentials{settings_gate, home.db, {}};
  auto& db = home.db;
  StoreModelWindow(db, "fixture", "desktop", "desktop", "fixture-model", 100000);
  auto secrets = std::make_unique<MemorySecrets>();
  secrets->values["desktop:anthropic"] = "TEST_KEY";
  secrets->values["desktop:openai"] = "TEST_KEY";
  host::Settings settings(
      directory.path, credentials,
      std::move(secrets));
  const auto fallback = settings.Resolve({}).context_window_tokens;
  StoreModelWindow(db, "anthropic", "desktop", "desktop", "claude-sonnet-5-5", 100000);
  const auto override_budget = settings.Resolve({}).context_window_tokens;
  EXPECT_LT(override_budget, fallback);
  const auto config = settings.Resolve(
      {.provider_id = Tsugumi::Service::ProviderId::fixture, .model = "fixture-model"});
  EXPECT_EQ(config.context_window_tokens, override_budget);
  EXPECT_EQ(host::Models::ContextWindowTokens(db, "fixture", "fixture-model"),
            100000u);
}

TEST(HostContextWindow, ReportedWindowsBelongToTheSelectedConnection) {
  TemporaryDirectory directory;
  host::HostStore home(directory.path);
  host::StateGate settings_gate;
  host::Credentials credentials{settings_gate, home.db, {}};
  auto secrets = std::make_unique<MemorySecrets>();
  secrets->values["desktop:anthropic"] = "TEST_KEY";
  secrets->values["web:anthropic"] = "TEST_KEY";
  host::Settings settings(directory.path, credentials, std::move(secrets));
  // An API-key connection is its profile; a ChatGPT plan's is its account.
  const auto window = [](std::string_view provider, std::string_view profile,
                         std::string_view account) {
    return (provider == "chatgpt" ? account == "first" : profile == "desktop")
               ? 1000000u
               : 128000u;
  };
  for (const auto* provider : {"anthropic", "chatgpt"})
    for (const auto* profile : {"desktop", "web"})
      for (const auto* account : {"first", "second"}) {
        StoreModelWindow(
            home.db, provider, profile,
            std::string_view(provider) == "chatgpt" ? account : profile,
            "shared-model", window(provider, profile, account));
        EXPECT_EQ(host::Models::ContextWindowTokens(
                      home.db, provider, "shared-model", profile, account),
                  window(provider, profile, account));
      }
  for (const auto* profile : {"web", "desktop", "web"}) {
    const auto expected = window("anthropic", profile, "");
    EXPECT_EQ(settings
                  .Resolve({.profile = profile,
                            .provider_id = Tsugumi::Service::ProviderId::anthropic,
                            .model = "shared-model"})
                  .context_window_tokens,
              expected);
  }
  EXPECT_EQ(host::Models::ContextWindowTokens(home.db, "anthropic",
                                              "shared-model", "other", "first"),
            0u);
  StoreModelWindow(home.db, "chatgpt", "desktop", "desktop", "default", 654321);
  EXPECT_EQ(host::Models::ContextWindowTokens(home.db, "chatgpt", "default", ""),
            654321u);
}

}  // namespace
}  // namespace tsugumi::test

namespace tsugumi::test {
TEST(HostSettingsStore,
     TrustedFoldersAreCanonicalAndRejectInvalidRegistrationAtomically) {
  TemporaryDirectory directory;
  host::StateGate settings_gate;
  host::HostStore settings_store{directory.path};
  host::Credentials credentials{settings_gate, settings_store.db, {}};
  const auto folder = directory.path / "trusted";
  std::filesystem::create_directory(folder);
  std::filesystem::create_directory_symlink(folder, directory.path / "link");
  host::Settings service(
      directory.path, credentials,
      std::make_unique<MemorySecrets>());
  auto revision = ReadSettingsRevision(service);
  auto update = [&](const std::string& raw,
                    const std::string& profile = "desktop") {
    H::RequestT request;
    H::SettingsUpdateRequestT value;
    value.profile = profile;
    value.revision = revision;
    auto item = std::make_unique<H::SettingT>();
    item->key = "agent.trustedFolders";
    item->value = SettingBytes(raw);
    value.changes.push_back(std::move(item));
    request.value.Set(std::move(value));
    flatbuffers::FlatBufferBuilder builder;
    H::MessageT message;
    message.request_id = 1;
    message.payload.Set(std::move(request));
    H::FinishMessageBuffer(builder, H::Message::Pack(builder, &message));
    const auto reply = service.Handle(
        *H::GetMessage(builder.GetBufferPointer())->payload_as_Request(), 1);
    const auto* result = H::GetMessage(reply.data())->payload_as_Reply();
    if (const auto* settings = result->value_as_Settings()) {
      revision = settings->revision()->str();
      return true;
    }
    return false;
  };
  EXPECT_TRUE(host::TrustedFolders(settings_store.db).empty());
  EXPECT_TRUE(update("[" + Quote((directory.path / "link").string()) + "," +
                     Quote(folder.string()) + "]"));
  const std::vector<std::string> expected{
      std::filesystem::canonical(folder).string()};
  EXPECT_EQ(host::TrustedFolders(settings_store.db), expected);
  EXPECT_FALSE(update(R"(["relative"])"));
  EXPECT_FALSE(update("[" + Quote((directory.path / "absent").string()) + "]"));
  EXPECT_FALSE(update(R"([42])"));
  EXPECT_EQ(host::TrustedFolders(settings_store.db), expected);
  std::filesystem::rename(folder, directory.path / "moved");
  EXPECT_TRUE(update("[" + Quote(expected.front()) + "," +
                     Quote((directory.path / "moved").string()) + "]"));
  EXPECT_EQ(host::TrustedFolders(settings_store.db).size(), 2u);
  EXPECT_TRUE(update("[]"));
  EXPECT_TRUE(host::TrustedFolders(settings_store.db).empty());
}
}  // namespace tsugumi::test
