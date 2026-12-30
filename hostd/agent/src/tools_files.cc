#include <algorithm>
#include <charconv>
#include <map>
#include <set>

#include "agent/tool_types.hh"
#include "agent/tools.hh"
#include "host/failure.hh"
#include "host/save.hh"
#include "tsugumi/document/document.hh"
#include "tsugumi/document/text.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/text.hh"

namespace tsugumi::agent {
namespace {
using host::Failure;
using host::FailureCode;
namespace H = Tsugumi::Host;
const std::set<std::string> kProtected{
    "tsugumi.json", "layout.bin",   "_card.json",  "README.md",
    "_comments.json", "_inputs.fbs", "_outputs.fbs"};
auto CardRoot(const std::string& path) -> std::string {
  if (!fs::valid_relative_path(path)) return {};
  auto rest = path;
  size_t prefix = 0;
  while (rest.starts_with("externals/")) {
    const auto end = rest.find('/', 10);
    if (end == std::string::npos ||
        !valid_name(std::string_view(rest).substr(10, end - 10)))
      return {};
    prefix += end + 1;
    rest.erase(0, end + 1);
  }
  if (!rest.starts_with("definitions/")) return {};
  const auto end = rest.find('/', 12);
  if (end == std::string::npos ||
      !valid_name(std::string_view(rest).substr(12, end - 12)))
    return {};
  return path.substr(0, prefix + end);
}
auto SourcePath(const std::string& path, bool shell = false) -> bool {
  const auto root = CardRoot(path);
  if (root.empty()) return false;
  for (const auto& part : std::filesystem::path(path))
    if (part == ".tsugumi" || part == ".git") return false;
  const auto file = path.substr(root.size() + 1);
  if (file.empty() || file == "_card.json" || file == "README.md" ||
      file == "_comments.json")
    return false;
  return !shell || !kProtected.contains(file);
}
}  // namespace

auto TrackedDataPaths(const std::string& project_json)
    -> std::vector<std::string> {
  std::vector<std::string> paths;
  for (const auto& raw : json::Array(
           json::Get(json::Object(project_json), "trackedPaths", "[]"))) {
    const auto path = json::String(raw);
    if (!fs::valid_relative_path(path)) continue;
    const auto first = *std::filesystem::path(path).begin();
    if (first == "tsugumi.json" || first == "definitions" ||
        first == "externals" || first == ".tsugumi")
      continue;
    paths.push_back(path);
  }
  return paths;
}

// Shape only the provider view. The saved transcript keeps the original bytes.
auto ClipMiddle(std::string_view text, size_t limit, std::string_view reference)
    -> std::string {
  if (text.size() <= limit) return std::string(text);
  const auto overhead = 128 + reference.size();
  const auto room = limit > overhead ? limit - overhead : 0;
  size_t head = room / 2;
  size_t tail = text.size() - (room - head);
  while (head && (static_cast<unsigned char>(text[head]) & 0xc0) == 0x80)
    --head;
  while (tail < text.size() &&
         (static_cast<unsigned char>(text[tail]) & 0xc0) == 0x80)
    ++tail;
  const auto exact = "\n[Omitted bytes [" + std::to_string(head) + "," +
                     std::to_string(tail) + ") (" +
                     std::to_string(tail - head) + " bytes); " +
                     std::string(reference) + "]\n";
  return std::string(text.substr(0, head)) + exact +
         std::string(text.substr(tail));
}

auto FileResultForModel(std::string_view raw, size_t limit,
                        std::string_view reference) -> std::string {
  auto envelope = json::Object(raw);
  const auto reply = json::Text(envelope, "reply");
  if (reply != "ProjectShellResult" && reply != "FileContent")
    return ClipMiddle(raw, limit, reference);
  const auto original_value = json::Object(json::Get(envelope, "value", "{}"));
  const bool shell = reply == "ProjectShellResult";
  const auto incomplete = [&](const json::Members& value) {
    return shell ? json::Bool(json::Get(value, "stdout_truncated")) ||
                       json::Bool(json::Get(value, "stderr_truncated"))
                 : !json::Bool(json::Get(value, "eof"), true);
  };
  if (raw.size() <= limit && !incomplete(original_value)) return std::string(raw);
  auto encode = [](const std::string& data) {
    return text::valid_utf8(data) && !data.contains('\0')
               ? json::Quote(data)
               : json::Encode(json::Members{
                     {"base64", json::Quote(crypto::base64(data))}});
  };
  // Budget encoded bytes, including JSON escaping or base64, for both streams
  // and metadata. The same rule also fits a smaller overflow-recovery request.
  for (size_t page_bytes = limit;; page_bytes /= 2) {
    auto value = original_value;
    for (const auto* field : {"bytes", "stdout_bytes", "stderr_bytes"}) {
      if (!value.contains(field)) continue;
      const auto original = host::DecodeSourceBytes(value.at(field));
      size_t count = original.size();
      std::string encoded = value.at(field);
      size_t head = count, tail = 0;
      while (encoded.size() > page_bytes && count) {
        count /= 2;
        head = shell ? count / 2 : count;
        tail = shell ? count - head : 0;
        if (text::valid_utf8(original)) {
          while (head && head < original.size() &&
                 (static_cast<unsigned char>(original[head]) & 0xc0) == 0x80)
            --head;
          while (tail &&
                 (static_cast<unsigned char>(original[original.size() - tail]) &
                  0xc0) == 0x80)
            --tail;
        }
        encoded = encode(original.substr(0, head) +
                         original.substr(original.size() - tail));
      }
      value[field] = encoded;
      if (head + tail == original.size()) continue;
      if (shell) {
        const auto prefix = std::string(field).substr(0, 6);
        value[prefix + "_truncated"] = "true";
        value[prefix + "_head_bytes"] = std::to_string(head);
        value[prefix + "_tail_bytes"] = std::to_string(tail);
      } else {
        const auto offset = json::Get(value, "offset", "0");
        const auto begin = json::UInt(json::String(offset, offset));
        value["next_offset"] = json::Quote(std::to_string(begin + head));
        value["eof"] = "false";
      }
    }
    if (incomplete(value)) value["hint"] =
        json::Quote(shell ? "For more output, " + std::string(reference) +
                                "; full_output_path holds the complete .stdout "
                                "and .stderr files."
                          : "Continue the same file read at next_offset; "
                            "size_bytes is the full file size. "
                            "Use project_copy to move files without reading "
                            "them, or project_shell to examine large files.");
    envelope["value"] = json::Encode(value);
    if (json::Encode(envelope).size() > limit && shell) {
      // A save can have thousands of changed files. Keep its outcome and
      // totals. The saved result retains the complete manifest.
      const auto files = json::Array(json::Get(value, "changed_files", "[]"));
      if (!files.empty()) {
        value["changed_files_count"] = std::to_string(files.size());
        value["changed_files"] = "[]";
        const auto output_hint = json::Text(value, "hint");
        value["hint"] = json::Quote(output_hint.empty()
            ? "For the complete changed-file list, " + std::string(reference)
            : output_hint + " The saved result also lists all changed files.");
      }
      if (value.contains("save")) {
        const auto save = json::Object(value.at("save"));
        json::Members summary;
        for (const auto* key : {"rev", "execution_rev", "op_id", "replayed"})
          if (save.contains(key)) summary[key] = save.at(key);
        value["save"] = json::Encode(summary);
      }
      envelope["value"] = json::Encode(value);
    }
    const auto shaped = json::Encode(envelope);
    // If metadata alone exceeds the cap, use the general saved-result view of
    // the original receipt, never cut an already shaped page or its offsets.
    if (shaped.size() <= limit) return shaped;
    if (page_bytes <= 2) return ClipMiddle(raw, limit, reference);
  }
}

auto Tools::FileOperation(const std::string& conversation,
                          const std::string& project, const std::string& name,
                          json::Members& args, const std::string& operation,
                          HelperScope* boundary, std::stop_token stop,
                          std::vector<std::string>& resources) -> std::string {
  auto check_cancelled = [&] {
    if (stop.stop_requested()) throw Cancelled();
  };
  check_cancelled();
  if (name == "project_copy" && !args.contains("base_rev"))
    throw Failure(FailureCode::invalid_request,
                  "project_copy requires base_rev from project_inspect");
  if (args.contains("base_rev")) {
    const auto raw = json::String(args.at("base_rev"), args.at("base_rev"));
    uint64_t parsed = 0;
    const auto number =
        std::from_chars(raw.data(), raw.data() + raw.size(), parsed);
    if (number.ec != std::errc{} || number.ptr != raw.data() + raw.size())
      throw Failure(FailureCode::invalid_request,
                    "base_rev must be an unsigned decimal integer");
  }
  const auto inspected = host::CaptureSaveBase(InspectProject(project, stop));
  const auto policy = ExclusionsFor(project, inspected);
  policy.Check("tsugumi.json");
  const auto snapshot =
      json::Object(policy.Filter(json::Encode(inspected.tool_view)));
  const auto revision = json::Get(snapshot, "rev");
  if (args.contains("base_rev") &&
      json::UInt(json::String(args.at("base_rev"), args.at("base_rev"))) !=
          json::UInt(json::String(revision, revision)))
    throw Failure(FailureCode::revision_conflict,
                  "The document changed since base_rev; inspect and retry");
  std::filesystem::path root;
  {
    std::lock_guard lock(mutex);
    root = registry.Root(project);
  }
  const bool version =
      name == "project_copy" && json::Text(args, "source") == "version";
  const auto from_commit = json::Text(args, "from_commit");
  if (version != args.contains("from_commit") ||
      (version && from_commit.empty()))
    throw Failure(FailureCode::invalid_request,
                  "from_commit is required only for source version");
  const bool version_card = version && args.contains("card");
  if (version && (version_card == args.contains("files") ||
                  version_card != args.contains("id")))
    throw Failure(FailureCode::invalid_request,
                  "Choose card + new id or files");
  const bool attached_card =
      json::Text(args, "source") == "attached" && args.contains("card");
  const bool attached_project = json::Text(args, "source") == "attached" &&
                                !attached_card && args.contains("id");
  if (name == "project_copy" &&
      (json::Text(args, "source") == "demo" || version_card || attached_card ||
       attached_project)) {
    H::ProjectOperateRequestT request;
    request.project_id = project;
    request.op_id = operation;
    if (attached_project) {
      H::ProjectImportT imported;
      imported.project_path = json::Text(args, "project_path");
      imported.path = json::Text(args, "folder");
      imported.id = json::Text(args, "id");
      imported.x = std::stod(json::Get(args, "x", "0"));
      imported.y = std::stod(json::Get(args, "y", "0"));
      request.body.Set(std::move(imported));
    } else {
      H::ProjectCopyT copy;
      copy.project_path = json::Text(args, "project_path");
      auto item = std::make_unique<H::ProjectCopyItemT>();
      copy.expected_rev = inspected.revision;
      if (version_card)
        item->from_commit = from_commit;
      else if (attached_card)
        item->folder = json::Text(args, "folder");
      else
        item->demo = json::Text(args, "demo");
      item->from = json::Text(args, "card");
      item->id = json::Text(args, "id");
      item->x = std::stod(json::Get(args, "x", "0"));
      item->y = std::stod(json::Get(args, "y", "0"));
      if (!version_card &&
          (attached_card ? item->folder.empty() : item->demo.empty()))
        throw Failure(FailureCode::invalid_request, attached_card
                                                        ? "folder is required"
                                                        : "demo is required");
      copy.items.push_back(std::move(item));
      request.body.Set(std::move(copy));
    }
    host::OperationContext context;
    context.origin = "agent";
    context.authorize_file = [&](const auto& path, const auto& base) {
      host::AgentExclude(root, base.files.at("tsugumi.json")).Check(path);
      if (version_card && boundary &&
          (path.starts_with("definitions/") || path.starts_with("externals/")))
        boundary->CheckFile(path, false,
                            HelperReader(project, stop, revision, &base));
    };
    context.authorize = [&](auto& plan, const auto& base) {
      host::AgentExclude(root, base.files.at("tsugumi.json"))
          .CheckSave(plan, base);
      if (args.contains("approved_permissions"))
        for (const auto& p : json::Array(args.at("approved_permissions")))
          plan.approved_permissions.push_back(json::String(p));
      if (boundary)
        boundary->CheckCurrentSave(
            plan, HelperReader(project, stop,
                               std::to_string(base.revision), &base));
    };
    return OperateProject(request, context, stop).json;
  }
  const auto read_scope =
      HelperReader(project, stop, revision, &inspected);
  auto check = [&](const std::string& path, bool writing) {
    policy.Check(path);
    if (boundary) boundary->CheckFile(path, writing, read_scope);
  };
  const auto private_path = ".tsugumi/agent-files/" + conversation +
                            (boundary && !boundary->scratch_identity().empty()
                                 ? "/helpers/" + boundary->scratch_identity()
                                 : "");
  const auto scratch_path = private_path + "/scratch";
  std::filesystem::create_directories(root / scratch_path);
  std::map<std::string, std::string> hashes;
  std::map<std::string, std::string> source_info;
  for (const auto& raw : json::Array(json::Get(snapshot, "sources", "[]"))) {
    const auto info = json::Object(raw);
    hashes[json::Text(info, "path")] = json::Text(info, "hash");
    source_info[json::Text(info, "path")] = raw;
  }
  for (const auto& raw :
       json::Array(json::Get(snapshot, "definitions", "[]"))) {
    const auto definition = json::Object(raw);
    const auto dir = "definitions/" + json::Text(definition, "id") + '/';
    for (const auto& [field, file] :
         {std::pair{"card_json", "_card.json"},
          {"readme", "README.md"},
          {"comments_json", "_comments.json"}}) {
      const auto bytes = json::Text(definition, field);
      if (!bytes.empty()) hashes[dir + file] = crypto::sha256_hex(bytes);
    }
  }
  std::vector<std::string> transfers, removals, summaries;
  auto stage = [&](const std::string& path, const std::string& from,
                   const std::string& source_root = "",
                   const std::string& expected_hash = "") {
    check_cancelled();
    if (!SourcePath(path))
      throw Failure(
          FailureCode::permission_denied,
          "Files go into an existing Card's sources (definitions/<id>/<file>); "
          "copy a whole Card with card + id: " +
              path);
    const auto card = CardRoot(path);
    if (!hashes.contains(card + "/_card.json"))
      throw Failure(FailureCode::not_found,
                    "Destination Card does not exist: " + card);
    check(path, true);
    json::Members transfer{{"path", json::Quote(path)},
                           {"from", json::Quote(from)}};
    if (version) transfer["from_commit"] = json::Quote(from_commit);
    if (!source_root.empty())
      transfer["source_root"] = json::Quote(source_root);
    if (!expected_hash.empty())
      transfer["expected_hash"] = json::Quote(expected_hash);
    if (hashes.contains(path))
      transfer["base_hash"] = json::Quote(hashes.at(path));
    transfers.push_back(json::Encode(transfer));
  };
  json::Members shell_result;
  if (name == "project_copy") {
    const auto source = json::Text(args, "source");
    const auto files = json::Array(json::Get(args, "files", "[]"));
    if (files.empty())
      throw Failure(
          FailureCode::invalid_request,
          "Supply a non-empty explicit list of files with from and to paths");
    std::set<std::string> destinations;
    for (const auto& raw : files) {
      if (stop.stop_requested()) throw Cancelled();
      const auto file = json::Object(raw);
      const auto from = json::Text(file, "from"), to = json::Text(file, "to");
      if (!destinations.insert(to).second)
        throw Failure(FailureCode::invalid_request,
                      "Duplicate destination: " + to);
      if (!SourcePath(to))
        throw Failure(
            FailureCode::permission_denied,
            "Files go into an existing Card's sources "
            "(definitions/<id>/<file>); copy a whole Card with card + id: " +
                to);
      check(to, true);
      if (source == "attached") {
        const auto folder = json::Text(args, "folder");
        std::lock_guard lock(mutex);
        const auto attached = registry.AttachedRoot(project, folder);
        policy.Check(std::filesystem::path(folder) / from);
        stage(to, from, attached);
      } else if (version) {
        if (CardRoot(from).empty())
          throw Failure(FailureCode::invalid_path,
                        "Choose a file inside a versioned Card");
        check(from, false);
        stage(to, from);
      } else if (source == "card") {
        check(from, false);
        if (!hashes.contains(from)) {
          if (fs::valid_relative_path(from)) {
            std::error_code error;
            const auto type =
                std::filesystem::symlink_status(root / from, error);
            if (!error && std::filesystem::is_directory(type))
              throw Failure(FailureCode::invalid_path,
                            from +
                                " is a folder; list its files or copy the "
                                "whole Card with card + id");
            if (!error && std::filesystem::exists(type) &&
                !std::filesystem::is_regular_file(type))
              throw Failure(
                  FailureCode::invalid_path,
                  from +
                      " is not a regular file; choose a regular file to copy");
          }
          throw Failure(FailureCode::not_found,
                        "Not a confirmed Card source: " + from);
        }
        stage(to, from, "", hashes.at(from));
      } else if (source == "scratch") {
        policy.Check(root / scratch_path / from);
        if (!fs::valid_relative_path(from))
          throw Failure(FailureCode::invalid_path,
                        "Invalid scratch path: " + from);
        stage(to, scratch_path + '/' + from);
      } else
        throw Failure(FailureCode::invalid_request, "Unknown file copy source");
    }
  } else {
    const auto work_path = private_path + "/commands/" + operation;
    const auto work = root / work_path;
    policy.Check(work);
    policy.Check(root / scratch_path);
    // A command has a fresh view; scratch and full output are conversation
    // data.
    if (std::filesystem::exists(work))
      throw Failure(
          FailureCode::outcome_unknown,
          "This shell workspace already exists; inspect its previous outcome");
    std::filesystem::create_directories(work / "attached");
    std::filesystem::create_directories(work / "scratch");
    if (!boundary) {
      fs::write_atomic(work / "tsugumi.json",
                       json::Text(snapshot, "project_json"));
    }
    // The command edits this copy; afterwards its changes are checked
    // (structural files, write scope, concurrent edits) and saved atomically.
    std::map<std::string, std::string> initial;
    for (const auto& [path, hash] : hashes) {
      if (CardRoot(path).empty() || policy.Contains(path)) continue;
      // Write scope permits creating/replacing sources without exposing an
      // existing file when this Card is absent from the separate read set.
      try {
        check(CardRoot(path) + "/source", true);
        std::filesystem::create_directories(work / CardRoot(path));
      } catch (const std::exception&) {
      }
      try {
        check(path, false);
      } catch (const std::exception&) {
        continue;
      }
      // Copy confirmed bytes directly; even a large existing source stays out
      // of both the model context and a whole-file host buffer.
      crypto::Sha256 digest;
      fs::copy_beneath(root, path, work / path, [&](std::string_view chunk) {
        check_cancelled();
        digest.update(chunk);
      });
      const auto disk_hash = digest.finish_hex();
      bool matches = disk_hash == hash;
      if (!matches && Document::is_document_file(path) &&
          (path.ends_with("/_card.json") || path.ends_with("/_comments.json")) &&
          std::filesystem::file_size(work / path) <= kMaxDocumentJsonBytes) {
        // A confirmed document is canonical JSON; its formatting on disk may
        // still reflect a human edit already accepted by the core.
        using namespace document_text;
        const auto kind =
            path.ends_with("/_card.json") ? Schema::Card : Schema::Comments;
        try {
          const auto data = fs::read_file_or_throw(work / path);
          matches = crypto::sha256_hex(print(kind, parse(kind, path, data))) ==
                    hash;
        } catch (const DocumentError&) {
          // An invalid file is an unconfirmed edit.
        }
      }
      if (!matches)
        throw Failure(FailureCode::external_change,
                      "Reload external edits before running shell: " + path);
      initial[path] = disk_hash;
    }
    // The project's tracked data, as read-only copies (clones where the
    // file system has them): the command reads them, and only tsugumi.json,
    // definitions/ and externals/ are saved back. attached/ and scratch/ are
    // the workspace's own folders.
    std::set<std::string> staged_data;
    if (!boundary)
      for (const auto& tracked :
           TrackedDataPaths(json::Text(snapshot, "project_json"))) {
        const auto first = *std::filesystem::path(tracked).begin();
        if (first == "attached" || first == "scratch") continue;
        std::error_code error;
        const auto status =
            std::filesystem::symlink_status(root / tracked, error);
        std::vector<std::string> files;
        if (std::filesystem::is_regular_file(status)) {
          files.push_back(tracked);
        } else if (std::filesystem::is_directory(status)) {
          for (const auto& file : fs::list_beneath(root, tracked).files)
            files.push_back(tracked + '/' + file);
        }
        for (const auto& file : files) {
          check_cancelled();
          if (policy.Contains(file) || !staged_data.insert(file).second)
            continue;
          const auto staged = work / file;
          std::filesystem::create_directories(staged.parent_path());
          if (!fs::clone_beneath(root, file, staged))
            fs::copy_beneath(root, file, staged,
                             [&](std::string_view) { check_cancelled(); });
          std::filesystem::permissions(staged,
                                       std::filesystem::perms::owner_read |
                                           std::filesystem::perms::group_read |
                                           std::filesystem::perms::others_read);
        }
      }
    std::vector<std::string> mounts;
    std::vector<std::string> folder_resources;
    {
      std::lock_guard lock(mutex);
      auto folders = db.prepare(
          "SELECT id,path FROM folders WHERE project=? ORDER BY path");
      folders.bind(1, project);
      while (folders.step()) {
        const auto folder = folders.text(1);
        if (policy.Contains(folder)) continue;
        const auto tag = crypto::sha256_hex(folder).substr(0, 16);
        std::filesystem::create_directories(work / "attached" / tag);
        mounts.push_back(json::Encode(json::Members{
            {"path", json::Quote(registry.AttachedRoot(project, folder))},
            {"name", json::Quote("attached/" + tag)}}));
        folder_resources.push_back(folders.text(0));
        resources.push_back(folders.text(0));
      }
    }
    mounts.push_back(
        json::Encode(json::Members{{"path", json::Quote(scratch_path)},
                                   {"project_relative", "true"},
                                   {"name", json::Quote("scratch")}}));
    const auto output_path = private_path + "/output/" + operation;
    std::filesystem::create_directories((root / output_path).parent_path());
    auto shell_args = args;
    auto command_operation = operation;
    command_operation[0] = operation[0] == '0' ? '1' : '0';
    shell_args["op_id"] = json::Quote(command_operation);
    shell_args["working_directory"] = json::Quote(work_path);
    shell_args["mounts"] = json::Encode(mounts);
    shell_args["output_prefix"] = json::Quote(output_path);
    shell_args.erase("base_rev");
    const auto shell_reply =
        ProjectCall(project, "project_shell", json::Encode(shell_args), stop);
    shell_result = json::Object(shell_reply);
    if (json::Text(shell_result, "reply") == "Failure") return shell_reply;
    auto output = json::Object(json::Get(shell_result, "value", "{}"));
    output["full_output_path"] = json::Quote((root / output_path).string());
    output["changed_files"] = "[]";
    shell_result["value"] = json::Encode(output);
    if (stop.stop_requested()) throw Cancelled();
    if (json::Get(output, "exit_code", "-1") != "0" ||
        json::Bool(json::Get(output, "cancelled")))
      return json::Encode(shell_result);
    // Read only the project portion, never walk mounted attached
    // content/scratch.
    std::set<std::string> seen;
    std::vector<std::string> changed, removed;
    // Structural files (documents, a new Card) are saved with the sources in
    // one project edit, so the whole change lands atomically or not at all.
    bool structural = false;
    for (const auto* area : {"definitions", "externals"}) {
      if (!std::filesystem::exists(work / area)) continue;
      const auto listing = fs::list_beneath(work, area);
      if (!listing.links.empty() || !listing.special.empty())
        throw Failure(
            FailureCode::invalid_path,
            "Shell sources cannot contain symbolic links or special files");
      for (const auto& rel : listing.files) {
        const auto path = std::string(area) + '/' + rel;
        seen.insert(path);
        crypto::Sha256 digest;
        fs::stream_beneath(work, path, UINT64_MAX, [&](std::string_view chunk) {
          check_cancelled();
          digest.update(chunk);
        });
        if (initial.contains(path) && initial.at(path) == digest.finish_hex())
          continue;
        structural |= !SourcePath(path, true) ||
                      !hashes.contains(CardRoot(path) + "/_card.json");
        changed.push_back(path);
      }
    }
    for (const auto& [path, hash] : initial)
      if (!seen.contains(path) && hashes.contains(path)) {
        structural |= !SourcePath(path, true);
        removed.push_back(path);
      }
    const auto project_json = json::Text(snapshot, "project_json");
    const bool project_changed =
        !boundary &&
        fs::read_file(work / "tsugumi.json").value_or(project_json) !=
            project_json;
    if (structural || project_changed) {
      H::ProjectEditsT edits;
      auto add = [&](auto value) {
        edits.edits.push_back(std::make_unique<H::ProjectEditT>());
        edits.edits.back()->value.Set(std::move(value));
      };
      auto put = [&](const std::string& path, const std::string& bytes,
                     const std::string& hash) {
        H::ProjectFilePutT file;
        file.file_path = path;
        file.bytes.assign(bytes.begin(), bytes.end());
        file.expected_hash = hash;
        file.expect_missing = hash.empty();
        add(std::move(file));
        summaries.push_back(json::Encode(
            json::Members{{"path", json::Quote(path)},
                          {"size_bytes", json::Quote(std::to_string(bytes.size()))}}));
      };
      for (const auto& path : changed) {
        check(path, true);
        const auto found = hashes.find(path);
        put(path, fs::read_file_or_throw(work / path),
            found == hashes.end() ? std::string() : found->second);
      }
      // The command saw the filtered view of tsugumi.json; the save checks
      // the document it was made from.
      if (project_changed)
        put("tsugumi.json", fs::read_file_or_throw(work / "tsugumi.json"),
            crypto::sha256_hex(inspected.files.at("tsugumi.json")));
      for (const auto& path : removed) {
        check(path, true);
        H::ProjectFileRemoveT file;
        file.file_path = path;
        file.expected_hash = hashes.at(path);
        add(std::move(file));
        summaries.push_back(json::Encode(json::Members{
            {"path", json::Quote(path)}, {"removed", "true"}}));
      }
      const auto saved = json::Object(EditProjectTool(
          project, {"", "project_edit", "{}"}, {}, operation, boundary, false,
          stop, &edits));
      if (json::Text(saved, "reply") == "Failure") return json::Encode(saved);
      auto output = json::Object(json::Get(shell_result, "value", "{}"));
      output["changed_files"] = json::Encode(summaries);
      output["save"] = json::Get(saved, "value", "{}");
      shell_result["value"] = json::Encode(output);
      return json::Encode(shell_result);
    }
    for (const auto& path : changed) stage(path, work_path + '/' + path);
    for (const auto& path : removed) {
      const auto& hash = initial.at(path);
      check(path, true);
      removals.push_back(json::Encode(json::Members{
          {"value_type", json::Quote("RemoveSource")},
          {"value",
           json::Encode(json::Members{{"path", json::Quote(path)},
                                      {"base_hash", json::Quote(hash)}})}}));
      summaries.push_back(
          json::Encode(json::Members{{"path", json::Quote(path)},
                                     {"size_bytes", "\"0\""},
                                     {"removed", "true"}}));
    }
  }
  if (transfers.empty() && removals.empty()) return json::Encode(shell_result);
  const bool scratch_copy =
      name == "project_copy" && json::Text(args, "source") == "scratch";
  json::Members save_args = {{"base_rev", revision},
          {"op_id", json::Quote(operation)},
          {"origin", json::Quote("agent")},
          {"changes", json::Encode(removals)},
          {"transfers", json::Encode(transfers)}};
  if (args.contains("approved_permissions"))
    save_args["approved_permissions"] = args.at("approved_permissions");
  if (!version) args = save_args;
  if (stop.stop_requested()) throw Cancelled();
  auto saved =
      json::Object(SaveProject(project, host::ReadSavePlan(save_args), stop));
  if (json::Text(saved, "reply") == "Failure") {
    if (scratch_copy) {
      auto failure = json::Object(json::Get(saved, "value", "{}"));
      auto diagnostic = json::Text(failure, "diagnostic");
      const auto prefix = scratch_path + '/';
      for (auto at = diagnostic.find(prefix); at != std::string::npos;
           at = diagnostic.find(prefix, at))
        diagnostic.erase(at, prefix.size());
      failure["diagnostic"] = json::Quote(diagnostic);
      saved["value"] = json::Encode(failure);
    }
    return json::Encode(saved);
  }
  const auto value = json::Object(json::Get(saved, "value", "{}"));
  const auto delta = json::Object(json::Get(value, "delta", "{}"));
  for (const auto& raw :
       json::Array(json::Get(delta, "sources_upsert", "[]"))) {
    const auto info = json::Object(raw);
    source_info[json::Text(info, "path")] = raw;
  }
  // The save returns only metadata. Unchanged files retain their inspected
  // metadata; changed files use the core's hash of the bytes it actually saved.
  for (const auto& raw : transfers) {
    const auto path = json::Text(json::Object(raw), "path");
    const auto info = json::Object(source_info.at(path));
    summaries.push_back(json::Encode(
        json::Members{{"path", json::Quote(path)},
                      {"size_bytes", json::Get(info, "size_bytes")},
                      {"hash", json::Get(info, "hash")}}));
  }
  if (name == "project_shell") {
    auto output = json::Object(json::Get(shell_result, "value", "{}"));
    output["changed_files"] = json::Encode(summaries);
    output["save"] = json::Get(saved, "value", "{}");
    shell_result["value"] = json::Encode(output);
    return json::Encode(shell_result);
  }
  auto result = json::Object(json::Get(saved, "value", "{}"));
  result["files"] = json::Encode(summaries);
  saved["value"] = json::Encode(result);
  return json::Encode(saved);
}
}  // namespace tsugumi::agent
