// `tsugumi trace FILE`: an RPC trace the Mac app saved (rpc-trace.bin,
// protocol/rpc_trace_file.fbs) as text for people. Each entry's captured
// frame is printed as its protocol schema's JSON text.
#include "trace.hh"

#include <flatbuffers/flatbuffers.h>

#include <cstdio>
#include <ctime>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

#include "tsugumi/protocol/rpc_trace_file_generated.h"
#include "tsugumi/protocol/trace_codec.hh"

namespace tsugumi::cli {
namespace {
namespace T = Tsugumi::Trace;

auto Time(uint64_t unix_micros) -> std::string {
  const auto seconds = static_cast<std::time_t>(unix_micros / 1'000'000);
  std::tm utc{};
  ::gmtime_r(&seconds, &utc);
  char text[48];
  const auto length =
      std::strftime(text, sizeof text, "%Y-%m-%dT%H:%M:%S", &utc);
  std::snprintf(text + length, sizeof text - length, ".%06lluZ",
                static_cast<unsigned long long>(unix_micros % 1'000'000));
  return text;
}

auto Omission(T::ContentOmission status) -> std::string_view {
  switch (status) {
    case T::ContentOmission::redacted:
      return "(secret fields were zeroed before capture)";
    case T::ContentOmission::secret:
      return "(not captured: it holds secrets)";
    case T::ContentOmission::size:
      return "(not captured: too large)";
    case T::ContentOmission::evicted:
      return "(no longer kept: the recorder's limit)";
    case T::ContentOmission::decode:
      return "(not captured: not a known protocol frame)";
    default:
      return T::EnumNameContentOmission(status);
  }
}

auto Print(const T::RecordedT& recorded, std::ostream& out) -> void {
  const auto& entry = *recorded.entry;
  out << '#' << entry.sequence << ' ' << Time(entry.unix_micros) << ' '
      << recorded.recorder << ' ' << entry.from << " -> " << entry.to << ' '
      << T::EnumNameDirection(entry.direction) << ' ' << entry.message_type;
  if (entry.request_id.has_value()) out << " id " << entry.request_id.value();
  out << ' ' << entry.bytes << " B";
  if (entry.elapsed_micros.has_value()) {
    char elapsed[32];
    std::snprintf(elapsed, sizeof elapsed, " %.3f ms",
                  static_cast<double>(entry.elapsed_micros.value()) / 1000);
    out << elapsed;
  }
  if (!entry.failure.empty()) out << " failed: " << entry.failure;
  out << '\n';
  if (entry.content_omission != T::ContentOmission::none)
    out << Omission(entry.content_omission) << '\n';
  if (!entry.content.empty()) {
    const std::string frame(entry.content.begin(), entry.content.end());
    if (const auto text = trace::Render(frame))
      out << *text;
    else
      out << "(the captured frame does not match its schema)\n";
  }
  out << '\n';
}
}  // namespace

auto PrintTrace(const std::vector<std::string>& args) -> int {
  if (args.size() != 2) {
    std::cerr << "usage: tsugumi trace FILE   (FILE - reads standard input)\n";
    return 64;
  }
  std::string bytes;
  if (args[1] == "-") {
    bytes.assign(std::istreambuf_iterator<char>(std::cin), {});
  } else {
    std::ifstream file(args[1], std::ios::binary);
    if (!file) throw std::runtime_error("cannot read " + args[1]);
    bytes.assign(std::istreambuf_iterator<char>(file), {});
  }
  flatbuffers::Verifier::Options options;
  options.check_alignment = false;
  flatbuffers::Verifier verifier(reinterpret_cast<const uint8_t*>(bytes.data()),
                                 bytes.size(), options);
  if (!T::VerifyFileBuffer(verifier))
    throw std::runtime_error(args[1] + " is not an RPC trace (rpc-trace.bin)");
  T::FileT trace;
  T::GetFile(bytes.data())->UnPackTo(&trace);
  for (const auto& recorded : trace.entries) Print(*recorded, std::cout);
  return 0;
}

}  // namespace tsugumi::cli
