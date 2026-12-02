#include "nix_evaluator_wire.hh"

namespace tsugumi::nix_eval {

auto pack_source(const std::string& name, const NixSource& source)
    -> Tsugumi::Document::LockEntryT {
  Tsugumi::Document::LockEntryT result;
  result.name = name;
  result.url = source.url;
  result.rev = source.rev;
  result.immutableUrl = source.immutable_url;
  result.narHash = source.nar_hash;
  return result;
}

auto unpack_source(const Tsugumi::Document::LockEntryT& source) -> NixSource {
  return {source.url, source.rev, source.narHash, source.immutableUrl};
}

auto pack_scope(const NixCall& call) -> std::unique_ptr<E::ScopeT> {
  auto result = std::make_unique<E::ScopeT>();
  for (const auto& definition : call.definitions) {
    auto entry = std::make_unique<E::DefinitionScopeT>();
    entry->directory = definition.directory;
    entry->card = definition.card;
    entry->files = definition.files;
    entry->generated_inputs = definition.generated_inputs;
    entry->digest = definition.digest;
    result->definitions.push_back(std::move(entry));
  }
  for (const auto& [name, source] : call.locked_nix_path)
    result->entries.push_back(std::make_unique<Tsugumi::Document::LockEntryT>(
        pack_source(name, source)));
  return result;
}

auto unpack_scope(const E::ScopeT& data, NixCall& call) -> void {
  for (const auto& def : data.definitions)
    call.definitions.push_back({def->directory, def->card, def->files,
                                def->generated_inputs, def->digest});
  for (const auto& source : data.entries)
    call.locked_nix_path.emplace(source->name, unpack_source(*source));
}

}  // namespace tsugumi::nix_eval
