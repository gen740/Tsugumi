#include "history_terminal.hh"

#include <algorithm>

#include "tsugumi/util/text.hh"

namespace tsugumi {
namespace {
// Terminal offsets reserve four bytes per Unicode scalar. A redraw can change
// a glyph's UTF-8 width without changing its position or moving later pages.
constexpr uint64_t kTerminalCellBytes = 4;
constexpr uint64_t kTerminalTileCells = 4096;

struct TerminalPosition {
  uint64_t end = 0;
  uint64_t cursor = 0;
  uint64_t line_start = 0;
  uint64_t newlines = 0;
  uint64_t redrawn_at = 0;
};

auto terminal_position(sql::Db& db, const TerminalScope& scope)
    -> TerminalPosition {
  auto select = db.prepare(
      "SELECT end_cell,cursor,line_start,newlines,redrawn_at FROM "
      "log_terminal_ends "
      "WHERE run_id=?1 AND card=?2 AND invocation=?3 AND stream=?4");
  return scope.bind(select).step()
             ? TerminalPosition{select.u64(0), select.u64(1), select.u64(2),
                                select.u64(3), select.u64(4)}
             : TerminalPosition{};
}

auto utf8_prefix(std::string_view data, uint64_t cells)
    -> std::pair<size_t, uint64_t> {
  size_t i = 0;
  uint64_t count = 0;
  for (; i < data.size(); ++i) {
    if (text::is_utf8_continuation(data[i])) continue;
    if (count == cells) break;
    ++count;
  }
  return {i, count};
}

struct TerminalTile {
  uint64_t line;
  bool starts_line;
  std::string data;

  auto write(uint64_t column, std::string_view part, uint64_t cells,
             bool append) -> void {
    if (append) {
      data.append(part);
      return;
    }
    const auto start = utf8_prefix(data, column).first;
    const auto replaced =
        utf8_prefix(std::string_view(data).substr(start), cells).first;
    data.replace(start, replaced, part);
  }
};

auto render_terminal(TerminalPosition& pos, std::string_view input,
                     uint64_t raw_end, auto&& write_tile) -> void {
  auto write = [&](std::string_view bytes) {
    while (!bytes.empty()) {
      const auto column = pos.cursor % kTerminalTileCells;
      const auto [length, cells] =
          utf8_prefix(bytes, kTerminalTileCells - column);
      const auto part = bytes.substr(0, length);
      write_tile(pos, part, cells);
      if (pos.cursor < pos.end) pos.redrawn_at = raw_end;
      pos.cursor += cells;
      pos.end = std::max(pos.end, pos.cursor);
      const auto lf = part.rfind('\n');
      if (lf != std::string_view::npos) {
        pos.newlines += std::ranges::count(part, '\n');
        pos.line_start =
            pos.cursor - utf8_prefix(part.substr(lf + 1), cells).second;
      }
      bytes.remove_prefix(length);
    }
  };
  while (!input.empty()) {
    if (input.front() == '\r') {
      pos.cursor = pos.line_start;
      input.remove_prefix(1);
    } else if (input.front() == '\n' && pos.cursor < pos.end) {
      pos.cursor = pos.end;
      write(input.substr(0, 1));
      input.remove_prefix(1);
    } else {
      const auto mark =
          pos.cursor < pos.end ? input.find_first_of("\r\n") : input.find('\r');
      const auto count = std::min(input.size(), mark);
      write(input.substr(0, count));
      input.remove_prefix(count);
    }
  }
}

auto terminal_page(const TerminalPosition& pos, LogRead out, uint64_t offset,
                   bool tail, uint64_t limit, std::optional<uint64_t> before,
                   std::optional<uint64_t> since) -> LogRead {
  out.raw_size = out.size;
  out.size = pos.end * kTerminalCellBytes;
  out.reset = since && pos.redrawn_at > *since;
  tail = tail || out.reset;
  uint64_t edge = tail ? out.size : before.value_or(offset);
  if (edge > out.size || edge % kTerminalCellBytes != 0)
    throw Failed(FailureKind::invalid_range, "invalid terminal log position");
  limit -= limit % kTerminalCellBytes;
  if (tail || before) offset = edge > limit ? edge - limit : 0;
  const auto stop = tail || before ? edge : std::min(out.size, offset + limit);
  out.offset = offset;
  out.next_offset = stop;
  out.line_number = pos.newlines + 1;
  out.starts_line = pos.line_start * kTerminalCellBytes == offset;
  out.truncated = ((tail || before) && offset > 0) || stop < out.size;
  return out;
}

auto read_terminal_tiles(LogRead out, auto&& read_tiles) -> LogRead {
  if (out.offset == out.next_offset) return out;
  const auto begin = out.offset / kTerminalCellBytes;
  const auto end = out.next_offset / kTerminalCellBytes;
  auto cursor = begin;
  read_tiles(
      begin / kTerminalTileCells, (end - 1) / kTerminalTileCells,
      [&](uint64_t number, const TerminalTile& tile) {
        if (number != cursor / kTerminalTileCells)
          throw Failed(FailureKind::persistence_failed,
                       "discontinuous terminal log tiles");
        const auto& data = tile.data;
        const auto column = cursor % kTerminalTileCells;
        const auto start = utf8_prefix(data, column).first;
        if (cursor == begin) {
          out.line_number =
              tile.line + std::count(data.begin(), data.begin() + start, '\n');
          out.starts_line = column == 0 ? tile.starts_line
                                        : start > 0 && data[start - 1] == '\n';
        }
        const auto count = std::min(end - cursor, kTerminalTileCells - column);
        const auto [length, cells] =
            utf8_prefix(std::string_view(data).substr(start), count);
        out.text.append(data, start, length);
        cursor += cells;
      });
  if (cursor != end)
    throw Failed(FailureKind::persistence_failed,
                 "discontinuous terminal log tiles");
  return out;
}
}  // namespace

auto TerminalScope::bind(sql::Stmt& stmt) const -> sql::Stmt& {
  return stmt.bind(1, run).bind(2, card).bind(3, invocation).bind(4, stream);
}

auto append_terminal(sql::Db& db, const TerminalScope& scope,
                     std::string_view input, uint64_t raw_end) -> void {
  auto pos = terminal_position(db, scope);
  auto select = db.prepare(
      "SELECT data,line,starts_line FROM log_terminal_tiles WHERE "
      "run_id=?1 AND card=?2 AND invocation=?3 AND stream=?4 AND tile=?5");
  auto save = db.prepare(
      "INSERT OR REPLACE INTO log_terminal_tiles VALUES(?,?,?,?,?,?,?,?)");
  std::optional<uint64_t> tile;
  TerminalTile current{};
  auto flush = [&] {
    if (!tile) return;
    scope.bind(save)
        .bind(5, *tile)
        .bind(6, current.line)
        .bind(7, current.starts_line)
        .bind_blob(8, current.data)
        .run();
    save.reset();
  };
  render_terminal(
      pos, input, raw_end,
      [&](const TerminalPosition& at, std::string_view part, uint64_t cells) {
        const auto number = at.cursor / kTerminalTileCells;
        if (tile != number) {
          flush();
          tile = number;
          if (scope.bind(select).bind(5, number).step())
            current = {select.u64(1), select.i64(2) != 0, select.blob(0)};
          else
            current = {at.newlines + 1, at.cursor == at.line_start, {}};
          select.reset();
        }
        current.write(at.cursor % kTerminalTileCells, part, cells,
                      at.cursor == at.end);
      });
  flush();
  auto update = db.prepare(
      "INSERT OR REPLACE INTO log_terminal_ends VALUES(?,?,?,?,?,?,?,?,?)");
  scope.bind(update)
      .bind(5, pos.end)
      .bind(6, pos.cursor)
      .bind(7, pos.line_start)
      .bind(8, pos.newlines)
      .bind(9, pos.redrawn_at)
      .run();
}

auto read_terminal(sql::Db& db, const TerminalScope& scope, LogRead out,
                   uint64_t offset, bool tail, uint64_t limit,
                   std::optional<uint64_t> before,
                   std::optional<uint64_t> since) -> LogRead {
  out = terminal_page(terminal_position(db, scope), std::move(out), offset,
                      tail, limit, before, since);
  return read_terminal_tiles(
      std::move(out), [&](uint64_t first, uint64_t last, auto emit) {
        auto rows = db.prepare(
            "SELECT tile,line,starts_line,data FROM log_terminal_tiles WHERE "
            "run_id=?1 AND card=?2 AND invocation=?3 AND stream=?4 AND tile "
            "BETWEEN "
            "?5 AND ?6 ORDER BY tile");
        scope.bind(rows).bind(5, first).bind(6, last);
        while (rows.step())
          emit(rows.u64(0),
               TerminalTile{rows.u64(1), rows.i64(2) != 0, rows.blob(3)});
      });
}

auto read_journal_terminal(sql::Stmt& rows,
                           const std::function<void(sql::Stmt&)>& bind,
                           LogRead out, uint64_t offset, bool tail,
                           uint64_t limit, std::optional<uint64_t> before,
                           std::optional<uint64_t> since) -> LogRead {
  // Measure first so even a tail page needs memory only for its tiles and
  // one raw append. Remote journal entries may redraw earlier cells.
  auto replay = [&](auto&& write_tile) {
    bind(rows);
    TerminalPosition pos;
    uint64_t raw_end = 0;
    std::string entry;
    while (rows.step()) {
      if (rows.u64(0) != raw_end)
        throw Failed(FailureKind::persistence_failed,
                     "discontinuous journal chunks");
      auto chunk = rows.blob(1);
      raw_end += chunk.size();
      if (entry.empty() && !rows.i64(2)) {
        render_terminal(pos, chunk, raw_end, write_tile);
      } else {
        entry += chunk;
        if (rows.i64(2)) continue;
        render_terminal(pos, entry, raw_end, write_tile);
        entry.clear();
      }
    }
    if (!entry.empty())
      throw Failed(FailureKind::persistence_failed, "incomplete journal entry");
    return pos;
  };
  const auto pos = replay([](const auto&, auto, auto) {});
  out = terminal_page(pos, std::move(out), offset, tail, limit, before, since);
  return read_terminal_tiles(
      std::move(out), [&](uint64_t first, uint64_t last, auto emit) {
        rows.reset();
        std::vector<TerminalTile> tiles(last - first + 1);
        replay([&](const TerminalPosition& at, std::string_view part,
                   uint64_t cells) {
          const auto number = at.cursor / kTerminalTileCells;
          if (number < first || number > last) return;
          auto& tile = tiles[number - first];
          if (tile.data.empty()) {
            tile.line = at.newlines + 1;
            tile.starts_line = at.cursor == at.line_start;
          }
          tile.write(at.cursor % kTerminalTileCells, part, cells,
                     at.cursor == at.end);
        });
        for (auto number = first; number <= last; ++number)
          emit(number, tiles[number - first]);
      });
}
}  // namespace tsugumi
