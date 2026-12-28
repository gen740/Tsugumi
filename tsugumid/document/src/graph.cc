#include "tsugumi/document/graph.hh"

#include <algorithm>
#include <cmath>
#include <deque>
#include <iterator>
#include <map>
#include <mutex>
#include <ranges>
#include <set>
#include <stdexcept>
#include <tuple>

#include "tsugumi/document/checkpoint.hh"
#include "tsugumi/document/collect_type.hh"
#include "tsugumi/document/input_schema.hh"
#include "tsugumi/document/readme.hh"
#include "tsugumi/document/schema_id.hh"
#include "tsugumi/protocol/parameter_float.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi {

using types::PortType;
using types::TypeRef;

auto Resolution::input_edge(size_t node, const std::string& port) const
    -> const Edge* {
  auto wires = incoming(node);
  const auto it = std::ranges::lower_bound(wires, port, {}, &Edge::to_port);
  return it != wires.end() && (*it).to_port == port ? &*it : nullptr;
}

auto Resolution::endpoint(const CardPath& card, const std::string& port,
                          bool output) const
    -> std::optional<std::pair<size_t, std::string>> {
  const auto found = index.find(path_key(card));
  if (found == index.end()) return std::nullopt;
  if (!nodes[found->second].is_virtual) return std::pair{found->second, port};
  const auto alias = endpoints.find({path_key(card), port, output});
  if (alias == endpoints.end()) return std::nullopt;
  return alias->second;
}

namespace {
constexpr std::pair<CardType, const char*> kCardTypes[] = {
    {CardType::Code, "code"},         {CardType::Draft, "draft"},
    {CardType::Trigger, "trigger"},   {CardType::Merge, "merge"},
    {CardType::Collect, "collect"},   {CardType::Subgraph, "subgraph"},
    {CardType::Checkpoint, "checkpoint"},
};
}  // namespace

const char* card_type_name(CardType t) {
  for (const auto& [type, name] : kCardTypes)
    if (type == t) return name;
  return "";
}

namespace {
auto parse_card_type(std::string_view name) -> std::optional<CardType> {
  for (const auto& [type, text] : kCardTypes)
    if (name == text) return type;
  return std::nullopt;
}

namespace D = Tsugumi::Document;

}  // namespace

auto parameter_type(Tsugumi::RPC::ParameterValue type) -> std::string_view {
  using enum Tsugumi::RPC::ParameterValue;
  switch (type) {
    case BoolParameter:
      return "bool";
    case IntParameter:
      return "int";
    case FloatParameter:
      return "float";
    case StringParameter:
      return "string";
    case BoolListParameter:
      return "[bool]";
    case IntListParameter:
      return "[int]";
    case FloatListParameter:
      return "[float]";
    case StringListParameter:
      return "[string]";
    default:
      throw std::logic_error("missing parameter type");
  }
}

auto parameter_text(const Tsugumi::RPC::CardParameterT& parameter)
    -> std::string {
  const auto list = [](const auto& items, auto format) {
    std::vector<std::string> values;
    values.reserve(items.size());
    for (const auto& item : items) values.emplace_back(format(item));
    return json::Encode(values);
  };
  const auto boolean = [](bool v) { return v ? "true" : "false"; };
  const auto integer = [](int64_t v) { return std::to_string(v); };
  const auto decimal = [](double v) {
    char buffer[64];
    return std::string(protocol::parameter_float(v, buffer));
  };
  const auto string = [](const auto& v) { return json::Quote(v); };
  const auto& value = parameter.value;
  using enum Tsugumi::RPC::ParameterValue;
  switch (value.type) {
    case BoolParameter:
      return boolean(value.AsBoolParameter()->value);
    case IntParameter:
      return integer(value.AsIntParameter()->value);
    case FloatParameter:
      return decimal(value.AsFloatParameter()->value.value());
    case StringParameter:
      return string(value.AsStringParameter()->value);
    case BoolListParameter:
      return list(value.AsBoolListParameter()->value, boolean);
    case IntListParameter:
      return list(value.AsIntListParameter()->value, integer);
    case FloatListParameter:
      return list(value.AsFloatListParameter()->value, decimal);
    case StringListParameter:
      return list(value.AsStringListParameter()->value, string);
    default:
      throw std::logic_error("missing parameter value");
  }
}

CardType card_type_of(const DefinitionDoc& def) {
  const auto type = def.card().type();
  const auto parsed =
      type ? parse_card_type(D::EnumNameCardType(*type)) : std::nullopt;
  if (!parsed) throw std::logic_error("card definition without a valid type");
  return *parsed;
}

const PortType* Node::input(const std::string& n) const {
  for (const auto& p : inputs)
    if (p.name == n) return &p;
  return nullptr;
}

const PortType* Node::output(const std::string& n) const {
  for (const auto& p : outputs)
    if (p.name == n) return &p;
  return nullptr;
}

auto Resolution::merge_candidates(size_t node, const std::string& port) const
    -> std::map<std::string, types::TypeRef> {
  const auto passes = [](CardType kind) {
    return kind == CardType::Merge || kind == CardType::Checkpoint;
  };
  if (!passes(nodes.at(node).kind) || !nodes[node].output(port)) return {};
  std::vector<size_t> pending{node};
  std::set<size_t> visited;
  std::map<std::string, types::TypeRef> candidates;
  while (!pending.empty()) {
    const auto merge = pending.back();
    pending.pop_back();
    if (!visited.insert(merge).second) continue;
    for (const auto& edge : incoming(merge)) {
      const auto& producer = nodes[edge.from];
      if (passes(producer.kind)) {
        pending.push_back(edge.from);
        continue;
      }
      auto* output = producer.output(edge.from_port);
      if (output && output->type)
        candidates.try_emplace(schema_id(*output->type), output->type);
    }
  }
  return candidates;
}

const Node* Resolution::find(const CardPath& p) const {
  auto it = index.find(path_key(p));
  return it == index.end() ? nullptr : &nodes[it->second];
}

auto run_system(const Settings& settings, std::string_view native)
    -> std::string {
  if (settings.systems.empty()) return std::string(native);
  if (std::ranges::contains(settings.systems, native))
    return std::string(native);
  return settings.systems.front();
}

std::vector<Diag> Resolution::all_diagnostics(bool executable) const {
  std::vector<Diag> out = diags;
  for (const auto& n : nodes) {
    out.insert(out.end(), n.diags.begin(), n.diags.end());
    if (executable)
      out.insert(out.end(), n.exec_diags.begin(), n.exec_diags.end());
  }
  return out;
}

namespace {

using Code = Tsugumi::Data::DiagnosticCode;

Diag diag(const CardPath& card, Code code, std::string message,
          bool error = true, std::optional<std::string> path = std::nullopt) {
  Diag d;
  d.error = error;
  d.code = code;
  d.message = std::move(message);
  d.card = card;
  d.path = std::move(path);
  return d;
}

class Builder {
 public:
  Builder(const Document& doc, const SourceReader& read,
          const ParamsReader& read_params)
      : doc_(doc), read_(read), read_params_(read_params) {}

  std::shared_ptr<Resolution> run() {
    res_ = std::make_shared<Resolution>();
    for (const auto* entry : *doc_.project().nixPath())
      res_->nix_path.push_back({entry->name()->str(), entry->url()->str()});
    scope(doc_.project(), "", {}, 0);
    connect_all();
    resolve_types();
    check_checkpoints();
    resolve_boundary_types();
    resolve_nix_exports();
    for (auto& node : res_->nodes) {
      if (node.kind != CardType::Code) continue;
      try {
        node.generated_inputs = generated_input_schema(*res_, node);
      } catch (const std::runtime_error& error) {
        node.exec_diags.push_back(diag(node.path, Code::invalid_inputs, error.what(),
                                       true, node.def_dir + "_inputs.fbs"));
      }
    }
    return res_;
  }

 private:
  struct RawEdge {
    CardPath scope;
    std::string from;
    std::string from_port;
    std::string to;
    std::string to_port;
  };

  void read_settings(Node& n, const DefinitionDoc* def,
                     const D::Project& project) {
    auto& s = n.settings;
    s.name = n.path.back();
    if (!def) return;
    const auto& d = def->card();
    if (const auto* inputs = d.inputs())
      for (const auto* input : *inputs)
        n.inputs.push_back({input->name()->str(), false, nullptr});
    if (const auto v = d.maxRuns()) s.max_runs = *v;
    if (const auto v = d.timeoutSeconds(); v && *v) s.timeout_seconds = *v;
    if (const auto v = d.buildTimeoutSeconds(); v && *v)
      s.build_timeout_seconds = *v;

    const auto record = [](D::RecordSetting setting, bool project) {
      return setting == D::RecordSetting::project
                 ? project
                 : setting == D::RecordSetting::on;
    };
    if (const auto v = d.recordLogs())
      s.record_logs = record(*v, s.record_logs);
    if (const auto v = d.recordIO()) s.record_io = record(*v, s.record_io);
    if (const auto v = d.pushOutputs())
      s.push_outputs = record(*v, s.push_outputs);
    if (const auto v = d.recordViews())
      s.record_views = record(*v, s.record_views);
    if (const auto* sandbox = d.sandbox()) {
      s.sandbox.filesystem = *sandbox->filesystem();
      s.sandbox.pid = *sandbox->pid();
      s.sandbox.ipc = *sandbox->ipc();
      s.sandbox.identity = *sandbox->identity();
      s.sandbox.limits.cpu_millis =
          static_cast<uint32_t>(std::ceil(*sandbox->limits()->cpu() * 1000));
      s.sandbox.limits.memory_bytes = *sandbox->limits()->memoryMiB() << 20;
    }
    if (const auto v = d.reuseWorker()) s.reuse_worker = *v;
    if (const auto* grants = d.grants()) {
      s.grants.network = *grants->network();
      s.grants.gui = *grants->gui();
      if (const auto* folders = grants->hostPaths())
        for (const auto* folder : *folders)
          s.grants.host_paths.push_back(
              {folder->name()->str(), *folder->write()});
      // check_scope has checked that the project declares every name.
      if (const auto* devices = grants->devices())
        for (const auto* name : *devices) {
          DeviceGrant grant{name->str(), DeviceKind::serial};
          if (const auto* declared = project.devices())
            for (const auto* device : *declared)
              if (device->name()->string_view() == grant.name &&
                  device->kind() == D::DeviceKind::usb)
                grant.kind = DeviceKind::usb;
          s.grants.devices.push_back(std::move(grant));
        }
    }
    if (const auto* secrets = d.secrets())
      for (const auto* name : *secrets) s.secrets.push_back(name->str());
    if (const auto* systems = d.systems())
      for (const auto* system : *systems) s.systems.push_back(system->str());
    if (const auto* notice = d.notification())
      s.notice = {notice->title()->str(), notice->body()->str(),
                  notice->sound()->str()};
    if (def->readme)
      if (const auto parsed = readme::parse(*def->readme))
        if (const auto title = parsed->fields.find("title");
            title != parsed->fields.end())
          s.title = title->second;
    if (n.kind != CardType::Subgraph) read_params(n);
  }

  void read_params(Node& n) {
    const auto rel = n.def_dir + "params.nix";
    const auto invalid = [&](const std::string& message) {
      n.diags.push_back(diag(n.path, Code::invalid_param, message, true, rel));
    };
    const auto source = doc_.sources.find(rel);
    if (source == doc_.sources.end() || !read_params_) return;
    try {
      if (source->second.size > kMaxDocumentJsonBytes)
        throw std::runtime_error(rel + ": exceeds the 8 MiB document limit");
      auto bytes = read_(rel);
      if (!bytes)
        throw std::runtime_error(rel +
                                 " differs from the confirmed document");
      n.settings.params = read_params_(n.def_dir, *bytes);
    } catch (const std::exception& error) {
      invalid(error.what());
    }
  }

  void load_catalog(Node& n) {
    std::string rel = n.def_dir + "_outputs.fbs";
    if (!doc_.sources.contains(rel)) {
      // Wiring must be available before Nix evaluation. A Code Card can
      // omit the catalog only if its definition evaluates to run = null.
      if (doc_.sources.contains(n.def_dir + "default.nix")) {
        n.nix_only = true;
        n.outputs.push_back({"out", false, types::empty_type()});
      } else {
        n.exec_diags.push_back(
            diag(n.path, Code::missing_outputs, rel + " is missing", true, rel));
      }
      return;
    }
    // Included definition schemas participate in the same cache key.
    std::string key = rel;
    for (auto it = doc_.sources.lower_bound(n.def_dir);
         it != doc_.sources.end() && it->first.starts_with(n.def_dir); ++it)
      if (it->first.ends_with(".fbs") && it->first != n.def_dir + "_inputs.fbs")
        key += '\0' + it->first + '\0' + it->second.hash;
    static std::mutex mu;
    static std::map<std::string, types::CatalogResult> parsed;
    std::optional<types::CatalogResult> cat;
    {
      std::lock_guard<std::mutex> l(mu);
      if (auto it = parsed.find(key); it != parsed.end()) cat = it->second;
    }
    if (!cat) {
      auto text = read_(rel);
      if (!text) {
        n.diags.push_back(diag(n.path, Code::external_change,
                               rel + " could not be read", true, rel));
        return;
      }
      cat = types::parse_catalog(*text, rel, [&](const std::string& include) {
        // Output types must be available independently of incoming wiring.
        return include == n.def_dir + "_inputs.fbs" ? std::nullopt : read_(include);
      });
      std::lock_guard<std::mutex> l(mu);
      if (parsed.size() >= 2048) parsed.clear();
      parsed[key] = *cat;
    }
    for (const auto& e : cat->errors)
      n.diags.push_back(diag(n.path, Code::invalid_outputs, e, true, rel));
    n.outputs = cat->ports;
  }

  // The definition of a Card written in an external project (read as sources).
  const DefinitionDoc* external_definition(Node& n) {
    const auto path = n.def_dir + "_card.json";
    const auto& source = doc_.sources.at(path);
    auto parsed = parse_card_json(n.path.back(), *source.document, path);
    DefinitionDoc d;
    d.card_buffer = std::move(parsed.buffer);
    d.card_json = std::move(parsed.text);
    external_defs_.push_back(std::move(d));
    return &external_defs_.back();
  }

  // One project's canvas: the root project (prefix "") or an external
  // ("externals/<p>/", nested further inside its own externals).
  void scope(const D::Project& project, const std::string& prefix,
             const CardPath& scope_path, int depth) {
    for (const auto* card : *project.canvas()->cards()) {
      const auto id = card->id()->str();
      Node n;
      n.path = scope_path;
      n.path.push_back(id);
      n.def_dir = prefix + "definitions/" + id + "/";
      n.project_dir = prefix;
      const DefinitionDoc* def = nullptr;
      if (prefix.empty()) {
        auto it = doc_.definitions.find(id);
        if (it != doc_.definitions.end()) def = &it->second;
      } else {
        def = external_definition(n);
      }
      // An unreadable definition is already diagnosed above; it declares no
      // ports and cannot run, like a Draft.
      n.kind = def ? card_type_of(*def) : CardType::Draft;
      // The accepted Document owns this resolution. Edits only affect later
      // runs.
      n.settings.record_logs = *project.recordLogs();
      n.settings.record_io = *project.recordIO();
      n.settings.push_outputs = project.pushOutputs();
      n.settings.record_views = project.recordViews();
      n.settings.log_limit_bytes = *project.logLimitBytes();
      n.settings.output_limit_bytes = *project.outputLimitBytes();
      n.settings.output_limit_entries = *project.outputLimitEntries();
      read_settings(n, def, project);
      switch (n.kind) {
        case CardType::Code:
          if (!doc_.sources.contains(n.def_dir + "default.nix"))
            n.exec_diags.push_back(diag(n.path, Code::missing_nix,
                                        "default.nix is missing", true,
                                        n.def_dir + "default.nix"));
          load_catalog(n);
          break;
        case CardType::Trigger:
          if (doc_.sources.contains(n.def_dir + "default.nix"))
            n.exec_diags.push_back(diag(
                n.path, Code::invalid_setting,
                "A Trigger cannot have default.nix. Move its exports to a "
                "connected Code Card with run = null.",
                true, n.def_dir + "default.nix"));
          n.outputs.push_back({"out", false, types::empty_type()});
          break;
        case CardType::Merge:
          n.outputs = {{"out", false, nullptr}};
          break;
        case CardType::Collect:
        case CardType::Checkpoint:
          n.inputs = {{"in", false, nullptr}};
          n.outputs = {{"out", false, nullptr}};
          break;
        case CardType::Draft:
          // Draft wires end on the Card itself. Neither metadata nor a schema
          // declares ports until the Card is implemented.
          n.inputs.clear();
          n.exec_diags.push_back(
              diag(n.path, Code::draft,
                   "draft cards are not implemented and cannot run"));
          break;
        case CardType::Subgraph:
          n.is_virtual = true;
          break;
      }
      size_t idx = res_->nodes.size();
      res_->index[path_key(n.path)] = idx;
      CardPath inner_scope = n.path;
      const bool subgraph = n.is_virtual;
      res_->nodes.push_back(std::move(n));

      if (subgraph) {
        const auto ext = prefix + "externals/" + id + "/";
        if (depth >= 15) {
          res_->nodes[idx].diags.push_back(
              diag(inner_scope, Code::invalid_graph,
                   "Card in Card nesting deeper than 15", true, ext));
        } else {
          const auto path = ext + "tsugumi.json";
          const auto& source = doc_.sources.at(path);
          projects_.push_back(
              parse_external_project(path, *source.document).buffer);
          const auto& inner = document_text::root<D::Project>(projects_.back());
          if (const auto* b = inner.boundary())
            res_->nodes[idx].boundary =
                *std::unique_ptr<D::BoundaryT>(b->UnPack());
          scope(inner, ext, inner_scope, depth + 1);
        }
      }
    }
    for (const auto* c : *project.canvas()->connections()) {
      RawEdge e;
      e.scope = scope_path;
      e.from = c->from()->card()->str();
      e.from_port = c->from()->port() ? c->from()->port()->str() : "";
      e.to = c->to()->card()->str();
      e.to_port = c->to()->port() ? c->to()->port()->str() : "";
      raw_.push_back(std::move(e));
    }
  }

  // Resolves an endpoint through subgraph boundaries down to a leaf node.
  std::optional<std::pair<size_t, std::string>> leaf(
      CardPath path, std::string port, bool output, const CardPath& report_on,
      const std::string& wire, bool diagnose = true) {
    for (int guard = 0; guard < 32; ++guard) {
      auto it = res_->index.find(path_key(path));
      if (it == res_->index.end()) return std::nullopt;
      Node& n = res_->nodes[it->second];
      if (n.kind != CardType::Subgraph) return std::make_pair(it->second, port);
      const auto* b = n.boundary ? &*n.boundary : nullptr;
      const auto* side = b ? (output ? &b->outputs : &b->inputs) : nullptr;
      const D::BoundaryPortT* ep = nullptr;
      if (side)
        for (const auto& e : *side)
          if (e->name == port) ep = e.get();
      if (!ep) {
        if (diagnose)
          n.diags.push_back(diag(n.path, Code::unknown_port,
                                 wire + ": subgraph has no boundary " +
                                     (output ? "output " : "input ") + port));
        return std::nullopt;
      }
      path.push_back(ep->card);
      port = ep->port;
      if (!res_->index.contains(path_key(path))) {
        if (diagnose)
          n.diags.push_back(diag(n.path, Code::unknown_card,
                                 wire + ": boundary " + port +
                                     " points to unknown card " +
                                     path_key(path)));
        return std::nullopt;
      }
    }
    if (diagnose)
      res_->diags.push_back(diag(report_on, Code::invalid_graph,
                                 "subgraph boundary nesting too deep"));
    return std::nullopt;
  }

  void connect_all() {
    // Boundary ports become ports of the virtual subgraph node for display.
    for (auto& n : res_->nodes) {
      if (n.kind != CardType::Subgraph) continue;
      if (const auto* b = n.boundary ? &*n.boundary : nullptr) {
        for (const auto& port : b->inputs)
          n.inputs.push_back({port->name, false, nullptr});
        for (const auto& port : b->outputs)
          n.outputs.push_back(
              {port->name, false, nullptr});
      }
    }
    for (const auto& node : res_->nodes) {
      if (!node.is_virtual) continue;
      for (const bool output : {false, true})
        for (const auto& port : output ? node.outputs : node.inputs)
          if (auto end = leaf(node.path, port.name, output, node.path,
                              "boundary", false))
            res_->endpoints[{path_key(node.path), port.name, output}] = *end;
    }
    std::vector<std::vector<size_t>> next(res_->nodes.size());
    std::set<std::pair<size_t, std::string>> wired_inputs;
    for (const auto& e : raw_) {
      CardPath from = e.scope;
      CardPath to = e.scope;
      from.push_back(e.from);
      to.push_back(e.to);
      const auto wire = "wire " + path_key(from) + " -> " + path_key(to);
      auto src = leaf(from, e.from_port, true, from, wire);
      auto dst = leaf(to, e.to_port, false, to, wire);
      if (!src || !dst) continue;
      Node& sn = res_->nodes[src->first];
      Node& dn = res_->nodes[dst->first];
      bool ok = true;
      const auto check = [&](Node& node, const std::string& port, bool output) {
        const auto side = output ? "from" : "to";
        const auto card = path_key(node.path);
        const bool draft = node.kind == CardType::Draft;
        if (draft ? port.empty()
                  : (output ? node.output(port) != nullptr
                            : node.input(port) != nullptr))
          return;
        std::string fix;
        if (draft) {
          fix = card + " is still a Draft, so its " + side +
                " end keeps port \"\"";
        } else {
          const auto direction = output ? "output" : "input";
          fix = card + " has no " + direction + " port " +
                json::Quote(port);
          const auto ports =
              (output ? node.outputs : node.inputs) |
              std::views::transform(
                  [](const auto& p) { return json::Quote(p.name); }) |
              std::views::join_with(std::string_view(", ")) |
              std::ranges::to<std::string>();
          if (!ports.empty())
            fix += "; write " + std::string(side) + ".port as one of " + ports;
          if (!output && node.kind == CardType::Code &&
              (!port.empty() || ports.empty()))
            fix += "; add {\"name\": " +
                   json::Quote(port.empty() ? "source" : port) +
                   "} to " + node.def_dir +
                   "_card.json inputs and write to.port with that name";
          else if (ports.empty())
            fix += "; declare an " + std::string(direction) + " port on " +
                   card + " and write " + side + ".port with its name";
        }
        node.diags.push_back(
            diag(node.path, Code::unknown_port, wire + ": " + fix));
        ok = false;
      };
      check(sn, src->second, true);
      check(dn, dst->second, false);
      if (!ok) continue;
      // A second wire still establishes a path on the canvas. Its conflicting
      // input gets a wiring error and does not become an execution edge.
      next[src->first].push_back(dst->first);
      if (dn.kind != CardType::Draft &&
          !wired_inputs.emplace(dst->first, dst->second).second) {
        dn.diags.push_back(diag(dn.path, Code::input_already_connected,
                                wire + ": input " + dst->second +
                                    " already has a wire; use a Merge Card "
                                    "to combine arrivals"));
        continue;
      }
      sn.output_edges.push_back(res_->edges.size());
      dn.input_edges.push_back(res_->edges.size());
      res_->edges.push_back({src->first, src->second, dst->first, dst->second});
    }
    for (auto& node : res_->nodes) {
      if (node.input_edges.size() > 1)
        std::ranges::stable_sort(
            node.input_edges, {},
            [&](size_t i) -> const auto& { return res_->edges[i].to_port; });
      if (node.output_edges.size() > 1)
        std::ranges::stable_sort(
            node.output_edges, {},
            [&](size_t i) -> const auto& { return res_->edges[i].from_port; });
    }
    check_trigger_paths(next);
  }

  types::PortType* in_port(Node& n, const std::string& name) {
    for (auto& p : n.inputs)
      if (p.name == name) return &p;
    return nullptr;
  }
  void resolve_types() {
    const types::PortType draft{.name = "", .type = types::empty_type()};
    for (auto& node : res_->nodes) {
      if (node.kind != CardType::Collect) continue;
      if (auto type = collect_output_type())
        node.outputs.front().type = *std::move(type);
      else
        node.diags.push_back(
            diag(node.path, Code::invalid_type, "collect type: " + type.error()));
    }
    for (size_t i = 0; i < res_->nodes.size(); ++i) {
      auto& node = res_->nodes[i];
      if (node.kind != CardType::Merge && node.kind != CardType::Checkpoint)
        continue;
      auto& output = node.outputs.front();
      const auto candidates = res_->merge_candidates(i, output.name);
      if (candidates.size() == 1) output.type = candidates.begin()->second;
      const auto short_name = [](const std::string& full) {
        return full.substr(full.find_last_of('.') + 1);
      };
      std::map<std::string, size_t> name_counts;
      for (const auto& [_, type] : candidates)
        ++name_counts[short_name(type->root_type)];
      for (const auto& [_, type] : candidates) {
        auto name = short_name(type->root_type);
        output.merge_member_types.push_back(
            name_counts.at(name) == 1 ? std::move(name) : type->root_type);
      }
      std::ranges::sort(output.merge_member_types);
    }
    for (const auto& edge : res_->edges) {
      auto& target = res_->nodes[edge.to];
      const auto& source = res_->nodes[edge.from];
      const auto* from = source.kind == CardType::Draft
                             ? &draft
                             : source.output(edge.from_port);
      auto* to = in_port(target, edge.to_port);
      if (!from || !to) continue;
      to->type = from->type;
      to->merge_member_types = from->merge_member_types;
    }
  }

  // Traverse all possible outputs, including every arm of a branch. Boundary
  // connections have already been resolved to the executable Cards they feed.
  void check_trigger_paths(const std::vector<std::vector<size_t>>& next) {
    std::vector<bool> reached(res_->nodes.size());
    std::vector<size_t> queue;
    for (size_t i = 0; i < res_->nodes.size(); ++i) {
      const auto& node = res_->nodes[i];
      if (node.kind == CardType::Trigger && node.path.size() == 1) {
        reached[i] = true;
        queue.push_back(i);
      }
    }
    if (queue.empty()) return;
    for (size_t head = 0; head < queue.size(); ++head)
      for (const auto to : next[queue[head]])
        if (!reached[to]) {
          reached[to] = true;
          queue.push_back(to);
        }
    for (size_t i = 0; i < reached.size(); ++i) {
      auto& node = res_->nodes[i];
      if (!reached[i] && !node.is_virtual && node.kind != CardType::Draft)
        node.diags.push_back(
            diag(node.path, Code::unreachable_card,
                 "No path from a workflow trigger reaches this Card.", false));
    }
  }

  // A checkpoint's text names fields its input has, and its sound is a preset
  // or a sound file in the project's sounds/ folder. Both are warnings: the
  // run still notifies.
  auto check_checkpoints() -> void {
    for (size_t i = 0; i < res_->nodes.size(); ++i) {
      auto& node = res_->nodes[i];
      if (node.kind != CardType::Checkpoint) continue;
      std::vector<types::TypeRef> candidates;
      for (auto& [_, type] : res_->merge_candidates(i, "out"))
        candidates.push_back(std::move(type));
      const auto& notice = node.settings.notice;
      for (const auto& text : {notice.title, notice.body})
        for (const auto& field :
             checkpoint::unknown_references(text, candidates))
          node.diags.push_back(diag(node.path, Code::checkpoint_field,
                                    field + ": the input has no such field",
                                    false, node.def_dir + "_card.json"));
      const auto& sound = notice.sound;
      if (!sound.empty() && !checkpoint::preset_sound(sound) &&
          (!checkpoint::project_sound(sound) ||
           !doc_.sources.contains(node.project_dir + sound)))
        node.diags.push_back(diag(node.path, Code::checkpoint_sound,
                                  sound + ": no such sound in sounds/",
                                  false, node.def_dir + "_card.json"));
    }
  }

  auto resolve_boundary_types() -> void {
    for (auto& node : res_->nodes) {
      if (!node.is_virtual) continue;
      auto inherit = [&](auto& ports, bool output) {
        for (auto& port : ports) {
          const auto end = res_->endpoint(node.path, port.name, output);
          if (!end) continue;
          const auto& leaf = res_->nodes[end->first];
          const auto* resolved =
              output ? leaf.output(end->second) : leaf.input(end->second);
          if (!resolved) continue;
          port.type = resolved->type;
          port.merge_member_types = resolved->merge_member_types;
        }
      };
      inherit(node.inputs, false);
      inherit(node.outputs, true);
    }
  }

  auto resolve_nix_exports() -> void {
    const size_t count = res_->nodes.size();
    std::vector<bool> visited(count);
    std::vector<size_t> order;
    const auto finish = [&](auto&& self, size_t node) -> void {
      if (visited[node]) return;
      visited[node] = true;
      for (const auto& edge : res_->outgoing(node)) self(self, edge.to);
      order.push_back(node);
    };
    for (size_t node = 0; node < count; ++node) finish(finish, node);

    // Edges within a strongly connected component are feedback edges.
    std::vector<size_t> component(count, count);
    const auto assign = [&](auto&& self, size_t node, size_t group) -> void {
      if (component[node] != count) return;
      component[node] = group;
      for (const auto& edge : res_->incoming(node))
        self(self, edge.from, group);
    };
    for (auto node : order | std::views::reverse) assign(assign, node, node);

    // What a Card shows to a Card wired from it at the same level:
    // inputs.<name> -> the Cards whose exports are merged under that name.
    using Exposed = std::map<std::string, std::set<CardPath>>;
    std::vector<Exposed> exposed(count);
    // The Cards whose exports a Card stands for when it feeds a subgraph's
    // boundary output.
    std::vector<std::set<CardPath>> own(count);
    const auto same_level = [](const Node& a, const Node& b) {
      return a.project_dir == b.project_dir && a.path.size() == b.path.size() &&
             std::equal(a.path.begin(), a.path.end() - 1, b.path.begin());
    };
    // What one wire from source carries to node. A feedback wire carries
    // nothing. A wire out of a subgraph carries inputs.<subgraph Card id>
    // with the exports of the inner Card; inner ids never appear outside, and
    // Cards inside a subgraph get nothing from outside it.
    const auto carried = [&](size_t index, size_t source) -> Exposed {
      if (component[index] == component[source]) return {};
      const auto& node = res_->nodes[index];
      const auto& producer = res_->nodes[source];
      if (same_level(producer, node)) return exposed[source];
      const auto level = node.path.size() - 1;
      if (producer.path.size() <= node.path.size() ||
          !std::equal(node.path.begin(), node.path.end() - 1,
                      producer.path.begin()) ||
          own[source].empty())
        return {};
      return {{producer.path[level], own[source]}};
    };
    for (auto index : order | std::views::reverse) {
      auto& node = res_->nodes[index];
      std::vector<Exposed> wires;
      std::vector<std::set<CardPath>> owns;
      for (const auto& edge : res_->incoming(index)) {
        const auto source = edge.from;
        wires.push_back(carried(index, source));
        owns.push_back(component[index] == component[source]
                           ? std::set<CardPath>{}
                           : own[source]);
      }
      switch (node.kind) {
        case CardType::Code: {
          Exposed references;
          for (auto& wire : wires)
            for (auto& [name, targets] : wire)
              references[name].insert(targets.begin(), targets.end());
          for (const auto& [name, targets] : references)
            for (const auto& target : targets)
              node.nix_references.push_back({target, name});
          exposed[index] = std::move(references);
          exposed[index][node.path.back()] = {node.path};
          own[index] = {node.path};
          break;
        }
        case CardType::Merge: {
          // Only what every input exposes, under the same name and Cards.
          for (size_t i = 0; i < wires.size(); ++i) {
            if (i == 0) {
              exposed[index] = wires[i];
              own[index] = owns[i];
              continue;
            }
            std::erase_if(exposed[index], [&](const auto& entry) {
              const auto it = wires[i].find(entry.first);
              return it == wires[i].end() || it->second != entry.second;
            });
            std::set<CardPath> common;
            std::ranges::set_intersection(own[index], owns[i],
                                          std::inserter(common, common.end()));
            own[index] = std::move(common);
          }
          break;
        }
        case CardType::Collect:
        case CardType::Checkpoint:
          // The exports of the Card it collects from or passes on.
          for (size_t i = 0; i < wires.size(); ++i) {
            for (auto& [name, targets] : wires[i])
              exposed[index][name].insert(targets.begin(), targets.end());
            own[index].insert(owns[i].begin(), owns[i].end());
          }
          break;
        default:
          // Triggers and Drafts expose nothing. Subgraph wires end on inner Cards.
          break;
      }
    }
  }

  const Document& doc_;
  const SourceReader& read_;
  const ParamsReader& read_params_;
  std::deque<DefinitionDoc> external_defs_;
  std::deque<std::string> projects_;  // nested tsugumi.json buffers
  std::shared_ptr<Resolution> res_;
  std::vector<RawEdge> raw_;
};

}  // namespace

std::shared_ptr<const Resolution> resolve(const Document& doc,
                                          const SourceReader& read,
                                          const ParamsReader& read_params) {
  return Builder(doc, read, read_params).run();
}

}  // namespace tsugumi
