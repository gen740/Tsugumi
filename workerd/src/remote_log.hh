// The remote worker's diagnostics on its standard error.
#pragma once

#include <iostream>
#include <string>

namespace tsugumi::workerd {

inline auto log(const std::string& line) -> void {
  std::cerr << "tsugumi-workerd: " << line << '\n';
}

}  // namespace tsugumi::workerd
