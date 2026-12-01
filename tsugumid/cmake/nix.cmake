add_library(tsugumi_nix_eval STATIC
  runtime/src/nix_eval.cc
  runtime/src/nix_build.cc
  runtime/src/nix_call_scope.cc
  runtime/src/nix_evaluator_process.cc
  runtime/src/nix_evaluator_wire.cc
  runtime/src/nix_source_fetcher.cc
  runtime/src/nix_params.cc)
target_include_directories(tsugumi_nix_eval PRIVATE ${PROJECT_SOURCE_DIR}/workerd/include)
target_link_libraries(tsugumi_nix_eval PUBLIC tsugumi_nix_store PRIVATE tsugumi_document tsugumi_protocol flatbuffers::flatbuffers tsugumi_util PkgConfig::NIX Threads::Threads)
