// The filesystem reads of a restricted evaluation, so a later call can tell
// whether reusing its result is still sound.
#pragma once

#include <sys/stat.h>

#include <algorithm>
#include <format>
#include <functional>
#include <map>
#include <nix/util/hash.hh>
#include <nix/util/serialise.hh>
#include <nix/util/source-accessor.hh>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "nix_eval.hh"

namespace tsugumi::nix_eval {

// Observe below Nix's allow-list, including negative lookups and directory
// enumeration. Keep observations for the entire EvalState: cached imports and
// lazy nixpkgs values can otherwise hide reads on subsequent evaluations.
class EvaluationReads : public nix::SourceAccessor {
 public:
  EvaluationReads(nix::ref<nix::SourceAccessor> next,
                  const std::vector<NixDefinitionScope>& definitions)
      : next_(std::move(next)) {
    for (const auto& definition : definitions) {
      const nix::CanonPath root(definition.directory);
      roots_.emplace_back(root, false);
      directories_.try_emplace(root);
      const auto add_file = [&](const std::string& name) {
        auto path = root / nix::CanonPath(name);
        files_.insert(path);
        directories_[path.parent().value()]
                    [std::string(path.baseName().value())] = tRegular;
        for (path = *path.parent(); path != root; path = *path.parent())
          directories_[*path.parent()][std::string(*path.baseName())] =
              tDirectory;
      };
      for (const auto& name : definition.files) add_file(name);
      if (!definition.generated_inputs.empty()) {
        add_file("_inputs.fbs");
        generated_.emplace(root / "_inputs.fbs", definition.generated_inputs);
      }
    }
  }
  // The entry probes default.nix lazily, so this also covers dynamically
  // selected inputs, re-exports and failed lookups, without parsing Nix.
  auto used_definitions() const -> std::vector<uint32_t> {
    std::vector<uint32_t> result;
    for (uint32_t i = 0; i < roots_.size(); ++i)
      if (i == 0 || roots_[i].second) result.push_back(i);
    return result;
  }

  bool reusable = true;
  // Collected in filesystem callbacks, rooted only after evaluation returns:
  // a callback may be serializing a source on an already-locked store
  // connection.
  std::set<std::string> store_roots;
  std::function<bool(const nix::CanonPath&)> allowed_path;

  auto unchanged() -> bool {
    if (!reusable) return false;
    for (auto& [key, value] : reads_) {
      const auto& [op, path] = key;
      if (observe(op, nix::CanonPath(path)) != value) return false;
    }
    return true;
  }

  auto readFile(const nix::CanonPath& p, nix::Sink& sink,
                nix::fun<void(uint64_t)> size) -> void override {
    const bool definition = definition_path(p);
    if (const auto file = generated_.find(p); file != generated_.end()) {
      size(file->second.size());
      sink(file->second);
      return;
    }
    if (definition && !files_.contains(p))
      throw nix::Error("definition source '%s' is not confirmed", p.abs());
    if (!should_record(p)) {
      next_->readFile(p, sink, std::move(size));
      return;
    }
    nix::HashSink hash(nix::HashAlgorithm::SHA256);
    nix::LambdaSink forward([&](std::string_view bytes) {
      hash.writeUnbuffered(bytes);
      sink(bytes);
    });
    next_->readFile(p, forward, std::move(size));
    record('f', p,
           hash.finish().hash.to_string(nix::HashFormat::Base16, false));
  }
  auto maybeLstat(const nix::CanonPath& p) -> std::optional<Stat> override {
    auto result = fresh_lstat(p);
    remember('s', p, stat_text(result));
    return result;
  }
  auto readDirectory(const nix::CanonPath& p) -> DirEntries override {
    const bool definition = definition_path(p);
    if (const auto directory = directories_.find(p);
        directory != directories_.end())
      return directory->second;
    if (definition)
      throw nix::Error("definition directory '%s' is not confirmed", p.abs());
    auto result = next_->readDirectory(p);
    const bool filtered = std::any_of(
        result.begin(), result.end(),
        [&](const auto& item) { return !allowed_path(p / item.first); });
    // A store tree is immutable, but the allow-list's view of an ancestor
    // can grow when another evaluation grants an additional store path.
    remember('d', p, directory_digest(p, result), filtered);
    return result;
  }
  auto readLink(const nix::CanonPath& p) -> std::string override {
    if (definition_path(p))
      throw nix::Error("symbolic links are not definition sources");
    auto result = next_->readLink(p);
    remember('l', p, result);
    return result;
  }
  auto getPhysicalPath(const nix::CanonPath& p)
      -> std::optional<std::filesystem::path> override {
    if (definition_path(p)) return std::nullopt;
    // A consumer could read this path without going through the accessor.
    // Store contents are immutable; other physical reads cannot be tracked.
    if (!store_path(p))
      reusable = false;
    else
      remember('s', p, stat_text(next_->maybeLstat(p)));
    return next_->getPhysicalPath(p);
  }

 private:
  using Key = std::pair<char, std::string>;
  nix::ref<nix::SourceAccessor> next_;
  std::vector<std::pair<nix::CanonPath, bool>> roots_;
  std::set<nix::CanonPath> files_;
  std::map<nix::CanonPath, DirEntries> directories_;
  std::map<nix::CanonPath, std::string> generated_;
  std::map<Key, std::string> reads_;
  // Metadata is only a fast gate for rehashing: ctime also detects writes that
  // preserve mtime. Directories are always enumerated, not gated by mtime.
  std::map<std::string, std::pair<std::string, std::string>> hashes_;

  static auto digest(std::string_view bytes) -> std::string {
    return nix::hashString(nix::HashAlgorithm::SHA256, bytes)
        .to_string(nix::HashFormat::Base16, false);
  }
  static auto store_path(const nix::CanonPath& p) -> bool {
    // Only descendants of a store object are immutable, never /nix/store's
    // directory listing or a negative lookup of a not-yet-existing object.
    return p.abs().starts_with("/nix/store/");
  }
  auto definition_path(const nix::CanonPath& p) -> bool {
    for (auto& [root, used] : roots_) {
      if (!p.isWithin(root)) continue;
      used = true;
      return true;
    }
    return false;
  }
  auto fresh_lstat(const nix::CanonPath& p) -> std::optional<Stat> {
    if (definition_path(p)) {
      if (const auto file = generated_.find(p); file != generated_.end())
        return Stat{tRegular, file->second.size(), false, std::nullopt};
      if (!directories_.contains(p) && !files_.contains(p)) return std::nullopt;
      next_->invalidateCache(p);
      auto stat = next_->maybeLstat(p);
      if (!stat || stat->type != (files_.contains(p) ? tRegular : tDirectory))
        return std::nullopt;
      stat->isExecutable = false;
      return stat;
    }
    // Nix shares its POSIX stat cache across EvalStates. Project sources
    // retain their paths when edited or removed, unlike immutable store paths.
    if (!store_path(p)) next_->invalidateCache(p);
    return next_->maybeLstat(p);
  }
  static auto stat_text(const std::optional<Stat>& s) -> std::string {
    if (!s) return "missing";
    return std::format("{}:{}:{}", static_cast<int>(s->type),
                       s->fileSize.value_or(0), static_cast<int>(s->isExecutable));
  }
  static auto directory_text(const DirEntries& entries) -> std::string {
    std::string result;
    for (const auto& [name, type] : entries)
      result += std::to_string(name.size()) + ":" + name + ":" +
                std::to_string(type ? static_cast<int>(*type) : -1) + ";";
    return digest(result);
  }
  auto directory_digest(const nix::CanonPath& p, DirEntries entries)
      -> std::string {
    std::erase_if(entries, [&](const auto& item) {
      return !allowed_path(p / item.first);
    });
    return directory_text(entries);
  }
  auto file_digest(const nix::CanonPath& p) -> std::string {
    struct stat st{};
    if (::lstat(p.c_str(), &st) != 0) return "missing";
#ifdef __APPLE__
    const auto mt = st.st_mtimespec;
    const auto ct = st.st_ctimespec;
#else
    const auto mt = st.st_mtim;
    const auto ct = st.st_ctim;
#endif
    const auto stamp = std::format(
        "{}:{}:{}:{}:{}:{}:{}:{}", st.st_dev, st.st_ino, st.st_mode, st.st_size,
        mt.tv_sec, mt.tv_nsec, ct.tv_sec, ct.tv_nsec);
    auto& saved = hashes_[p.abs()];
    if (saved.first != stamp) saved = {stamp, digest(next_->readFile(p))};
    return saved.second;
  }
  auto observe(char op, const nix::CanonPath& p) -> std::string {
    try {
      switch (op) {
        case 'f':
          return file_digest(p);
        case 's':
          return stat_text(fresh_lstat(p));
        case 'd':
          return directory_digest(p, next_->readDirectory(p));
        case 'l':
          return next_->readLink(p);
      }
    } catch (const nix::Error&) {
      return "unreadable";
    }
    return "unknown";
  }
  auto should_record(const nix::CanonPath& p, bool filtered = false) -> bool {
    if (!reusable) return false;
    if (store_path(p)) {
      const auto end = p.abs().find('/', std::string("/nix/store/").size());
      const auto root = p.abs().substr(0, end);
      if (!store_roots.contains(root) &&
          next_->maybeLstat(nix::CanonPath(root))) {
        if (store_roots.size() >= 8192)
          reusable = false;
        else
          store_roots.insert(root);
      }
      if (store_roots.contains(root) && !filtered) return false;
    }
    // Bounded auxiliary memory even for a definition enumerating a huge tree.
    // Such evaluations still work, but are not reused.
    if (reads_.size() >= 8192) {
      reusable = false;
      reads_.clear();
      hashes_.clear();
    }
    return reusable;
  }
  auto remember(char op, const nix::CanonPath& p, const std::string& value,
                bool filtered = false) -> void {
    if (should_record(p, filtered)) record(op, p, value);
  }
  auto record(char op, const nix::CanonPath& p, const std::string& value)
      -> void {
    auto [it, inserted] = reads_.emplace(Key{op, p.abs()}, value);
    if (!inserted && it->second != value) reusable = false;
  }
};

}  // namespace tsugumi::nix_eval
