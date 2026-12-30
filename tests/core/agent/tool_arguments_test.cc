#include <gtest/gtest.h>

#include <algorithm>

#include "../agent_fixture_server.hh"
#include "agent/catalog.hh"
#include "host/failure.hh"

namespace tsugumi::agent {
TEST(AgentCatalog, InvalidRequestShapeIsRejectedByTheProtocolParser) {
  const Catalog catalog;
  try {
    (void)catalog.Request(
        "project_save",
        R"({"base_rev":"1","changes":[{"file_path":"definitions/X/src/main.py"}]})",
        1);
    FAIL() << "Wrong tool shape was accepted";
  } catch (const host::Failure& error) {
    EXPECT_EQ(error.code, Tsugumi::Service::FailureCode::invalid_request);
    EXPECT_FALSE(std::string(error.what()).empty());
  }
}
}  // namespace tsugumi::agent
