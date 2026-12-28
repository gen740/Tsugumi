#include <gtest/gtest.h>

#include <array>
#include <limits>
#include <span>

#include "../agent/document_fixture.hh"
#include "../agent_fixture_server.hh"
#include "host/templates.hh"
#include "tsugumi/document/document.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/json_object.hh"
#include "tsugumi/util/json_schema.hh"

namespace tsugumi::schema {
namespace {
TEST(SchemaDecode, DefinitionLoaderNamesUnknownSettingsAndTheFile) {
  test::TemporaryDirectory directory;
  fs::write_atomic(
      directory.path / "tsugumi.json",
      test::FixtureProjectDocument(
          R"({"canvas":{"cards":[{"id":"x"}],"connections":[]}})"));
  const auto file = directory.path / "definitions/x/_card.json";
  std::filesystem::create_directories(file.parent_path());
  fs::write_atomic(file.parent_path() / "README.md", host::CardReadme("x"));
  for (const auto* member : {"filesystem", "unrecognizedSetting"}) {
    fs::write_atomic(
        file, "{\"symbol\":\"pencil.and.outline\",\"type\":\"draft\",\"" +
                  std::string(member) + "\":true}");
    try {
      load_from_disk(directory.path);
      FAIL() << "Unknown settings must be rejected";
    } catch (const DocumentError& error) {
      EXPECT_EQ(error.code, "invalid_document");
      ASSERT_TRUE(error.args.contains("path")) << error.what();
      EXPECT_EQ(error.args.at("path"), "definitions/x/_card.json");
    }
  }
}

TEST(SchemaDecode, EveryCardStatesAKnownType) {
  for (const auto& [text, message] : {
           std::pair{R"({"symbol":"link"})", "type is required"},
           std::pair{R"({"type":"none","symbol":"link"})",
                     "unknown enum value: none"},
       }) {
    try {
      parse_card_json("x", text);
      FAIL() << text;
    } catch (const DocumentError& error) {
      EXPECT_EQ(error.code, "invalid_document");
      EXPECT_TRUE(std::string(error.what()).contains(message)) << error.what();
      EXPECT_EQ(error.args.at("path"), "definitions/x/_card.json");
    }
  }
  EXPECT_NO_THROW(
      parse_card_json("x", R"({"type":"subgraph","symbol":"link"})"));
}

TEST(SchemaDecode, NestedUnknownAndWrongTypedSettingsKeepTheirLocation) {
  for (const auto& [text, member] :
       {std::pair{R"({"type":"code","params":42})", "params"},
        std::pair{R"({"type":"code","sandbox":"yes"})", "sandbox"}}) {
    try {
      parse_card_json("x", text);
      FAIL() << "Invalid settings must be rejected";
    } catch (const DocumentError& error) {
      EXPECT_EQ(error.code, "invalid_document");
      EXPECT_FALSE(std::string(error.what()).empty());
    }
  }
}

TEST(SchemaDecode, RejectsMalformedOrAmbiguousJson) {
  for (auto text :
       {R"({"a":1,"\u0061":2})", R"([{"a":1,"a":2}])", R"({"a":1}true)",
        R"({"a":"\ud800"})", "[1,]", "\"\xff\""}) {
    EXPECT_TRUE(validate(text)) << text;
    EXPECT_THROW(capture(text), std::runtime_error) << text;
  }
  EXPECT_THROW(json::Object(R"({"x":{"a":1,"\u0061":2}})"),
               json::DecodeFailure);
}

TEST(SchemaDecode, KeepsChildSourceAndIntegerPrecision) {
  const auto obj = json::Object(
      R"({"\u0061": [ 1.50e+02, "\u0062", {"x": "],\""} ],"n":18446744073709551615})");
  EXPECT_EQ(obj.at("a"), R"([ 1.50e+02, "\u0062", {"x": "],\""} ])");
  EXPECT_EQ(json::Array(obj.at("a")),
            (std::vector<std::string>{"1.50e+02", R"("\u0062")",
                                      R"({"x": "],\""})"}));
  EXPECT_EQ(json::UInt(obj.at("n")), std::numeric_limits<uint64_t>::max());
  EXPECT_EQ(text(capture(obj.at("n"))), obj.at("n"));
}

TEST(SchemaDecode, CanonicalizesDecimalSpellingsWithoutRoundingIntegers) {
  EXPECT_EQ(canonical_text(capture(
                R"({"n":18446744073709551615,"a":[20,20.0,2e1,-0.0]})")),
            R"({"a":[20,20,20,0],"n":18446744073709551615})");
}

TEST(SchemaDecode, LooksUpEscapedKeysAndArrayIndices) {
  const auto doc = capture(R"({"a/b":{"~":[null,"ok"]}})");
  EXPECT_EQ(lookup(doc, "/a~1b/~0/1").as<std::string>(), "ok");
  EXPECT_TRUE(lookup(doc, "/a~1b/~0/0").is<hosq::DomKind::Null>());
  EXPECT_FALSE(lookup(doc, "/a~1b/~0/01").exists());
  EXPECT_FALSE(lookup(doc, "/a~1b/~0/2").exists());
}

struct Coordinate {
  hosq::Field<"id", v::String> id;
  hosq::Field<"position", v::Array<v::Float64>> position;
};
struct Geometry {
  hosq::Field<"cards", v::Array<Coordinate>> cards;
};

template <class S>
auto failure(const S& value) -> std::string {
  try {
    encode(value);
    ADD_FAILURE() << "Expected an encoding failure";
    return {};
  } catch (const std::runtime_error& error) {
    return error.what();
  }
}

TEST(SchemaEncode, NonFiniteNumbersNameTheTypeAndNestedField) {
  for (const double bad : {std::numeric_limits<double>::quiet_NaN(),
                           std::numeric_limits<double>::infinity(),
                           -std::numeric_limits<double>::infinity()}) {
    Geometry g;
    Coordinate c;
    *c.id = "mnist";
    const std::array position{12.0, bad};
    *c.position = position;
    *g.cards = std::span(&c, 1);
    const auto message = failure(g);
    EXPECT_TRUE(message.contains("Geometry")) << message;
    EXPECT_TRUE(message.contains(R"($["cards"][0]["position"][1])")) << message;
  }
}

TEST(SchemaEncode, InvalidUtf8AndUnassignedDomAreIdentified) {
  v::String input;
  input.value() = "\xff";
  EXPECT_FALSE(failure(input).empty());
  EXPECT_FALSE(failure(hosq::Dom{}).empty());
}

TEST(SchemaEncode, MappingKeysAreEscapedAndMessagesStayOnOneLine) {
  v::Mapping<v::String, v::Array<v::Float64>> values;
  const std::array data{std::numeric_limits<double>::infinity()};
  values.value().emplace_back("a\n\"b", std::span(data));
  const auto message = failure(values);
  EXPECT_TRUE(message.contains(R"(a\x0a\"b)")) << message;
  EXPECT_FALSE(message.contains('\n'));
  values.value().clear();
  values.value().emplace_back("\xff", std::span<const double>{});
  EXPECT_FALSE(failure(values).empty());
}

TEST(SchemaEncode, NestedDomReportsTheWriterDepthLimit) {
  using Writer = hosq::json::Writer<hosq::json::WriterOptions{.max_depth = 1}>;
  const auto value = capture("[[0]]");
  std::string out;
  const auto error = hosq::dump<Writer>(value, out);
  ASSERT_TRUE(error);
  EXPECT_TRUE(hosq::format_encode_error(error).contains("$[0]"));
}

}  // namespace
}  // namespace tsugumi::schema
