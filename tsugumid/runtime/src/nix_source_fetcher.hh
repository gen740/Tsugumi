// Locked nixPath sources: resolving a URL to its pin, and materializing a
// pinned source in the store after checking its NAR hash.
#pragma once

#include <map>
#include <nix/fetchers/fetch-settings.hh>
#include <nix/fetchers/fetchers.hh>
#include <nix/store/store-api.hh>
#include <nix/store/store-open.hh>
#include <nix/util/hash.hh>
#include <string>

#include "nix_eval.hh"

namespace tsugumi::nix_eval {

struct SourceFetcher {
  nix::fetchers::Settings settings;
  nix::ref<nix::Store> store = nix::openStore();
  std::map<nix::Hash, nix::StorePath> fetched;

  SourceFetcher();

  auto lock(const std::string& url) -> NixSource;
  auto materialize(const NixSource& source) -> std::string;
  auto materialize(const nix::fetchers::Input& input) -> std::string;
};

}  // namespace tsugumi::nix_eval
