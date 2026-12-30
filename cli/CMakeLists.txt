# The tsugumi command: the Web UI launcher and the Claude Code plugin's MCP
# server. It reaches hostd only through Host and Agent RPC.
add_executable(tsugumi src/main.cc src/desktop.cc src/desktop_events.cc src/launch.cc src/mcp.cc src/mcp_runs.cc src/mcp_http.cc src/mcp_http_io.cc src/agent_catalog.cc src/agent_tools.cc src/commands.cc src/maintenance.cc src/trace.cc)
find_path(TSUGUMI_BOOST_HEADERS boost/beast/http.hpp REQUIRED)
target_include_directories(tsugumi SYSTEM PRIVATE ${TSUGUMI_BOOST_HEADERS})
target_link_libraries(tsugumi PRIVATE CURL::libcurl tsugumi_crypto tsugumi_client tsugumi_rpc_schema tsugumi_trace_codec tsugumi_json tsugumi_util flatbuffers::flatbuffers)
if(APPLE)
  # The Info.plist of the Mac app the command is bundled in (launch.cc).
  target_link_libraries(tsugumi PRIVATE "-framework CoreFoundation")
endif()
if(TSUGUMI_RELEASE)
  target_compile_definitions(tsugumi PRIVATE TSUGUMI_RELEASE=1)
endif()
target_compile_options(tsugumi PRIVATE -Wall -Wextra -Werror -Wformat=2 -Wimplicit-fallthrough)
tsugumi_precompile_protocol(tsugumi host agent)
install(TARGETS tsugumi RUNTIME DESTINATION bin)
