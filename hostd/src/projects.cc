#include "host/projects.hh"

#include <algorithm>
#include <fstream>

#include "agent/wire.hh"
#include "host/agent_exclude.hh"
#include "host/demo_index.hh"
#include "host/failure.hh"
#include "host/layout_saving.hh"
#include "host/skills.hh"
#include "host/state_file.hh"
#include "tsugumi/document/document.hh"
#include "tsugumi/protocol/host_state_generated.h"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/json_object.hh"
#include "tsugumi/util/time.hh"

namespace tsugumi::host {
namespace {
namespace A = Tsugumi::Host;
namespace S = Tsugumi::HostState;
namespace D = Tsugumi::DemoIndex;
namespace f = std::filesystem;
namespace json = ::tsugumi::json;

auto DemoLanguage(Tsugumi::Host::Language language) -> std::string {
  switch (language) {
    case Tsugumi::Host::Language::Ja: return "ja";
    case Tsugumi::Host::Language::En: return "en";
  }
  throw ProjectFailure(FailureCode::invalid_language,
                       "Choose ja or en for the demo catalog");
}

auto Name(const std::string& name) -> void {
  // A single folder component, preserved verbatim (never sanitized).
  if (name.empty() || !fs::valid_relative_path(name) || name == "." ||
      name == ".." || name.back() == '.' || name.front() == ' ' ||
      name.back() == ' ' ||
      std::any_of(name.begin(), name.end(), [](unsigned char c) {
        return c < 32 || c == 127 ||
               std::string_view("/\\<>:\"|?*").find(c) !=
                   std::string_view::npos;
      }))
    throw ProjectFailure(FailureCode::invalid_project_name,
                         "Choose a non-empty folder name without separators, "
                         "control characters or reserved punctuation");
}

auto Path(const std::string& value) -> f::path {
  if (value.empty() || value.contains('\0'))
    throw ProjectFailure(FailureCode::project_io_error,
                         "A host folder path is required");
  return f::absolute(value).lexically_normal();
}

auto Info(const f::path& folder) -> A::ProjectInfoT {
  if (!f::is_regular_file(folder / "tsugumi.json"))
    throw ProjectFailure(FailureCode::invalid_project,
                         "Choose a folder containing tsugumi.json");
  const auto bytes = fs::read_beneath(folder, "tsugumi.json");
  parse_project_json(bytes);
  const auto name = json::Text(json::Object(bytes), "name");
  A::ProjectInfoT info;
  info.path = f::canonical(folder).string();
  info.name = name;
  return info;
}

// Destination ownership is established before writing any files. Never remove
// somebody else's pre-existing folder on failure, including an accepted empty
// one.
// A folder a person merely looked at in Finder holds a .DS_Store; that is
// still an empty folder to them.
auto HoldsNothing(const f::path& folder) -> bool {
  for (const auto& entry : f::directory_iterator(folder))
    if (entry.path().filename() != ".DS_Store") return false;
  return true;
}

auto Prepare(const f::path& destination) -> bool {
  if (f::is_symlink(f::symlink_status(destination)))
    throw ProjectFailure(
        FailureCode::folder_not_empty,
        "The destination must be a new or empty folder, not a symbolic link");
  if (f::exists(destination)) {
    if (!f::is_directory(destination) || !HoldsNothing(destination))
      throw ProjectFailure(
          FailureCode::folder_not_empty,
          "The destination is not empty; choose an empty folder or a new name");
    return false;
  }
  f::create_directories(destination.parent_path());
  if (!f::create_directory(destination))
    throw ProjectFailure(FailureCode::folder_not_empty,
                         "The destination was created by another operation");
  return true;
}

// Both duplication and import use this traversal. Hidden definition files
// are source data; only repository identity, run state and links are excluded.
template <typename Directory, typename File>
auto WalkProject(const f::path& source, const f::path& relative,
                 const Directory& directory, const File& file) -> void {
  std::vector<f::directory_entry> entries;
  for (const auto& entry : f::directory_iterator(source))
    entries.push_back(entry);
  std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
    return a.path().filename() < b.path().filename();
  });
  for (const auto& entry : entries) {
    const auto name = entry.path().filename();
    if (name == ".tsugumi" || name == ".git" || entry.is_symlink()) continue;
    const auto rel = relative / name;
    if (entry.is_directory()) {
      directory(rel);
      WalkProject(entry.path(), rel, directory, file);
    } else if (entry.is_regular_file()) {
      file(entry.path(), rel);
    }
  }
}

auto Copy(const f::path& source, const f::path& destination) -> void {
  WalkProject(
      source, {},
      [&](const auto& rel) {
        f::create_directory(destination / rel);
        f::permissions(destination / rel, f::perms::owner_all,
                       f::perm_options::add);
      },
      [&](const auto& path, const auto& rel) {
        f::copy_file(path, destination / rel);
        f::permissions(destination / rel,
                       f::status(path).permissions() | f::perms::owner_write);
      });
  f::permissions(destination, f::perms::owner_all, f::perm_options::add);
}

template <typename Write>
auto Populate(const f::path& destination, Write write) -> A::ProjectLocationT {
  const bool created = Prepare(destination);
  try {
    write();
    A::ProjectLocationT location;
    location.path = f::canonical(destination).string();
    return location;
  } catch (...) {
    if (created) {
      std::error_code ignored;
      f::remove_all(destination, ignored);
    } else {
      // Only this operation's files can be in the accepted empty destination.
      std::error_code ignored;
      for (const auto& entry : f::directory_iterator(destination))
        f::remove_all(entry.path(), ignored);
    }
    throw;
  }
}
template <class Action>
auto ProjectOperation(Action action) -> decltype(action()) {
  try {
    return action();
  } catch (const ProjectFailure&) {
    throw;
  } catch (const DocumentError& e) {
    throw ProjectFailure(FailureCodeNamed(e.code), e.what());
  } catch (const std::exception& e) {
    throw ProjectFailure(FailureCode::project_io_error, e.what());
  }
}
}  // namespace

auto AddProjectRunSettings(const f::path& project, const std::string& rel)
    -> std::vector<std::string> {
  return ProjectOperation([&] {
    if (rel != "tsugumi.json" && !IsExternalDocument(rel, "tsugumi.json"))
      throw ProjectFailure(FailureCode::invalid_path,
                           "Not a project's tsugumi.json: " + rel);
    auto result = add_run_settings(rel, fs::read_beneath(project, rel));
    if (!result.added.empty())
      fs::write_atomic(project / rel, result.document.text);
    return std::move(result.added);
  });
}

auto ReadProjectFiles(const std::string& path,
                      const std::function<void(const std::string&)>& authorize)
    -> std::map<std::string, std::string> {
  const auto root = authorize ? Path(path) : f::canonical(Path(path));
  if (authorize) {
    authorize(root.string());
    authorize((root / "tsugumi.json").string());
  }
  Info(root);
  std::map<std::string, std::string> files;
  uint64_t total = 0;
  constexpr uint64_t kLimit = 64 << 20;
  WalkProject(
      root, {},
      [&](const auto& rel) {
        if (authorize) authorize((root / rel).string());
      },
      [&](const auto& file, const auto& rel) {
        if (authorize) authorize(file.string());
        if (f::file_size(file) > kLimit - total || files.size() >= 65536)
          throw ProjectFailure(FailureCode::project_too_large,
                               "The project exceeds the import limit");
        auto bytes = fs::read_beneath(root, rel);
        if (bytes.size() > kLimit - total)
          throw ProjectFailure(FailureCode::project_too_large,
                               "The project exceeds the import limit");
        total += bytes.size();
        files.emplace(rel.generic_string(), std::move(bytes));
      });
  return files;
}

auto ProjectDisplayName(const std::filesystem::path& folder) -> std::string {
  try {
    return Info(folder).name;
  } catch (const std::exception&) {
    return folder.filename().string();
  }
}

auto Projects::Handles(A::RequestPayload type) -> bool {
  return type >= A::RequestPayload::HostProjectDefaultsRequest &&
         type <= A::RequestPayload::HostRecentForgetRequest;
}

auto Projects::Catalog(const std::string& language) const
    -> std::vector<std::unique_ptr<D::DemoT>> {
  if (demos_.empty()) return {};
  const auto root = f::absolute(demos_) / language;
  std::optional<D::IndexT> index;
  try {
    index = demo_index::Read(root / "index.json");
  } catch (const std::runtime_error& e) {
    throw ProjectFailure(FailureCode::demo_not_found, e.what());
  }
  if (!index) return {};
  for (auto& demo : index->demos) {
    Name(demo->id);
    if (!fs::valid_relative_path(demo->path) ||
        !fs::resolves_inside(root, root / demo->path))
      throw ProjectFailure(FailureCode::demo_not_found,
                           "The bundled demo path is invalid");
    demo->path = (root / demo->path).string();
  }
  return std::move(index->demos);
}

auto Projects::Recents() const
    -> std::vector<std::unique_ptr<A::RecentProjectT>> {
  auto entries =
      state_file::Unpack<S::RecentProjects>(fs::read_file(registry_)).projects;
  std::erase_if(entries, [](const auto& entry) {
    return !f::is_regular_file(f::path(entry->path) / "tsugumi.json");
  });
  return entries;
}

auto Projects::Store(std::vector<std::unique_ptr<A::RecentProjectT>> entries)
    -> void {
  S::RecentProjectsT stored;
  stored.projects = std::move(entries);
  fs::write_atomic(registry_, state_file::Pack<S::RecentProjects>(stored),
                   0600);
}

auto Projects::Create(const std::string& parent, const std::string& name)
    -> A::ProjectLocationT {
  return ProjectOperation([&] {
    Name(name);
    const auto document = initial_project_json(name, AgentExclude::Defaults());
    const auto destination = Path(parent) / name;
    auto location = Populate(destination, [&] {
      fs::write_atomic(destination / "tsugumi.json", document);
      fs::write_atomic(destination / "layout.bin",
                       document_text::pack<Tsugumi::Layout::Layout>(
                           Tsugumi::Layout::LayoutT{}));
    });
    if (db_)
      SetProjectTrust(*db_, location.path, A::ProjectTrustDecision::Trusted);
    return location;
  });
}

auto Projects::Remember(const std::string& folder) -> A::RecentProjectT {
  return ProjectOperation([&] {
    const auto info = Info(Path(folder));
    auto entries = Recents();
    std::erase_if(entries,
                  [&](const auto& entry) { return entry->path == info.path; });
    auto now = now_ms();
    // Strictly increasing times preserve order even within one clock tick.
    if (!entries.empty())
      now = std::max<int64_t>(now, entries.front()->opened_at + 1);
    A::RecentProjectT recent;
    recent.path = info.path;
    recent.name = info.name;
    recent.opened_at = now;
    entries.insert(entries.begin(),
                   std::make_unique<A::RecentProjectT>(recent));
    if (entries.size() > 30) entries.resize(30);
    Store(std::move(entries));
    return recent;
  });
}

auto Projects::Handle(const A::Request& request, uint64_t id) -> std::string {
  return ProjectOperation([&]() -> std::string {
    auto reply = [id](auto value) {
      return agent::wire::HostReply(id, std::move(value));
    };
    switch (request.value_type()) {
      case A::RequestPayload::HostProjectDefaultsRequest: {
        A::ProjectDefaultsT value;
        value.agent_exclude = AgentExclude::Defaults();
        return reply(std::move(value));
      }
      case A::RequestPayload::HostProjectInfoRequest:
        return reply(Info(
            Path(request.value_as_HostProjectInfoRequest()->path()->str())));
      case A::RequestPayload::HostProjectCreateRequest: {
        const auto* p = request.value_as_HostProjectCreateRequest();
        return reply(Create(p->parent()->str(), p->name()->str()));
      }
      case A::RequestPayload::HostRecentRememberRequest:
        return reply(Remember(
            request.value_as_HostRecentRememberRequest()->path()->str()));
      case A::RequestPayload::HostProjectDuplicateRequest: {
        const auto* p = request.value_as_HostProjectDuplicateRequest();
        Name(p->name()->str());
        const auto source = f::canonical(Path(p->path()->str()));
        Info(source);
        const auto destination = Path(p->parent()->str()) / p->name()->str();
        if (fs::resolves_inside(source, destination))
          throw ProjectFailure(FailureCode::invalid_project,
                               "The copy must be outside the source project");
        return reply(Populate(destination, [&] {
          Copy(source, destination);
          load_from_disk(destination);
        }));
      }
      case A::RequestPayload::HostDemoCopyRequest: {
        const auto* p = request.value_as_HostDemoCopyRequest();
        const auto id = p->id()->str();
        const auto entries = Catalog(DemoLanguage(p->language()));
        for (const auto& entry : entries) {
          if (entry->id != id) continue;
          const auto parent = Path(p->parent()->str());
          auto destination = parent / id;
          for (int n = 2; f::exists(f::symlink_status(destination)); ++n)
            destination = parent / (id + "-" + std::to_string(n));
          const auto source = f::path(entry->path);
          Info(source);
          if (fs::resolves_inside(source, destination))
            throw ProjectFailure(FailureCode::invalid_project,
                                 "The copy must be outside the demo");
          auto location = Populate(destination, [&] {
            Copy(source, destination);
            // Used only by the bundled demos: a Draft demo names its finished
            // counterpart, and the copy records where that counterpart is in
            // this installation so the Agent cannot read the answer. The path
            // is absolute, so moving the app after the copy makes the finished
            // version readable again. This assumes the app is not moved; no
            // countermeasure will be added.
            const auto& counterparts = entry->agentExclude;
            if (!counterparts.empty()) {
              auto document = json::Object(
                  fs::read_file_or_throw(destination / "tsugumi.json"));
              auto entries = AgentExclude::Entries(json::Encode(document));
              for (const auto& relative : counterparts) {
                if (!fs::valid_relative_path(relative) ||
                    !fs::resolves_inside(demos_, demos_ / relative))
                  throw ProjectFailure(FailureCode::demo_not_found,
                                       "Invalid demo counterpart");
                entries.push_back(f::canonical(demos_ / relative).string());
              }
              document["agentExclude"] =
                  json::Encode(entries | std::views::transform(json::Quote));
              fs::write_atomic(destination / "tsugumi.json",
                               json::Encode(document) + '\n');
            }
          });
          if (db_)
            SetProjectTrust(*db_, location.path,
                            A::ProjectTrustDecision::Trusted);
          return reply(std::move(location));
        }
        throw ProjectFailure(FailureCode::demo_not_found,
                             "The bundled demo was not found");
      }
      case A::RequestPayload::HostRecentListRequest: {
        A::RecentListT value;
        value.projects = Recents();
        return reply(std::move(value));
      }
      case A::RequestPayload::HostDemoListRequest: {
        A::DemoListT value;
        for (const auto& entry : Catalog(DemoLanguage(
                 request.value_as_HostDemoListRequest()->language()))) {
          auto demo = std::make_unique<A::DemoT>();
          demo->id = entry->id;
          demo->path = entry->path;
          demo->title = entry->title;
          demo->description = entry->description;
          demo->field = entry->field;
          demo->tags = entry->tags;
          value.demos.push_back(std::move(demo));
        }
        return reply(std::move(value));
      }
      case A::RequestPayload::HostRecentForgetRequest: {
        auto entries = Recents();
        const auto* paths = request.value_as_HostRecentForgetRequest()->paths();
        std::vector<std::string> canonical_paths;
        if (paths)
          for (const auto* path : *paths)
            canonical_paths.push_back(
                f::weakly_canonical(Path(path->str())).string());
        if (paths)
          std::erase_if(entries, [&](const auto& entry) {
            return std::ranges::contains(canonical_paths, entry->path);
          });
        Store(std::move(entries));
        return reply(Tsugumi::Service::AcknowledgementT{});
      }
      default:
        throw ProjectFailure(FailureCode::invalid_request,
                             "Unsupported host project request");
    }
  });
}
}  // namespace tsugumi::host
