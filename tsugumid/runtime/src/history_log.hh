#pragma once

#include "history.hh"

namespace tsugumi::history_log {
auto seal(sql::Db& db, const std::string& run) -> void;
auto initialize(sql::Db& db) -> void;
auto append(sql::Db& db, const std::string& run, const CardPath& card,
            uint64_t invocation, LogStream stream, const std::string& text)
    -> std::vector<LogEnd>;
auto page(sql::Db& db, const std::string& run,
          const std::optional<CardPath>& card,
          std::optional<uint64_t> invocation, LogStream stream, uint64_t offset,
          bool tail, uint64_t limit, std::optional<uint64_t> before,
          bool terminal, std::optional<uint64_t> since, LogRead out) -> LogRead;
}  // namespace tsugumi::history_log
