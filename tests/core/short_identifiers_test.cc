#include <gtest/gtest.h>

#include "host/agent_policy.hh"
#include "host/identifiers.hh"
#include "tsugumi/util/crypto.hh"

namespace tsugumi {
namespace {
TEST(ShortIdentifiers,
     ReservationsRetryForcedCollisionsAndOutliveDeletedObjects) {
  sql::Db db(":memory:");
  db.exec(
      "CREATE TABLE identifiers(scope TEXT, id TEXT, PRIMARY KEY(scope,id))");
  EXPECT_EQ(host::AllocateId(db, "conversation", [] { return "abcdef"; }),
            "abcdef");
  int attempts = 0;
  const auto generate = [&] { return attempts++ == 0 ? "abcdef" : "234567"; };
  EXPECT_EQ(host::AllocateId(db, "conversation", generate), "234567");
  EXPECT_EQ(host::AllocateId(db, "another-scope", [] { return "abcdef"; }),
            "abcdef");
}

TEST(ShortIdentifiers, OrdinalsCheckOccupiedReferencesAndReserveAcrossClients) {
  sql::Db db(":memory:");
  db.exec(
      "CREATE TABLE identifiers(scope TEXT, id TEXT, PRIMARY KEY(scope,id))");
  EXPECT_EQ(
      host::ReserveOrdinal(db, "project:note", "note-", {"note-1", "note-3"}),
      "note-4");
  EXPECT_EQ(host::ReserveOrdinal(db, "project:note", "note-", {}), "note-5");
  EXPECT_EQ(host::ReserveOrdinal(db, "project:comment:a", "", {}), "1");
  EXPECT_EQ(host::ReserveOrdinal(db, "project:comment:b", "", {}), "1");
  EXPECT_EQ(host::ReserveOrdinal(db, "project:comment:a", "", {"2"}), "3");
}

TEST(ShortIdentifiers, RejectsUnsafeOrAmbiguousRunIdentifiers) {
  const auto id = crypto::uuid4();
  EXPECT_TRUE(crypto::is_run_id(id));
  for (const auto* invalid :
       {"", "12", "../1", "1/2", "aabbccdd", "AABBCCDD-0000-4000-8000-000000000000",
        "aabbccdd-0000-4000-8000-00000000000/"})
    EXPECT_FALSE(crypto::is_run_id(invalid)) << invalid;
}

TEST(ShortIdentifiers, ModelMetadataPreservesIntegrityContentAndGitPrefixes) {
  namespace j = ::tsugumi::json;
  const std::string digest(64, 'a'), commit(40, 'b');
  const auto run = crypto::uuid4(), artifact = crypto::uuid4();
  const auto raw =
      j::Encode(j::Members{{"hash", j::Quote(digest)},
                           {"source_hash", j::Quote(digest)},
                           {"bytes", j::Quote(digest)},
                           {"commit", j::Quote(commit)},
                           {"run_id", j::Quote(run)},
                           {"artifact_id", j::Quote(artifact)}});
  const auto result = j::Object(host::AgentReferences(raw));
  EXPECT_EQ(j::Text(result, "hash"), digest);
  EXPECT_EQ(j::Text(result, "source_hash"), digest);
  EXPECT_EQ(j::Text(result, "bytes"), digest);
  EXPECT_EQ(j::Text(result, "commit"), commit.substr(0, 12));
  EXPECT_EQ(j::Text(result, "run_id"), run);
  EXPECT_EQ(j::Text(result, "artifact_id"), artifact);
}
}  // namespace
}  // namespace tsugumi
