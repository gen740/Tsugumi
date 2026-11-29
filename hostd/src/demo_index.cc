#include "host/demo_index.hh"

#include <flatbuffers/idl.h>

#include <memory>
#include <stdexcept>

#include "tsugumi/util/fs.hh"

// Embedded by tsugumid/document with the other hand-written document schemas.
extern const unsigned char tsugumi_demo_index_fbs[];
extern const unsigned long tsugumi_demo_index_fbs_size;

namespace tsugumi::host::demo_index {
namespace {
namespace D = Tsugumi::DemoIndex;

// One parser per thread: a parser is not shared between threads.
auto Parser() -> flatbuffers::Parser& {
  thread_local std::unique_ptr<flatbuffers::Parser> parser;
  if (!parser) {
    flatbuffers::IDLOptions options;
    options.strict_json = true;
    options.natural_utf8 = true;
    options.indent_step = 2;
    options.no_warnings = true;
    parser = std::make_unique<flatbuffers::Parser>(options);
    const std::string schema(
        reinterpret_cast<const char*>(tsugumi_demo_index_fbs),
        tsugumi_demo_index_fbs_size);
    if (!parser->Parse(schema.c_str()))
      throw std::logic_error("demo index schema: " + parser->error_);
  }
  return *parser;
}
}  // namespace

auto Parse(std::string_view path, std::string_view text) -> D::IndexT {
  auto& parser = Parser();
  const std::string owned(text);
  if (owned.find('\0') != std::string::npos || !parser.ParseJson(owned.c_str()))
    throw std::runtime_error(std::string(path) +
                             ": not a demo catalog: " + parser.error_);
  D::IndexT index;
  D::GetIndex(parser.builder_.GetBufferPointer())->UnPackTo(&index);
  parser.builder_.Clear();
  return index;
}

auto Read(const std::filesystem::path& index) -> std::optional<D::IndexT> {
  const auto text = fs::read_file(index);
  if (!text) return std::nullopt;
  return Parse(index.string(), *text);
}

auto Print(const D::IndexT& index) -> std::string {
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(D::Index::Pack(builder, &index));
  std::string text;
  if (const char* error =
          flatbuffers::GenText(Parser(), builder.GetBufferPointer(), &text))
    throw std::logic_error(std::string("cannot print the demo catalog: ") +
                           error);
  return text;
}

}  // namespace tsugumi::host::demo_index
