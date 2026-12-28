// The build plan shared by the Card evaluator and execution hosts.
#pragma once

#include "tsugumi/util/json_schema.hh"

namespace tsugumi::schema {

struct CardView {
  hosq::Field<"blob", v::String> blob;
  hosq::Field<"name", v::String> name;
  hosq::Field<"type", v::String> type;
};

struct CardPlan {
  hosq::Field<"runs", v::Array<v::String>> runs;
  hosq::Field<"views", v::Array<CardView>> views;
  hosq::Optional<"worker", v::String> worker;
};

}  // namespace tsugumi::schema
