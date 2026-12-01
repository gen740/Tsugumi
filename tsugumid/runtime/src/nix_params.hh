#pragma once

#include <string>
#include <string_view>

#include "tsugumi/document/graph.hh"

namespace tsugumi {

auto evaluate_literal_params(const std::string& def_dir, std::string_view text)
    -> std::vector<ParamDef>;
auto rewrite_param_literal(const std::string& path, std::string_view text,
                           std::string_view name, std::string_view literal)
    -> std::string;
}  // namespace tsugumi
