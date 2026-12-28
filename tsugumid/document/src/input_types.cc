#include "tsugumi/document/input_types.hh"

namespace tsugumi {
auto input_types(const Resolution& graph, const CardPath& card,
                 const std::optional<std::string>& output_port)
    -> std::vector<InputEnd> {
  const auto it = graph.index.find(path_key(card));
  if (it == graph.index.end())
    throw DocumentError("not_found", "unknown Card " + path_key(card));
  const auto index = it->second;
  const auto& node = graph.nodes[index];
  std::vector<InputEnd> result;
  if (output_port) {
    const auto end = graph.endpoint(card, *output_port, true);
    const auto* source = end ? &graph.nodes[end->first] : nullptr;
    const auto* type = source ? source->output(end->second) : nullptr;
    if (!type &&
        (!source || source->kind != CardType::Draft || !output_port->empty()))
      throw DocumentError("not_found", "unknown output " + *output_port);
    result.push_back({"", source, end->second, type});
    return result;
  }
  if (node.kind == CardType::Draft) {
    for (const auto& edge : graph.incoming(index)) {
      const auto& source = graph.nodes[edge.from];
      result.push_back({edge.to_port, &source, edge.from_port,
                        source.output(edge.from_port)});
    }
    return result;
  }
  result.reserve(node.inputs.size());
  for (const auto& input : node.inputs) {
    const Edge* wire = nullptr;
    const auto* type = &input;
    if (node.is_virtual) {
      if (auto end = graph.endpoint(card, input.name, false)) {
        wire = graph.input_edge(end->first, end->second);
        type = graph.nodes[end->first].input(end->second);
      }
    } else {
      wire = graph.input_edge(index, input.name);
    }
    if (wire)
      result.push_back(
          {input.name, &graph.nodes[wire->from], wire->from_port, type});
    else
      result.push_back({input.name, nullptr, "", nullptr});
  }
  return result;
}
}  // namespace tsugumi
