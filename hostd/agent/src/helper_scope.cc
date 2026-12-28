#include "agent/helper_scope.hh"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <stdexcept>
#include <vector>

#include "host/comments.hh"
#include "host/document_edits.hh"
#include "host/failure.hh"
#include "host/save.hh"
#include "tsugumi/document/document.hh"
#include "tsugumi/util/fs.hh"

namespace tsugumi::agent {
namespace {
auto Deny(const std::string& detail,
          const std::string& next = "Ask the parent to delegate the required "
                                    "Cards") -> void {
  throw host::Failure(FailureCode::permission_denied,
                      "Helper scope denied: " + detail + ". " + next + ".");
}
// Expansion puts hidden wires first. Ignore order and JSON spelling, but
// adding or removing a duplicate still changes the graph.
auto ChangedWires(const std::vector<std::string>& before,
                  const std::vector<std::string>& after)
    -> std::vector<std::string> {
  if (before == after) return {};
  std::map<std::string, std::ptrdiff_t> counts;
  for (const auto& wire : before) --counts[host::CanonicalDocument(wire)];
  for (const auto& wire : after) ++counts[host::CanonicalDocument(wire)];
  std::vector<std::string> changes;
  for (const auto& [wire, count] : counts)
    if (count) changes.push_back(wire);
  return changes;
}

auto Difference(const std::string& a, const std::string& b,
                const std::string& path = "") -> std::string {
  if (a == b) return "";
  if (a.starts_with('{') && b.starts_with('{')) {
    const auto left = json::Object(a), right = json::Object(b);
    auto other = right.begin();
    for (const auto& [key, value] : left) {
      if (other == right.end() || key < other->first) return path + "/" + key;
      if (key > other->first) return path + "/" + other->first;
      if (const auto diff = Difference(value, other->second, path + "/" + key);
          !diff.empty())
        return diff;
      ++other;
    }
    return other == right.end() ? "" : path + "/" + other->first;
  }
  if (a.starts_with('[') && b.starts_with('[')) {
    const auto left = json::Array(a);
    const auto right = json::Array(b);
    if (path == "/canvas/connections")
      return ChangedWires(left, right).empty() ? "" : path;
    for (size_t i = 0; i < std::min(left.size(), right.size()); ++i)
      if (const auto diff =
              Difference(left[i], right[i], path + "/" + std::to_string(i));
          !diff.empty())
        return diff;
    if (left.size() == right.size()) return "";
  } else if (host::DocumentsEqual(a, b)) {
    return "";
  }
  return path.empty() ? "/" : path;
}
auto Card(std::string_view raw) -> std::string {
  const auto value = json::Object(raw);
  std::string path;
  for (const auto& part : json::Array(json::Get(value, "segments", "[]"))) {
    if (!path.empty()) path += '/';
    path += json::String(part);
  }
  return path;
}
auto IsSubgraph(const std::string& card) -> bool {
  return !card.empty() && json::Text(json::Object(card), "type") == "subgraph";
}
auto LocalId(const std::string& card) -> std::string {
  const auto slash = card.rfind('/');
  return slash == std::string::npos ? card : card.substr(slash + 1);
}
// Index only the edges needed for a backwards traversal. A binding maps an
// inner input to a public name, or a public output to an inner endpoint.
struct Wiring {
  struct Wire {
    std::string input, source, output;
  };
  struct Input {
    std::string port, name;
  };
  struct Output {
    std::string card, port;
  };
  std::map<std::string, std::vector<Wire>> incoming;
  std::map<std::string, std::vector<Input>> inputs;
  std::map<std::string, std::vector<Output>> outputs;

  explicit Wiring(const std::string& text) {
    if (text.empty()) return;
    const auto project = json::Object(text);
    const auto canvas = json::Object(json::Get(project, "canvas", "{}"));
    for (const auto& raw :
         json::Array(json::Get(canvas, "connections", "[]"))) {
      const auto wire = json::Object(raw);
      const auto to = json::Object(json::Get(wire, "to", "{}"));
      const auto from = json::Object(json::Get(wire, "from", "{}"));
      incoming[json::Text(to, "card")].push_back({json::Text(to, "port"),
                                                  json::Text(from, "card"),
                                                  json::Text(from, "port")});
    }
    if (!project.contains("boundary")) return;
    const auto boundary = json::Object(project.at("boundary"));
    for (const auto& raw : json::Array(json::Get(boundary, "inputs", "[]"))) {
      const auto bound = json::Object(raw);
      inputs[json::Text(bound, "card")].push_back(
          {json::Text(bound, "port"), json::Text(bound, "name")});
    }
    for (const auto& raw : json::Array(json::Get(boundary, "outputs", "[]"))) {
      const auto bound = json::Object(raw);
      outputs[json::Text(bound, "name")].push_back(
          {json::Text(bound, "card"), json::Text(bound, "port")});
    }
  }
};
auto ValidCard(const std::string& card) -> bool {
  if (!fs::valid_relative_path(card)) return false;
  size_t begin = 0;
  do {
    const auto end = card.find('/', begin);
    const auto part = card.substr(begin, end - begin);
    if (!valid_name(part)) return false;
    if (end == std::string::npos) return true;
    begin = end + 1;
  } while (true);
}
using Task = Tsugumi::Agent::HelperTaskT;
using Cards = Tsugumi::Agent::HelperCardsT;

auto Set(const std::unique_ptr<Cards>& cards, const std::string& field)
    -> std::set<std::string> {
  if (!cards) return {};
  for (const auto& card : cards->cards)
    if (!ValidCard(card))
      throw std::runtime_error("Invalid helper Card path in " + field);
  return {cards->cards.begin(), cards->cards.end()};
}
}  // namespace

auto ReadHelperTask(const json::Members& args) -> Task {
  Task task;
  task.name = json::Text(args, "name");
  task.instruction = json::Text(args, "instruction");
  task.skill_path = json::Text(args, "skill_path");
  auto cards = [&](const char* key) -> std::unique_ptr<Cards> {
    if (!args.contains(key)) return nullptr;
    auto result = std::make_unique<Cards>();
    for (const auto& raw : json::Array(args.at(key)))
      result->cards.push_back(json::String(raw));
    return result;
  };
  auto capability = [&](const char* key) -> std::optional<uint64_t> {
    if (!args.contains(key)) return std::nullopt;
    const auto& raw = args.at(key);
    const auto value = json::UInt(raw);
    if (std::to_string(value) != raw)
      throw std::runtime_error(
          "Helper capability must be a nonnegative integer");
    return value;
  };
  task.read_cards = cards("read_cards");
  task.write_cards = cards("write_cards");
  task.run_cards = cards("run_cards");
  task.depth = capability("depth");
  task.count = capability("count");
  return task;
}

HelperScope::HelperScope(const Task& task, bool direct,
                         std::string scratch_identity)
    : depth_(task.depth.value_or(0)),
      count_(task.count.value_or(0)),
      scoped_(task.read_cards && task.write_cards && task.run_cards),
      reads_(Set(task.read_cards, "read_cards")),
      writes_(Set(task.write_cards, "write_cards")),
      runs_(Set(task.run_cards, "run_cards")),
      direct_(direct),
      scratch_identity_(std::move(scratch_identity)) {}

auto HelperScope::Validate(const Task& task, bool allow_unscoped) -> void {
  const HelperScope scope(task);
  if ((task.read_cards || task.write_cards || task.run_cards) &&
      !scope.scoped())
    throw std::runtime_error(
        "Supply read_cards, write_cards and run_cards (empty arrays are "
        "allowed)");
  if (!scope.scoped() && !allow_unscoped)
    throw std::runtime_error(
        "Unscoped helpers are disabled; supply read_cards, write_cards and "
        "run_cards");
}
auto HelperScope::CheckChild(const Task& task) const -> void {
  const HelperScope child(task);
  if (!depth_ || child.depth_ >= depth_)
    Deny("child depth exceeds the parent's capability");
  if (!scoped_) return;
  if (!child.scoped_ ||
      !std::includes(reads_.begin(), reads_.end(), child.reads_.begin(),
                     child.reads_.end()) ||
      !std::includes(writes_.begin(), writes_.end(), child.writes_.begin(),
                     child.writes_.end()) ||
      !std::includes(runs_.begin(), runs_.end(), child.runs_.begin(),
                     child.runs_.end()))
    Deny("child Card sets exceed the parent's sets");
}
auto HelperScope::Require(const std::string& card, bool writing) const -> void {
  if (!(writing ? writes_ : reads_).contains(card))
    Deny(std::string(writing ? "write of " : "read of ") +
         (card.empty() ? "the whole project" : card));
}
auto HelperScope::Ran(const std::string& run_id, const std::string& card)
    -> void {
  if (!run_id.empty()) runs_started_[run_id] = card;
}
auto HelperScope::RequireRun(const std::string& card) const -> void {
  if (!runs_.contains(card))
    Deny("run of " + (card.empty() ? "the whole project" : card));
}
auto HelperScope::ProjectPath(const std::string& card, const Reader& read) const
    -> std::string {
  if (const auto found = created_.find(card); found != created_.end())
    return found->second;
  std::string prefix;
  size_t begin = 0;
  for (;;) {
    const auto end = card.find('/', begin);
    if (end == std::string::npos) return prefix;
    const auto id = card.substr(begin, end - begin);
    if (!IsSubgraph(read(prefix + "definitions/" + id + "/_card.json")))
      Deny("unresolved nested Card " + card);
    prefix += "externals/" + id + '/';
    begin = end + 1;
  }
}
auto HelperScope::Root(const std::string& card, const Reader& read) const
    -> std::string {
  return ProjectPath(card, read) + "definitions/" + LocalId(card);
}
auto HelperScope::Reading(const Reader& read) const -> HelperScope {
  auto scope = *this;
  if (!scoped_ || widened_) return scope;
  scope.widened_ = true;
  // Follow wires backwards from every assigned Card: within a project
  // document, out of a nested project through its boundary inputs and into a
  // container through its boundary outputs. Downstream Cards stay out.
  std::vector<std::string> pending;
  std::set<std::string> seen;
  // Each call is tied to the reader's revision. Never reuse authorization
  // decisions (or wires) after an edit.
  std::map<std::string, Wiring> projects;
  const auto wiring = [&](const std::string& base) -> const Wiring& {
    if (const auto it = projects.find(base); it != projects.end())
      return it->second;
    return projects.try_emplace(base, read(base + "tsugumi.json"))
        .first->second;
  };
  const auto enqueue = [&](const std::string& card) {
    if (seen.insert(card).second) pending.push_back(card);
  };
  const auto output = [&](const auto& self, const std::string& base,
                          const std::string& logical, const std::string& id,
                          const std::string& port, int depth) -> void {
    const auto card = logical + id;
    if (!ValidCard(card) || depth > 64) return;
    if (IsSubgraph(read(base + "definitions/" + id + "/_card.json"))) {
      const auto nested = base + "externals/" + id + '/';
      const auto& outputs = wiring(nested).outputs;
      if (const auto it = outputs.find(port); it != outputs.end())
        for (const auto& bound : it->second)
          self(self, nested, card + '/', bound.card, bound.port, depth + 1);
      return;
    }
    scope.reads_.insert(card);
    enqueue(card);
  };
  const auto inputs = [&](const auto& self, const std::string& card,
                          const std::string* port, int depth) -> void {
    if (depth > 64) return;
    std::string base;
    try {
      base = ProjectPath(card, read);
    } catch (const std::exception&) {
      return;
    }
    const auto slash = card.rfind('/');
    const auto id = LocalId(card);
    const auto prefix =
        slash == std::string::npos ? "" : card.substr(0, slash + 1);
    const auto& project = wiring(base);
    if (const auto it = project.incoming.find(id); it != project.incoming.end())
      for (const auto& wire : it->second)
        if (!port || wire.input == *port)
          output(output, base, prefix, wire.source, wire.output, depth);
    if (slash == std::string::npos) return;
    if (const auto it = project.inputs.find(id); it != project.inputs.end())
      for (const auto& bound : it->second)
        if (!port || bound.port == *port)
          self(self, card.substr(0, slash), &bound.name, depth + 1);
  };
  for (const auto* cards : {&reads_, &writes_, &runs_})
    for (const auto& card : *cards) enqueue(card);
  while (!pending.empty()) {
    const auto card = std::move(pending.back());
    pending.pop_back();
    inputs(inputs, card, nullptr, 0);
  }
  return scope;
}
auto HelperScope::CheckFile(const std::string& path, bool writing,
                            const Reader& read) const -> void {
  if (!scoped_) return;
  if (!writing && !widened_) return Reading(read).CheckFile(path, false, read);
  const auto folders = [&] {
    std::string list;
    for (const auto& card : writing ? writes_ : reads_) {
      try {
        list += (list.empty() ? "" : ", ") + Root(card, read) + '/';
      } catch (const std::exception&) {
      }
    }
    return list.empty() ? std::string("none") : list;
  };
  if (!fs::valid_relative_path(path))
    Deny("file path \"" + path +
             "\" is not a relative project path (no leading or trailing "
             "slash, no . or .. segments)",
         std::string("Use a path inside the ") +
             (writing ? "writable" : "readable") +
             " Card folders: " + folders());
  if (!writing && (path == "tsugumi.json" || path.ends_with("/tsugumi.json"))) {
    (void)ProjectPrefix(path, read);
    return;
  }
  for (const auto& card : writing ? writes_ : reads_) {
    std::string root;
    try {
      root = Root(card, read);
    } catch (const std::exception&) {
      continue;
    }
    if (path == root || path.starts_with(root + '/')) {
      if (writing && path == root + "/_card.json" && IsSubgraph(read(path)))
        Deny("replacing a container definition");
      return;
    }
  }
  Deny(std::string(writing ? "write of file " : "read of file ") + path +
           " outside the " + (writing ? "writable" : "readable") +
           " Card folders (" + folders() + ")",
       "Use a path inside those folders, or ask the parent to delegate the "
       "required Cards");
}
auto HelperScope::Created(const std::string& id,
                          const std::string& project_path, const Reader& read)
    -> void {
  if (!scoped_ || !ValidCard(id) || id.contains('/')) return;
  std::string parent;
  if (!project_path.empty()) {
    for (const auto& card : writes_) {
      const auto base = ProjectPath(card, read);
      if (base == project_path) {
        const auto slash = card.rfind('/');
        if (slash != std::string::npos) {
          parent = card.substr(0, slash + 1);
          break;
        }
      }
      const auto container = LocalId(card);
      if (base + "externals/" + container + '/' == project_path &&
          IsSubgraph(read(base + "definitions/" + container + "/_card.json"))) {
        parent = card + '/';
        break;
      }
    }
    if (parent.empty()) Deny("creating in an unassigned nested project");
  }
  const auto card = parent + id;
  reads_.insert(card);
  writes_.insert(card);
  runs_.insert(card);
  created_[card] = project_path;
}
auto HelperScope::ProjectPrefix(const std::string& path, const Reader& read,
                                bool writing) const -> std::string {
  if (!writing && scoped_ && !widened_)
    return Reading(read).ProjectPrefix(path, read);
  if (path == "tsugumi.json") return "";
  for (const auto& card : writing ? writes_ : reads_) {
    if (ProjectPath(card, read) + "tsugumi.json" == path) {
      const auto slash = card.rfind('/');
      return slash == std::string::npos ? "" : card.substr(0, slash + 1);
    }
  }
  Deny(writing ? "graph outside assigned Cards"
               : "project document outside readable Cards");
  return "";
}
auto HelperScope::FailureResult(const std::string& result,
                                const Reader& read) const -> std::string {
  if (!scoped_) return result;
  if (!widened_) return Reading(read).FailureResult(result, read);
  std::map<std::string, std::set<std::string>> documents{{"tsugumi.json", {}}};
  for (const auto& card : reads_)
    documents[ProjectPath(card, read) + "tsugumi.json"].insert(LocalId(card));
  std::set<std::string> hidden;
  for (const auto& [path, visible] : documents) {
    const auto text = read(path);
    if (text.empty()) continue;
    const auto canvas =
        json::Object(json::Get(json::Object(text), "canvas", "{}"));
    for (const auto& raw : json::Array(json::Get(canvas, "cards", "[]"))) {
      const auto id = json::Text(json::Object(raw), "id");
      if (!id.empty() && !visible.contains(id)) hidden.insert(id);
    }
  }
  const auto visible_pointer = [&](const std::string& pointer) {
    constexpr std::string_view document = "tsugumi.json";
    constexpr std::string_view cards = "/canvas/cards/";
    const auto at = pointer.find(document);
    if (at == std::string::npos) return false;
    const auto end = at + document.size();
    const auto it = documents.find(pointer.substr(0, end));
    if (it == documents.end() || it->second.empty()) return false;
    auto field = std::string_view(pointer).substr(end);
    if (field == "/canvas/connections") return true;
    if (!field.starts_with(cards)) return false;
    field.remove_prefix(cards.size());
    return it->second.contains(std::string(field.substr(0, field.find('/'))));
  };
  const auto redact = [&](const std::string& message) {
    std::string filtered;
    const auto word = [](unsigned char c) {
      return std::isalnum(c) || c >= 128 || c == '_' || c == '-' || c == '.' ||
             c == '/' || c == '~';
    };
    for (size_t i = 0; i < message.size();) {
      if (!word(message[i])) {
        filtered += message[i++];
        continue;
      }
      const auto start = i++;
      while (i < message.size() && word(message[i])) ++i;
      auto token = message.substr(start, i - start);
      // Scope-name redaction: hide whole Card/path tokens outside read_cards,
      // including JSON-pointer paths. Retain the rest of the diagnostic so a
      // helper can fix its own call without asking the parent for the failure.
      auto decoded = token;
      for (size_t at = 0; (at = decoded.find("~1", at)) != std::string::npos;)
        decoded.replace(at, 2, "/");
      if (decoded.starts_with('/')) decoded.erase(0, 1);
      bool visible_card = reads_.contains(decoded);
      for (const auto& card : reads_)
        visible_card = visible_card || decoded.starts_with(card + '.');
      bool secret = false;
      if (!visible_card)
        for (const auto& id : hidden)
          secret = secret || token == id || token.starts_with(id + '.') ||
                   token.starts_with(id + '/') || decoded == id;
      const auto dot = decoded.find('.');
      const bool filename =
          dot != std::string::npos && dot > 0 && dot + 1 < decoded.size() &&
          std::isalpha(static_cast<unsigned char>(decoded[dot + 1])) &&
          decoded != "from.port" && decoded != "to.port" &&
          decoded != "_card.json" && decoded != "README.md" &&
          decoded != "_comments.json" &&
          decoded != "_outputs.fbs" && decoded != "tsugumi.json";
      const bool path = decoded.contains('/') || filename;
      if (path && !visible_pointer(decoded) && !reads_.contains(decoded)) {
        try {
          CheckFile(decoded, false, read);
        } catch (const std::exception&) {
          secret = true;
        }
      }
      filtered += secret ? "[redacted]" : token;
    }
    return filtered;
  };
  const auto envelope = json::Object(result);
  auto value = json::Object(json::Get(envelope, "value", "{}"));
  const bool probe = json::Text(envelope, "reply") == "ProbeResult";
  const auto failure = probe ? json::Object(value.at("failure")) : value;
  json::Members safe;
  for (const auto* key : {"kind", "current_rev", "retry_after_ms"})
    if (failure.contains(key)) safe[key] = failure.at(key);
  for (const auto* key : {"message", "diagnostic"})
    if (failure.contains(key))
      safe[key] = json::Quote(redact(json::Text(failure, key)));
  std::vector<std::string> args;
  for (const auto& raw : json::Array(json::Get(failure, "args", "[]"))) {
    auto arg = json::Object(raw);
    if (arg.contains("value"))
      arg["value"] = json::Quote(redact(json::Text(arg, "value")));
    args.push_back(json::Encode(arg));
  }
  if (failure.contains("args")) safe["args"] = json::Encode(args);
  if (probe) {
    value["failure"] = json::Encode(safe);
    return json::Encode(json::Members{{"reply", json::Quote("ProbeResult")},
                                      {"value", json::Encode(value)}});
  }
  return json::Encode(json::Members{{"reply", json::Quote("Failure")},
                                    {"value", json::Encode(safe)}});
}

auto HelperScope::CheckBindings(const Reader& before, const Reader& now) const
    -> void {
  auto resolved = *this;
  resolved.created_.clear();
  for (const auto& card : writes_)
    if (resolved.Root(card, before) != resolved.Root(card, now))
      Deny("changed container binding for " + card);
}

auto HelperScope::Graph(const std::string& text,
                        const std::string& prefix) const -> std::string {
  return json::Encode(VisibleGraph(json::Object(text), prefix, false));
}

auto HelperScope::VisibleGraph(const json::Members& project,
                               const std::string& prefix, bool editing) const
    -> json::Members {
  json::Members visible;
  for (const auto* key : {"name", "nixPath"})
    if (project.contains(key)) visible[key] = project.at(key);
  const auto canvas = json::Object(json::Get(project, "canvas", "{}"));
  visible["canvas"] = json::Encode(
      json::Members{{"cards", json::Get(canvas, "cards", "[]")},
                    {"connections", json::Get(canvas, "connections", "[]")}});
  if (project.contains("boundary")) {
    const auto boundary = json::Object(project.at("boundary"));
    visible["boundary"] = json::Encode(
        json::Members{{"inputs", json::Get(boundary, "inputs", "[]")},
                      {"outputs", json::Get(boundary, "outputs", "[]")}});
  }
  return host::FilterProjectGraph(std::move(visible), [&](const auto& id) {
    const auto card = prefix + id;
    return reads_.contains(card) || (editing && writes_.contains(card));
  });
}

auto HelperScope::ExpandGraph(const std::string& path,
                              const std::string& logical, json::Members after,
                              const Reader& read) const -> std::string {
  auto full = json::Object(read(path));
  auto before = VisibleGraph(full, logical, true);
  const auto bg = json::Object(json::Get(before, "canvas", "{}"));
  const auto ag = json::Object(json::Get(after, "canvas", "{}"));
  const auto records = [](const json::Members& graph, const char* field,
                          const char* key) {
    json::Members result;
    for (auto& raw : json::Array(json::Get(graph, field, "[]"))) {
      const auto id = json::Text(json::Object(raw), key);
      if (!result.emplace(id, std::move(raw)).second)
        Deny(std::string_view(key) == "id" ? "duplicate Card " + id
                                           : "duplicate boundary port");
    }
    return result;
  };
  if (before.contains("boundary") || after.contains("boundary")) {
    const auto bb = json::Object(json::Get(before, "boundary", "{}"));
    const auto ab = json::Object(json::Get(after, "boundary", "{}"));
    auto boundary = json::Object(json::Get(full, "boundary", "{}"));
    for (const auto* side : {"inputs", "outputs"}) {
      const auto bp = records(bb, side, "name"), ap = records(ab, side, "name");
      if (bp.size() != ap.size()) Deny("changing boundary port names");
      for (const auto& [name, _] : ap)
        if (!bp.contains(name)) Deny("adding a boundary port");
      auto ports = json::Array(json::Get(boundary, side, "[]"));
      for (auto& raw : ports) {
        const auto name = json::Text(json::Object(raw), "name");
        if (!ap.contains(name)) continue;
        const auto& next = ap.at(name);
        if (!host::DocumentsEqual(bp.at(name), next)) {
          Require(logical + json::Text(json::Object(bp.at(name)), "card"),
                  true);
          Require(logical + json::Text(json::Object(next), "card"), true);
          raw = next;
        }
      }
      if (boundary.contains(side)) boundary[side] = json::Encode(ports);
    }
    if (bb.size() != ab.size()) Deny("changing boundary fields");
    full["boundary"] = json::Encode(boundary);
    before.erase("boundary");
    after.erase("boundary");
  }
  before.erase("canvas");
  after.erase("canvas");
  if (const auto field = Difference(json::Encode(before), json::Encode(after));
      !field.empty())
    Deny("project field " + path + field);
  for (const auto& [field, _] : ag)
    if (field != "cards" && field != "connections")
      Deny("project field " + path + "/canvas/" + field);
  const auto bc = records(bg, "cards", "id"), ac = records(ag, "cards", "id");
  for (const auto& [id, c] : ac) {
    if (!bc.contains(id)) {
      if (!created_.contains(logical + id))
        Deny("adding an unreserved Card " + logical + id);
      if (json::Object(c) != json::Members{{"id", json::Quote(id)}})
        Deny("new Card fields");
    } else if (bc.at(id) != c && !writes_.contains(logical + id) &&
               !host::DocumentsEqual(bc.at(id), c)) {
      Deny("project field " + path + "/canvas/cards/" + id +
           Difference(bc.at(id), c));
    }
  }
  for (const auto& [id, _] : bc)
    if (!ac.contains(id) && !writes_.contains(logical + id))
      Deny("project field " + path + "/canvas/cards/" + id);
  const auto bw = json::Array(json::Get(bg, "connections", "[]"));
  const auto aw = json::Array(json::Get(ag, "connections", "[]"));
  for (const auto& wire : ChangedWires(bw, aw)) {
    const auto w = json::Object(wire);
    bool writable = false;
    for (const auto* side : {"from", "to"}) {
      const auto id =
          logical + json::Text(json::Object(json::Get(w, side, "{}")), "card");
      if (!reads_.contains(id) && !writes_.contains(id))
        Deny("project field " + path + "/canvas/connections/" + side +
             "/card (" + id + ")");
      writable = writable || writes_.contains(id);
    }
    if (!writable)
      Deny("project field " + path +
           "/canvas/connections (wire between read-only Cards)");
  }
  auto graph = json::Object(json::Get(full, "canvas", "{}"));
  std::vector<std::string> cards, wires;
  for (const auto& c : json::Array(json::Get(graph, "cards", "[]"))) {
    const auto id = json::Text(json::Object(c), "id");
    if (!bc.contains(id))
      cards.push_back(c);
    else if (ac.contains(id))
      cards.push_back(ac.at(id));
  }
  for (const auto& [id, c] : ac)
    if (!bc.contains(id)) cards.push_back(c);
  // The projection keeps the original bytes of each visible wire.
  const std::set<std::string_view> shown(bw.begin(), bw.end());
  for (auto& w : json::Array(json::Get(graph, "connections", "[]")))
    if (!shown.contains(w)) wires.push_back(std::move(w));
  wires.insert(wires.end(), aw.begin(), aw.end());
  graph["cards"] = json::Encode(cards);
  graph["connections"] = json::Encode(wires);
  full["canvas"] = json::Encode(graph);
  return json::Encode(full);
}

auto HelperScope::ExpandSave(host::SavePlan plan, const Reader& read) const
    -> host::SavePlan {
  if (!scoped_) return plan;
  if (!widened_) return Reading(read).ExpandSave(std::move(plan), read);
  for (auto& change : plan.changes) {
    auto& value = change->value;
    if (auto* project = value.AsSetProject()) {
      project->json =
          ExpandGraph("tsugumi.json", "", json::Object(project->json), read);
    } else if (auto* put = value.AsPutSource();
               put && put->path.ends_with("/tsugumi.json")) {
      const auto prefix = ProjectPrefix(put->path, read, true);
      const std::string text(put->bytes.begin(), put->bytes.end());
      const auto full =
          ExpandGraph(put->path, prefix, json::Object(text), read);
      put->bytes.assign(full.begin(), full.end());
    } else {
      CheckSourceChange(value, read);
    }
  }
  return plan;
}

auto HelperScope::CheckCurrentSave(const host::SavePlan& plan,
                                   const Reader& read) const -> void {
  if (!scoped_) return;
  if (!widened_) return Reading(read).CheckCurrentSave(plan, read);
  // Only graphs need a round trip through the helper's projection. Check
  // each complete document independently and leave all source bytes in place.
  const auto check = [&](const std::string& path, const std::string& text) {
    const auto prefix = ProjectPrefix(path, read, true);
    auto visible = VisibleGraph(json::Object(text), prefix, true);
    const auto expanded = ExpandGraph(path, prefix, std::move(visible), read);
    if (const auto field = Difference(text, expanded); !field.empty())
      Deny("project field " + path + field + " is outside the assigned Cards");
  };
  for (const auto& change : plan.changes) {
    const auto& value = change->value;
    const auto* put = value.AsPutSource();
    if (value.AsSetLayout() ||
        (put && (Document::is_note_file(put->path) ||
                 (put->path.ends_with("/layout.bin") &&
                  Document::is_external_document_file(put->path)))))
      continue;
    if (const auto* project = value.AsSetProject())
      check("tsugumi.json", project->json);
    else if (put && put->path.ends_with("/tsugumi.json"))
      check(put->path, std::string(put->bytes.begin(), put->bytes.end()));
    else
      CheckSourceChange(value, read);
  }
}

auto HelperScope::CheckSourceChange(const Tsugumi::HostSave::SaveValueUnion& v,
                                    const Reader& read) const -> void {
  if (v.AsPutDefinition() || v.AsRemoveDefinition()) {
    const auto def = v.AsPutDefinition();
    const auto& id = def ? def->id : v.AsRemoveDefinition()->id;
    Require(id, true);
    if (IsSubgraph(read(Root(id, read) + "/_card.json")))
      Deny("replacing a container definition");
    if (def && IsSubgraph(def->card_json)) Deny("changing a container link");
  } else if (v.AsPutSource() || v.AsPatchSource() || v.AsRemoveSource()) {
    const auto put = v.AsPutSource();
    const auto patch = v.AsPatchSource();
    const auto& path = put     ? put->path
                       : patch ? patch->path
                               : v.AsRemoveSource()->path;
    CheckFile(path, true, read);
    if ((put || patch) && path.ends_with("/_card.json") &&
        comments::is_comments(path.substr(0, path.size() - 10) +
                              "_comments.json")) {
      const host::SourcePatches patches;
      const auto card = put ? std::string(put->bytes.begin(), put->bytes.end())
                            : patches.Project(read(path), *patch);
      if (IsSubgraph(card)) Deny("changing a container link");
    }
  } else
    Deny("project-wide save (the parent handles canvas and layout changes)");
}

auto HelperScope::Check(const std::string& tool, const json::Members& args,
                        const Reader& read) const -> void {
  if (!scoped_) return;
  if (!widened_) return Reading(read).Check(tool, args, read);
  if (tool == "project_copy" || tool == "project_shell" ||
      tool == "attached_folder_read")
    return;  // Tools::FileOperation checks each materialized
             // source/destination.
  if (tool == "project_inspect" || tool == "output_types" ||
      tool == "project_file_format")
    return;
  if (tool == "input_types") {
    Require(Card(json::Get(args, "card", "{}")), false);
    return;
  }
  if (tool == "card_id") {
    const auto project_path = json::Text(args, "project_path");
    if (project_path.empty()) return;
    // Validate the parent without reserving or granting a real identifier.
    auto copy = *this;
    copy.Created("scope-probe", project_path, read);
    return;
  }
  if (tool == "project_file_read" || tool == "project_file_stat" ||
      tool == "project_file_list") {
    CheckFile(json::Text(args, "path"), false, read);
    return;
  }
  if (tool == "project_save") {
    (void)ExpandSave(host::ReadSavePlan(args), read);
    return;
  }
  if (tool == "project_validate") {
    if (args.contains("changes")) Deny("project-wide proposed changes");
    const auto targets = json::Array(json::Get(args, "targets", "[]"));
    if (targets.empty()) Deny("project-wide validation");
    for (const auto& target : targets) Require(Card(target), false);
    return;
  }
  if (tool == "run_cancel" || tool == "run_status") {
    const auto found = runs_started_.find(json::Text(args, "run_id"));
    if (found == runs_started_.end()) Deny("unowned run");
    RequireRun(found->second);
    return;
  }
  if (tool == "probe") {
    const auto path = Card(json::Get(args, "card", "{}"));
    Require(path, false);
    RequireRun(path);
    return;
  }
  if (tool == "run" ||
      (tool == "evaluate_nix" && json::Bool(json::Get(args, "build")))) {
    RequireRun(Card(json::Get(args, "card", "{}")));
    return;
  }
  if (tool == "evaluate_nix" || tool == "card_dependencies" ||
      tool == "run_plan" || tool == "run_history" ||
      tool == "run_invocations" || tool == "run_record" ||
      tool == "run_value_read" || tool == "artifact_list" ||
      tool == "log_range") {
    Require(Card(json::Get(args, "card", "{}")), false);
    return;
  }
  // Tools addressing a project, run, operation or artifact without a Card
  // cannot establish this boundary. Keep the existing catalog and approvals;
  // refuse only this scoped invocation, including future unclassified tools.
  Deny("tool " + tool + " has no enforceable Card boundary");
}
auto HelperScope::Completed(const std::string& tool, const json::Members& args,
                            const std::string& result, const Reader& read)
    -> void {
  if (tool != "card_id" && tool != "run") return;
  const auto reply = json::Object(result);
  const auto value = json::Object(json::Get(reply, "value", "{}"));
  if (tool == "card_id" && json::Text(reply, "reply") == "CardIdResult")
    Created(json::Text(value, "id"), json::Text(args, "project_path"), read);
  if (tool == "run" && json::Text(reply, "reply") == "RunAccepted")
    Ran(json::Text(json::Object(json::Get(value, "run", "{}")), "run_id"),
        Card(json::Get(args, "card", "{}")));
}
auto HelperScope::Restore(const std::string& receipt, const Reader& read)
    -> void {
  const auto saved = json::Object(receipt);
  if (saved.contains("helper_project_path"))
    Completed("card_id", {{"project_path", saved.at("helper_project_path")}},
              receipt, read);
  if (saved.contains("helper_run_card"))
    Completed("run", {{"card", saved.at("helper_run_card")}}, receipt, read);
}
auto HelperScope::CheckResult(const std::string& result,
                              const Reader& read) const -> void {
  if (!scoped_) return;
  if (!widened_) return Reading(read).CheckResult(result, read);
  if (result.empty()) return;
  if (result.front() == '[') {
    for (const auto& item : json::Array(result)) CheckResult(item, read);
  } else if (result.front() == '{') {
    for (const auto& [key, value] : json::Object(result)) {
      if ((key == "card" || key == "target") && value.starts_with('{'))
        Require(Card(value), false);
      if (key == "path") {
        const auto path = json::String(value);
        if (path.starts_with("definitions/") || path.starts_with("externals/"))
          CheckFile(path, false, read);
      }
      CheckResult(value, read);
    }
  }
}
auto HelperScope::CheckPlan(const std::string& result, bool executing) const
    -> void {
  if (!scoped_) return;
  const auto envelope = json::Object(result);
  if (json::Text(envelope, "reply") != "RunPlanResult")
    Deny("run plan unavailable");
  const auto value = json::Object(json::Get(envelope, "value", "{}"));
  for (const auto* field : {"targets", "starts", "build_candidates"})
    for (const auto& raw : json::Array(json::Get(value, field, "[]"))) {
      if (executing)
        RequireRun(Card(raw));
      else
        Require(Card(raw), false);
    }
}
auto HelperScope::SaveResult(const std::string& result,
                             const Reader& read) const -> std::string {
  if (scoped_ && !widened_) return Reading(read).SaveResult(result, read);
  auto envelope = json::Object(result);
  if (json::Text(envelope, "reply") != "SaveResult") return result;
  auto value = json::Object(json::Get(envelope, "value", "{}"));
  if (value.contains("delta") && value.at("delta") != "null") {
    auto delta = json::Object(value.at("delta"));
    auto snapshot = delta;
    snapshot["definitions"] = json::Get(delta, "definitions_upsert", "[]");
    snapshot["sources"] = json::Get(delta, "sources_upsert", "[]");
    const auto filtered = json::Object(json::Get(
        json::Object(Inspect(json::Encode(json::Members{
                                 {"reply", json::Quote("ProjectSnapshot")},
                                 {"value", json::Encode(snapshot)}}),
                             read)),
        "value"));
    delta["definitions_upsert"] = json::Get(filtered, "definitions", "[]");
    delta["sources_upsert"] = json::Get(filtered, "sources", "[]");
    delta["resolution"] = json::Get(filtered, "resolution", "[]");
    delta["diagnostics"] = "[]";
    if (delta.contains("project_json"))
      delta["project_json"] = filtered.at("project_json");
    delta.erase("layout");
    for (const auto* field : {"definitions_removed", "sources_removed"}) {
      std::vector<std::string> kept;
      for (const auto& raw : json::Array(json::Get(delta, field, "[]"))) {
        const auto id = json::String(raw);
        try {
          if (std::string_view(field) == "sources_removed")
            CheckFile(id, false, read);
          else
            Require(id, false);
          kept.push_back(raw);
        } catch (const std::exception&) {
        }
      }
      delta[field] = json::Encode(kept);
    }
    value["delta"] = json::Encode(delta);
  }
  if (value.contains("comments")) {
    std::vector<std::string> kept;
    for (const auto& raw : json::Array(value.at("comments")))
      if (reads_.contains(json::Text(json::Object(raw), "card")))
        kept.push_back(raw);
    value["comments"] = json::Encode(kept);
  }
  envelope["value"] = json::Encode(value);
  return json::Encode(envelope);
}

auto HelperScope::Inspect(const std::string& result, const Reader& read) const
    -> std::string {
  if (!scoped_) return result;
  if (!widened_) return Reading(read).Inspect(result, read);
  auto envelope = json::Object(result);
  if (json::Text(envelope, "reply") != "ProjectSnapshot") return result;
  const auto snapshot = json::Object(json::Get(envelope, "value", "{}"));
  json::Members filtered;
  for (const auto* key :
       {"project_id", "rev", "execution_rev", "execution_services"})
    if (snapshot.contains(key)) filtered[key] = snapshot.at(key);
  // A scoped inspection reveals neither other Cards, their diagnostics,
  // layout, run state nor references embedded in the project document.
  std::vector<std::string> definitions, sources, resolution;
  for (const auto& raw : json::Array(json::Get(snapshot, "definitions", "[]")))
    if (reads_.contains(json::Text(json::Object(raw), "id")))
      definitions.push_back(raw);
  for (const auto& raw : json::Array(json::Get(snapshot, "sources", "[]"))) {
    try {
      CheckFile(json::Text(json::Object(raw), "path"), false, read);
      sources.push_back(raw);
    } catch (const std::exception&) {
    }
  }
  for (const auto& raw : json::Array(json::Get(snapshot, "resolution", "[]"))) {
    auto value = json::Object(raw);
    if (!reads_.contains(Card(json::Get(value, "card", "{}")))) continue;
    value["diagnostics"] = "[]";
    std::vector<std::string> references;
    for (const auto& ref :
         json::Array(json::Get(value, "nix_references", "[]")))
      if (reads_.contains(Card(json::Get(json::Object(ref), "target", "{}"))))
        references.push_back(ref);
    value["nix_references"] = json::Encode(references);
    resolution.push_back(json::Encode(value));
  }
  std::vector<std::string> readable, writable, runnable;
  for (const auto& card : reads_) readable.push_back(json::Quote(card));
  for (const auto& card : writes_) writable.push_back(json::Quote(card));
  for (const auto& card : runs_) runnable.push_back(json::Quote(card));
  filtered["helper_scope"] =
      json::Encode(json::Members{{"read_cards", json::Encode(readable)},
                                 {"write_cards", json::Encode(writable)},
                                 {"run_cards", json::Encode(runnable)}});
  filtered["definitions"] = json::Encode(definitions);
  filtered["sources"] = json::Encode(sources);
  filtered["resolution"] = json::Encode(resolution);
  filtered["diagnostics"] = "[]";
  filtered["layout"] = json::Quote("{}");
  filtered["run"] = "{}";
  filtered["project_json"] =
      json::Quote(Graph(json::Text(snapshot, "project_json", "{}"), ""));
  envelope["value"] = json::Encode(filtered);
  return json::Encode(envelope);
}
}  // namespace tsugumi::agent
