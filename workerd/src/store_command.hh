// `tsugumi-workerd store gc`: a person's cleanup of the worker's private Nix
// store, shared by the CLI and the dashboard.
#pragma once

#include <filesystem>
#include <span>
#include <string>

#include "tsugumi/protocol/worker_dashboard_generated.h"

namespace tsugumi::workerd {

// The last cleanup as STATE/store/collection.fb records it, `interrupted`
// when its process ended before it finished, or `none`.
auto store_collection(const std::filesystem::path& root)
    -> Tsugumi::WorkerDashboard::StoreCollectionT;
// Starts `executable store gc` for the dashboard in a session of its own, so
// a listener restart does not stop it; the listener reaps it. Throws when a
// cleanup already runs.
auto start_store_collection(const std::filesystem::path& root,
                            const std::string& executable) -> void;
auto store_main(std::filesystem::path root, std::span<char*> args) -> int;

}  // namespace tsugumi::workerd
