#include "nix_source_fetcher.hh"

#include <nix/store/globals.hh>
#include <optional>
#include <stdexcept>
#include <utility>

namespace tsugumi::nix_eval {

SourceFetcher::SourceFetcher() {
  nix::experimentalFeatureSettings.set("extra-experimental-features",
                                       "flakes fetch-tree");
  nix::loadConfFile(settings);
}

auto SourceFetcher::lock(const std::string& url) -> NixSource {
  const auto input = nix::fetchers::Input::fromURL(settings, url);
  const auto [path, locked] = input.fetchToStore(settings, *store);
  const auto hash = store->queryPathInfo(path)->narHash;
  const auto rev = locked.getRev();
  return {url, rev ? rev->to_string(nix::HashFormat::Base16, false) : "",
          hash.to_string(nix::HashFormat::SRI, true)};
}

auto SourceFetcher::materialize(const NixSource& source) -> std::string {
  auto input = nix::fetchers::Input::fromURL(settings, source.url);
  if (!source.rev.empty()) {
    const auto algorithm = source.rev.size() == 64
                               ? nix::HashAlgorithm::SHA256
                               : nix::HashAlgorithm::SHA1;
    input = input.applyOverrides(
        std::nullopt,
        nix::Hash::parseNonSRIUnprefixed(source.rev, algorithm));
  }
  auto attrs = input.toAttrs();
  attrs.insert_or_assign("narHash", source.nar_hash);
  return materialize(
      nix::fetchers::Input::fromAttrs(settings, std::move(attrs)));
}

auto SourceFetcher::materialize(const nix::fetchers::Input& input)
    -> std::string {
  const auto expected = input.getNarHash();
  if (!expected)
    throw std::runtime_error("nixPath source requires narHash");
  if (auto found = fetched.find(*expected); found != fetched.end())
    return store->printStorePath(found->second);
  // A locked fetchTree source is a fixed-output NAR named "source".
  // Reuse a valid object already in the store, including a flake input
  // fetched by the test harness, without a network round trip.
  auto path = store->makeFixedOutputPath(
      "source", {nix::FileIngestionMethod::NixArchive, *expected, {}});
  store->addTempRoot(path);
  if (!store->isValidPath(path))
    path = input.fetchToStore(settings, *store).first;
  store->addTempRoot(path);
  if (store->queryPathInfo(path)->narHash != *expected)
    throw std::runtime_error("nixPath source narHash mismatch");
  fetched.emplace(*expected, path);
  return store->printStorePath(path);
}

}  // namespace tsugumi::nix_eval
