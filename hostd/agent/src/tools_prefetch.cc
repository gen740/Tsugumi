#include <algorithm>
#include <set>

#include "agent/tools.hh"
#include "host/failure.hh"
#include "tsugumi/document/document.hh"
#include "tsugumi/util/crypto.hh"

namespace tsugumi::agent {
namespace {
using host::Failure;
using host::FailureCode;

auto number(const json::Members& args, const char* key, uint32_t fallback,
            uint32_t max) -> uint32_t {
  if (!args.contains(key)) return fallback;
  const auto n = json::UInt(args.at(key), UINT64_MAX);
  if (n > max || (fallback && !n))
    throw Failure(FailureCode::invalid_request, std::string("Invalid ") + key);
  return static_cast<uint32_t>(n);
}
}  // namespace

auto Tools::Prefetch(const ProjectToolCall& request, const CallRecord& record,
                     const std::string& digest, const std::string& operation,
                     std::stop_token stop) -> std::string {
  const auto& args = request.args;
  const auto& project = request.project;
  const auto worker = json::Text(args, "worker");
  const bool start = args.contains("urls");
  const bool retry = json::Bool(json::Get(args, "retry_failed"));
  const auto job =
      start ? crypto::sha256_hex(operation) : json::Text(args, "job_id");
  const auto path = json::Text(args, "manifest");
  const auto concurrency = number(args, "concurrency", 4, 16);
  auto offset = number(args, "offset", 0, 50000);
  const auto limit = path.empty() ? number(args, "limit", 16, 128) : 512;
  if (worker.empty() || !crypto::is_sha256_hex(job) ||
      (start && (args.contains("job_id") || retry)) ||
      (!path.empty() &&
       (start || retry || offset || !args.contains("base_rev") ||
        !path.ends_with(".json") || !Document::is_source_area(path) ||
        !path.starts_with("definitions/") || !path.contains("/src/"))))
    throw Failure(FailureCode::invalid_request,
                  "Start with worker and urls, or poll with worker and job_id. "
                  "Export a completed job to a new "
                  "definitions/<card>/src/*.json with base_rev.");

  json::Members batch{{"job_id", json::Quote(job)},
                      {"concurrency", std::to_string(concurrency)},
                      {"limit", std::to_string(limit)}};
  if (start || retry) {
    std::string permission = "HTTPS prefetch on " + worker + ": ";
    if (start) {
      const auto urls = json::Array(args.at("urls"));
      if (urls.empty() || urls.size() > 50000 ||
          args.at("urls").size() > (8u << 20))
        throw Failure(FailureCode::invalid_request,
                      "Supply 1..50000 URLs within 8 MiB");
      std::set<std::string> hosts;
      for (const auto& raw : urls) {
        const auto url = json::String(raw);
        const auto authority = url.substr(0, url.find_first_of("/?#", 8));
        if (!url.starts_with("https://") || url.size() > 4096 ||
            authority.size() <= 8 || authority.contains('@') ||
            std::ranges::any_of(url, [](unsigned char c) {
              return c <= 32 || c == 127 || c == '\\';
            }))
          throw Failure(FailureCode::invalid_request,
                        "Use public HTTPS URLs without credentials");
        hosts.insert(authority);
      }
      permission += std::to_string(urls.size()) + " files";
      for (const auto& host : hosts) permission += " " + host;
      batch["urls"] = args.at("urls");
    } else {
      permission += "retry failed URLs of job " + job;
      batch["retry_failed"] = "true";
    }
    ApproveOperation(project, request.conversation, request.call, digest,
                     request.wait, stop, {permission}, record);
  }

  // Fetch only the requested page for the model. Export pages in source
  // order, committing once and only after every entry has a pin.
  std::string manifest = "[\n";
  for (;;) {
    batch["offset"] = std::to_string(offset);
    auto response = RawProjectCall(
        project, "prefetch",
        json::Encode(json::Members{{"worker", json::Quote(worker)},
                                   {"batch", json::Encode(batch)}}),
        stop);
    auto reply = json::Object(response);
    if (json::Text(reply, "reply") != "PrefetchResult") return response;
    auto page =
        json::Object(json::Get(json::Object(reply.at("value")), "page"));
    page["worker"] = json::Quote(worker);
    const auto total = json::UInt(json::Get(page, "total"));
    if (path.empty()) {
      reply["value"] = json::Encode(page);
      return json::Encode(reply);
    }
    if (!total || total > 50000 ||
        json::UInt(json::Get(page, "completed")) != total ||
        json::UInt(json::Get(page, "failed")) ||
        json::UInt(json::Get(page, "offset")) != offset)
      throw Failure(FailureCode::invalid_request,
                    "Wait for completion and retry failed files before export");
    const auto entries = json::Array(json::Get(page, "entries", "[]"));
    if (entries.empty())
      throw Failure(FailureCode::invalid_request, "Incomplete prefetch page");
    for (const auto& entry : entries) {
      const auto fields = json::Object(entry);
      if (json::Text(fields, "hash").empty() ||
          json::Text(fields, "name").empty())
        throw Failure(FailureCode::invalid_request, "Missing prefetch pin");
      if (offset++) manifest += ",\n";
      manifest += json::Encode(json::Members{{"url", fields.at("url")},
                                             {"name", fields.at("name")},
                                             {"hash", fields.at("hash")}});
      if (manifest.size() > (8u << 20))
        throw Failure(FailureCode::invalid_request,
                      "Split the manifest into smaller jobs (8 MiB per file)");
    }
    if (offset >= total) break;
  }
  manifest += "\n]\n";
  auto base = host::CaptureSaveBase(InspectProject(project, stop));
  if (base.sources.contains(path))
    throw Failure(FailureCode::conflict,
                  "Manifest exists. Choose a new filename.");
  if (json::Text(args, "base_rev") != std::to_string(base.revision))
    throw Failure(FailureCode::revision_conflict,
                  "Read the current revision before export");
  const auto change = json::Encode(json::Members{
      {"value_type", json::Quote("PutSource")},
      {"value",
       json::Encode(json::Members{{"path", json::Quote(path)},
                                  {"bytes", json::Quote(manifest)}})}});
  const auto saved =
      ProjectCall(project, "project_save",
                  json::Encode(json::Members{
                      {"base_rev", args.at("base_rev")},
                      {"op_id", json::Quote(operation)},
                      {"origin", json::Quote("agent")},
                      {"changes", json::Encode(std::vector{change})}}),
                  stop, &base);
  const auto reply = json::Object(saved);
  if (json::Text(reply, "reply") != "SaveResult") return saved;
  return json::Encode(json::Members{
      {"reply", json::Quote("PrefetchResult")},
      {"value",
       json::Encode(json::Members{
           {"worker", json::Quote(worker)},
           {"job_id", json::Quote(job)},
           {"manifest", json::Quote(path)},
           {"entries", std::to_string(offset)},
           {"rev", json::Get(json::Object(reply.at("value")), "rev")}})}});
}
}  // namespace tsugumi::agent
