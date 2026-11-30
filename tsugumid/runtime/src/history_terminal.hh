#pragma once

#include <functional>

#include "history.hh"

namespace tsugumi {
struct TerminalScope {
  std::string_view run, card;
  uint64_t invocation;
  int stream;

  auto bind(sql::Stmt& stmt) const -> sql::Stmt&;
};

auto append_terminal(sql::Db& db, const TerminalScope& scope,
                     std::string_view input, uint64_t raw_end) -> void;
auto read_terminal(sql::Db& db, const TerminalScope& scope, LogRead out,
                   uint64_t offset, bool tail, uint64_t limit,
                   std::optional<uint64_t> before,
                   std::optional<uint64_t> since) -> LogRead;
auto read_journal_terminal(sql::Stmt& rows,
                           const std::function<void(sql::Stmt&)>& bind,
                           LogRead out, uint64_t offset, bool tail,
                           uint64_t limit, std::optional<uint64_t> before,
                           std::optional<uint64_t> since) -> LogRead;
}  // namespace tsugumi
