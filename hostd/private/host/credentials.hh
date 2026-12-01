#pragma once

#include <functional>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "host/state_gate.hh"
#include "tsugumi/protocol/host_state_generated.h"
#include "tsugumi/util/sqlite.hh"

namespace tsugumi::host {
struct Credentials {
  Credentials(StateGate& gate, sql::Db& db, std::stop_token stop);
  auto Get(const std::string& id) -> Tsugumi::HostState::CredentialT;
  auto Save(const std::string& id, const Tsugumi::HostState::CredentialT& value)
      -> void;
  auto AccessToken(const std::string& id, std::string_view stale,
                   const std::function<void(const std::string&)>& changed = {})
      -> std::string;
  // Caller serializes account changes with credential_mutex.
  auto Revoke(const std::string& id) -> bool;
  auto Secrets() -> std::vector<std::string>;

  StateGate& gate;
  sql::Db& db;
  std::stop_token stop;
  std::mutex credential_mutex;
};
}  // namespace tsugumi::host
