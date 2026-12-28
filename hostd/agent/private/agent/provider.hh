// Model transport belongs to the core. It receives authorized context only;
// it has no project, filesystem, or RPC access of its own.
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tsugumi/protocol/agent_generated.h"
#include "tsugumi/protocol/service_common_generated.h"

namespace tsugumi::agent {

enum class ProviderAPI { AnthropicMessages, OpenAIResponses };
enum class ProviderAuth { None, ApiKey, ChatGPT };

// The wire protocol and the authorization of each provider Tsugumi
// implements. The local fixture speaks Messages without a credential.
constexpr auto Api(Tsugumi::Service::ProviderId provider) -> ProviderAPI {
  using enum Tsugumi::Service::ProviderId;
  return provider == openai || provider == chatgpt
             ? ProviderAPI::OpenAIResponses
             : ProviderAPI::AnthropicMessages;
}
constexpr auto Auth(Tsugumi::Service::ProviderId provider) -> ProviderAuth {
  using enum Tsugumi::Service::ProviderId;
  return provider == chatgpt   ? ProviderAuth::ChatGPT
         : provider == fixture ? ProviderAuth::None
                               : ProviderAuth::ApiKey;
}

struct ProviderConfig {
  // The provider the configuration was resolved for; none for a request to
  // an account endpoint (token refresh) rather than to a model provider.
  Tsugumi::Service::ProviderId provider = Tsugumi::Service::ProviderId::none;
  ProviderAPI api = ProviderAPI::AnthropicMessages;
  ProviderAuth auth = ProviderAuth::ApiKey;
  std::string base_url;
  std::string model;
  std::string credential;
  // A credential refresh is owned by the core host, never by a UI transport.
  // The argument is the refused token, or empty for the initial request.
  std::function<std::string(std::string_view)> access_token;
  std::string effort;
  // The one reply token limit; Max effort raises it to the catalog's
  // largeOutputTokens.
  uint32_t max_tokens = 32768;
  // The model's context window (input and reply together); 0 when unknown,
  // and then only the provider's refusal limits a request.
  uint32_t context_window_tokens = 0;
  bool web_search = false;
  // Host-set domain lists for web search, passed to the provider's search
  // tool. A domain on both lists is blocked.
  std::vector<std::string> search_allowed_domains;
  std::vector<std::string> search_blocked_domains;
  bool fast = false;
};
// A configuration of `provider` with its API and authorization; throws for
// ProviderId::none.
auto ForProvider(Tsugumi::Service::ProviderId provider) -> ProviderConfig;
// The provider a setting or a stored record names; throws for any other text,
// "none" included.
auto ProviderNamed(std::string_view name) -> Tsugumi::Service::ProviderId;

struct Image {
  std::string media_type;
  std::string data;
  auto operator==(const Image&) const -> bool = default;
};

struct WebSource {
  std::string url;
  std::string title;
  auto operator==(const WebSource&) const -> bool = default;
};

struct ContentBlock {
  // text, tool_use, tool_result, web_search. Provider-only blocks stay in
  // Message::provider_content and are never interpreted as executable tools.
  std::string type = "text";
  std::string text;
  std::string id;
  std::string name;
  std::string input = "{}";
  bool is_error = false;
  std::vector<Image> images;
  // Provenance is retained through persistence and compaction. The core host
  // must authorize these resources before any subsequent model request.
  std::vector<std::string> resource_ids;
  std::vector<WebSource> sources;
  std::string error;
  auto operator==(const ContentBlock&) const -> bool = default;
};

struct Message {
  std::string role = "user";
  std::vector<ContentBlock> content;
  std::string display;
  // Anthropic's complete content array, including signed thinking/search
  // blocks. OpenAI's complete output array when provider_api is Responses.
  std::string provider_content;
  ProviderAPI provider_api = ProviderAPI::AnthropicMessages;
  // Model context produced by compaction, never a user-authored message.
  bool context_summary = false;
  // A host note the chat shows as a row, instead of the text the model reads
  // (JSON: kind "run_ended", run_id, state).
  std::string note = {};
};

struct ToolSpec {
  std::string name;
  std::string description;
  std::string input_schema = "{\"type\":\"object\",\"properties\":{}}";
};

struct Usage {
  uint64_t input_tokens = 0;
  uint64_t output_tokens = 0;
  uint64_t cache_read_tokens = 0;
  uint64_t cache_write_tokens = 0;
};

struct ModelEvent {
  // text, toolInput, searchStarted, searchFinished, citation.
  Tsugumi::Agent::EventKind kind{};
  std::string text;
  std::string id;
  std::string name;
  uint32_t index = 0;
};

struct ModelReply {
  Message message{"assistant", {}, {}, {}, ProviderAPI::AnthropicMessages};
  std::string stop_reason;
  Usage usage;
};

class Cancelled final : public std::runtime_error {
 public:
  Cancelled() : std::runtime_error("cancelled") {}
};

class ProviderError final : public std::runtime_error {
 public:
  ProviderError(std::string message, bool retryable = false, int status = 0,
                std::chrono::milliseconds retry_after = {},
                std::string code = {}, int curl_code = 0);
  bool retryable;
  int status;
  std::chrono::milliseconds retry_after;
  // The provider's own error code, or a host-defined ChatGPT account state
  // (chatgpt_sign_in_required, chatgpt_plan_disabled).
  std::string code;
  int curl_code;
  bool sign_in_required = false;
  // The failure the services report: a ChatGPT account state, otherwise
  // provider_error with provider_code() carrying the provider's own code.
  auto reason_code() const -> Tsugumi::Service::FailureCode;
  auto provider_code() const -> std::string;
};

// Runs one HTTP streaming request on the caller's worker thread. The callback
// is synchronous and may throw; no exception crosses a libcurl C callback.
auto StreamReply(const ProviderConfig& config, std::string_view system,
                 const std::vector<Message>& messages,
                 const std::vector<ToolSpec>& tools, std::stop_token stop,
                 const std::function<void(const ModelEvent&)>& event,
                 const std::function<std::string()>& allocate_call = {})
    -> ModelReply;

struct ModelInfo {
  std::string id;
  std::string name;
  uint32_t context_window_tokens = 0;
};
auto ListModels(const ProviderConfig& config, std::stop_token stop)
    -> std::vector<ModelInfo>;

struct CredentialRefresh {
  std::string endpoint;
  std::string client_id;
  std::string refresh_token;
  std::string resource;
};

struct RefreshedCredential {
  std::string access_token;
  std::string refresh_token;
  std::string id_token;
  std::string scope;
  bool has_scope = false;
  uint64_t expires_in = 3600;
};

// The host serializes refreshes per registration and persists a rotated
// refresh token together with its access token before using either one.
auto RefreshCredential(const CredentialRefresh& request, std::stop_token stop)
    -> RefreshedCredential;
auto RevokeCredential(std::string_view endpoint, std::string_view client_id,
                      std::string_view refresh_token, std::stop_token stop)
    -> void;

auto SerializeMessages(const std::vector<Message>& messages) -> std::string;
auto ParseMessages(std::string_view json) -> std::vector<Message>;
auto ValidToolArguments(std::string_view json) -> bool;

// Selections contain no credentials. The host resolves them against current
// settings when a turn, helper or summary needs a provider.
struct ProviderHost {
  std::function<Tsugumi::Service::ProviderSelectionT(const std::string&)>
      selection;
  std::function<ProviderConfig(const Tsugumi::Service::ProviderSelectionT&)>
      resolve;

  auto ForConversation(const std::string& id) const -> ProviderConfig {
    return resolve(selection(id));
  }
};

}  // namespace tsugumi::agent
