// Small integer keys of the run history database. Per-invocation tables refer
// to a run by `runs.seq` and to a Card by its index in that run's `run_cards`
// list instead of repeating the run ID and Card path text in every row. A
// Card index means something only together with its run: across runs Cards
// are added, removed and renamed. Requests still name runs by their ID and
// Cards by their path.
#pragma once

#include <cstdint>
#include <string>

#include "tsugumi/util/sqlite.hh"

namespace tsugumi::history_keys {

// SQL for the integer key of the run ID bound to `?R` (NULL when unknown).
#define TSUGUMI_RUN_KEY(r) "(SELECT seq FROM runs WHERE run_id=?" #r ")"
// SQL for the index of the Card path bound to `?C` in the run whose ID is
// bound to `?R` (NULL when the run has no such Card).
#define TSUGUMI_CARD_KEY(r, c)                                    \
  "(SELECT card FROM run_cards WHERE run=" TSUGUMI_RUN_KEY(r) \
  " AND path=?" #c ")"

// The run's key; a run is recorded before anything that refers to it.
inline auto run(sql::Db& db, const std::string& run_id) -> int64_t {
  auto st = db.prepare_cached("SELECT seq FROM runs WHERE run_id=?");
  if (!st.bind(1, run_id).step())
    throw sql::Error("no recorded run " + run_id);
  return st.i64(0);
}

// The Card's index in the run, added to the run's Card list when the Card
// first appears in one of the run's records. Index 0 stands for no Card
// (the run's own log scope) and has no row.
inline auto card(sql::Db& db, int64_t run, const std::string& path)
    -> int64_t {
  if (path.empty()) return 0;
  auto st =
      db.prepare_cached("SELECT card FROM run_cards WHERE run=? AND path=?");
  if (st.bind(1, run).bind(2, path).step()) return st.i64(0);
  auto insert = db.prepare_cached(
      "INSERT INTO run_cards(run, card, path) SELECT ?1, "
      "coalesce(max(card), 0) + 1, ?2 FROM run_cards WHERE run=?1 "
      "RETURNING card");
  if (!insert.bind(1, run).bind(2, path).step())
    throw sql::Error("cannot index Card path");
  return insert.i64(0);
}

// The Card path of an index in a run.
inline auto card_path(sql::Db& db, int64_t run, int64_t card) -> std::string {
  if (card == 0) return {};
  auto st = db.prepare("SELECT path FROM run_cards WHERE run=? AND card=?");
  if (!st.bind(1, run).bind(2, card).step())
    throw sql::Error("unknown Card index");
  return st.text(0);
}

}  // namespace tsugumi::history_keys
