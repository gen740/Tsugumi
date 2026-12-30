// The service uses the same explicit input/reply tables with a secret-store
// double. No platform Keychain or credential file is involved. Context-budget
// scenarios below use an external streaming HTTP fixture.
#include <gtest/gtest.h>

#include <algorithm>
#include <future>
#include <thread>

#include "../agent_fixture_server.hh"
#include "host/settings.hh"
#include "host/skills.hh"
#include "host/store.hh"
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
  host::Settings settings(directory.path, gate, store.db);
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
TEST(HostSettingsStore, AgentAnimationIsValidatedAndSurvivesReopening) {
  TemporaryDirectory directory;
  host::StateGate settings_gate;
  host::HostStore settings_store{directory.path};
  const auto make = [&] {
    return std::make_unique<host::Settings>(
        directory.path, settings_gate, settings_store.db,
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
}  // namespace
}  // namespace tsugumi::test

namespace tsugumi::test {
TEST(HostSettingsStore, VMSizeFollowsTheDefaultsUntilSetWithinLimits) {
  TemporaryDirectory directory;
  host::StateGate settings_gate;
  host::HostStore settings_store{directory.path};
  host::Settings service(
      directory.path, settings_gate, settings_store.db,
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
  std::unique_ptr<host::Settings> service;
  MemorySecrets* secrets = nullptr;
  std::string revision;
  auto Open() -> void {
    auto store = std::make_unique<MemorySecrets>();
    secrets = store.get();
    service = std::make_unique<host::Settings>(
        directory.path, settings_gate, settings_store.db,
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

}  // namespace
}  // namespace tsugumi::test
