#include <iostream>

#include "agent/agentd.hh"

int main(int argc, char** argv) {
  try {
    return tsugumi::agent::AgentMain(argc, argv);
  } catch (const std::exception& error) {
    std::cerr << "tsugumi-agentd: " << error.what() << "\n";
    return 1;
  }
}
