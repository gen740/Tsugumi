#include "history_log.hh"

#include <zstd.h>

#include <algorithm>
#include <array>
#include <limits>
#include <ranges>

#include "history_files.hh"
#include "history_keys.hh"
#include "history_zstd.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/text.hh"

namespace tsugumi::history_log {
namespace {
constexpr size_t kFrameText = 64 * 1024;
constexpr auto kBrokenIndex = "broken history log index";

[[noreturn]] auto broken() -> void {
  throw sql::Error(kBrokenIndex);
}

auto log_path(const std::string& run, LogStream stream) -> std::string {
  const auto prefix = "runs/" + run + "/logs/";
  switch (stream) {
    case LogStream::output:
      return prefix + "output.log";
    case LogStream::journal:
      return prefix + "journal.log";
    case LogStream::build:
      return prefix + "build.log";
    default:
      throw sql::Error("unknown history log stream");
  }
}

auto number(std::string& out, uint64_t value) -> void {
  while (value >= 128) {
    out.push_back(static_cast<char>(128 | (value & 127)));
    value >>= 7;
  }
  out.push_back(static_cast<char>(value));
}

auto number(std::string_view& in) -> uint64_t {
  uint64_t result = 0;
  for (unsigned shift = 0; shift < 64 && !in.empty(); shift += 7) {
    const auto byte = static_cast<uint8_t>(in.front());
    in.remove_prefix(1);
    if (shift == 63 && byte > 1) broken();
    result |= uint64_t(byte & 127) << shift;
    if (byte < 128) return result;
  }
  broken();
}

auto take(std::string_view& in, uint64_t count) -> std::string_view {
  if (count > in.size()) broken();
  const auto result = in.substr(0, count);
  in.remove_prefix(count);
  return result;
}

// The terminal layout depends only on scalar counts, LF and CR. Index their
// runs so even a cold terminal tail can skip text outside its rendered page.
auto shape(std::string_view text) -> std::string {
  std::string out;
  unsigned previous = 0;
  uint64_t count = 0;
  for (const unsigned char c : text) {
    if (text::is_utf8_continuation(c)) continue;
    const unsigned kind = c == '\r' ? 1 : c == '\n' ? 2 : 0;
    if (kind != previous && count) {
      number(out, ((count - 1) << 2) | previous);
      count = 0;
    }
    previous = kind;
    ++count;
  }
  if (count) number(out, ((count - 1) << 2) | previous);
  return out;
}

auto header(std::string_view card, uint64_t inv, std::string_view text,
            uint64_t remaining) -> std::string {
  std::string out;
  number(out, card.size());
  out += card;
  number(out, inv);
  number(out, static_cast<uint64_t>(text.size()));
  number(out, static_cast<uint64_t>(std::ranges::count(text, '\n')));
  number(out, remaining);
  const auto leading = std::ranges::find_if_not(text, text::is_utf8_continuation);
  number(out, leading - text.begin());
  const auto layout = shape(text);
  number(out, layout.size());
  out += layout;
  return out;
}

// A skippable header precedes each block. The directory contains one header
// per append (or append fragment), in writer order.
auto envelope(std::string_view headers) -> std::string {
  if (headers.size() > UINT32_MAX) broken();
  std::string result("\x50\x2a\x4d\x18", 4);
  for (unsigned shift = 0; shift < 32; shift += 8)
    result.push_back(static_cast<char>(headers.size() >> shift));
  result += headers;
  return result;
}
auto header_size(std::string_view prefix) -> uint32_t {
  if (prefix.size() != 8 || !prefix.starts_with("\x50\x2a\x4d\x18")) broken();
  uint32_t length = 0;
  for (unsigned i = 0; i < 4; ++i)
    length |= uint32_t(static_cast<uint8_t>(prefix[4 + i])) << (8 * i);
  return length;
}

struct Frame {
  std::string path;
  uint64_t start, offset, packed, plain;
  bool compressed;
};
struct Part {
  uint64_t global, start, size, lf_before, scalar_start, leading;
};
struct Glyphs {
  uint64_t scalar, count;
};
struct Scope {
  std::vector<Frame> frames;
  std::vector<Part> parts;
  uint64_t bytes = 0, lfs = 0;
  // Part addresses stay valid as the raw tail becomes a sealed frame.
  uint64_t indexed = 0, closed_end = 0, closed_text = 0;
  size_t closed_frames = 0;
  std::string tail_path;
  uint64_t tail_size = 0, tail_text = 0;
  // Non-overlapping spans of the final terminal screen, in scalar cells.
  std::map<uint64_t, Glyphs> screen;
  uint64_t scalars = 0, line_start = 0;
  uint64_t cursor = 0, cells = 0, redrawn_at = 0;

  auto split(uint64_t at) -> void {
    if (!at || at >= cells) return;
    auto it = std::prev(screen.upper_bound(at));
    const auto delta = at - it->first;
    if (!delta) return;
    auto& left = it->second;
    screen.emplace(at, Glyphs{left.scalar + delta, left.count - delta});
    left.count = delta;
  }

  auto put(uint64_t scalar, uint64_t count, uint64_t end) -> void {
    if (cursor < cells) {
      redrawn_at = end;
      split(cursor);
      split(cursor + count);
      screen.erase(screen.lower_bound(cursor),
                   screen.lower_bound(cursor + count));
    }
    auto it = screen.emplace(cursor, Glyphs{scalar, count}).first;
    if (it != screen.begin()) {
      auto prior = std::prev(it);
      auto& g = prior->second;
      if (prior->first + g.count == cursor && g.scalar + g.count == scalar) {
        g.count += count;
        screen.erase(it);
      }
    }
    cursor += count;
    cells = std::max(cells, cursor);
  }

  auto layout(std::string_view shapes, uint64_t end, uint64_t byte_count)
      -> void {
    const auto first = scalars;
    while (!shapes.empty()) {
      const auto code = number(shapes);
      const auto kind = code & 3, count = (code >> 2) + 1;
      if (kind > 2 || count > byte_count - (scalars - first)) broken();
      if (kind == 1)
        cursor = line_start;
      else {
        if (kind == 2) cursor = cells;
        put(scalars, count, end);
        if (kind == 2) line_start = cursor;
      }
      scalars += count;
    }
  }
};

auto index_headers(Scope& scope, Frame frame, std::string_view headers,
                   const std::optional<std::string>& card,
                   std::optional<uint64_t> invocation, bool terminal)
    -> uint64_t {
  uint64_t within = 0, newlines = 0;

  while (!headers.empty()) {
    const auto id = take(headers, number(headers));
    const auto inv = number(headers);
    const auto size = number(headers);
    const auto lf = number(headers);
    const auto remaining = number(headers);
    const auto leading = number(headers);
    const auto layout = take(headers, number(headers));
    if (!size || size > frame.plain - within || lf > size || leading > size ||
        leading > 3)
      broken();
    const auto global = frame.start + within;
    if (global >= scope.indexed && (!card || id == *card) &&
        (!invocation || inv == *invocation)) {
      scope.parts.push_back(
          {global, scope.bytes, size, scope.lfs, scope.scalars, leading});
      if (terminal) scope.layout(layout, scope.bytes + size + remaining, size);
      scope.bytes += size;
      scope.lfs += lf;
    }
    within += size;
    newlines += lf;
  }
  if (within != frame.plain) broken();
  scope.indexed = std::max(scope.indexed, frame.start + within);
  scope.frames.push_back(std::move(frame));
  return newlines;
}

struct PageReader {
  sql::Db& db;
  const Scope& scope;
  size_t current = SIZE_MAX;
  std::string decoded;

  auto part_at(uint64_t at) const {
    return std::prev(
        std::ranges::upper_bound(scope.parts, at, {}, &Part::start));
  }
  auto bytes(const Part& part) -> std::string_view {
    const auto frame = std::prev(
        std::ranges::upper_bound(scope.frames, part.global, {}, &Frame::start));
    const auto index = static_cast<size_t>(frame - scope.frames.begin());
    if (current != index) {
      const auto& f = *frame;
      auto packed = history_files::read(db, f.path, f.offset + f.packed,
                                        f.offset, f.packed);
      decoded = f.compressed
                    ? history_zstd::decompress(packed, f.plain, kBrokenIndex)
                    : std::move(packed);
      current = index;
    }
    return std::string_view(decoded).substr(part.global - frame->start,
                                            part.size);
  }
  auto range(uint64_t at, uint64_t count) -> std::string {
    std::string out;
    if (!count) return out;
    for (auto it = part_at(at); count; ++it) {
      if (it == scope.parts.end()) broken();
      const auto skip = at - it->start;
      const auto n = std::min(count, it->size - skip);
      out += bytes(*it).substr(skip, n);
      at += n;
      count -= n;
    }
    return out;
  }
  auto raw_position(uint64_t cell) -> uint64_t {
    if (cell == scope.scalars) return scope.bytes;
    auto it = std::prev(
        std::ranges::upper_bound(scope.parts, cell, {}, &Part::scalar_start));
    auto skip = cell - it->scalar_start;
    if (!skip) return it->start + it->leading;
    const auto data = bytes(*it);
    for (size_t i = 0; i < data.size(); ++i)
      if (!text::is_utf8_continuation(data[i]) && !skip--)
        return it->start + i;
    broken();
  }
  auto line(uint64_t at) -> uint64_t {
    if (at == scope.bytes) return scope.lfs + 1;
    const auto it = part_at(at);
    return it->lf_before + 1 +
           std::ranges::count(bytes(*it).substr(0, at - it->start), '\n');
  }
};

auto store_frame(sql::Db& db, const std::string& run, LogStream stream,
                 std::string_view headers, std::string_view text) -> void {
  std::string directory;
  number(directory, headers.size());
  directory += history_zstd::compress(headers, 3);
  auto bytes = envelope(directory);
  const uint64_t prefix = bytes.size();
  bytes += history_zstd::compress(text, 3);
  const auto offset =
      history_files::append(db, log_path(run, stream), bytes);
  db.prepare("INSERT INTO log_frames VALUES(?,?,?,?,?,?,?)")
      .bind(1, history_keys::run(db, run))
      .bind(2, static_cast<int>(stream))
      .bind(3, offset)
      .bind(4, prefix)
      .bind(5, static_cast<uint64_t>(bytes.size()) - prefix)
      .bind(6, static_cast<uint64_t>(text.size()))
      .bind(7, static_cast<uint64_t>(std::ranges::count(text, '\n')))
      .run();
}

struct Tail {
  std::string path;
  uint64_t plain = 0, size = 0;
};

// A tail generation is named by a UUID, kept as its 16 bytes.
auto tail_path(const std::string& run, LogStream stream,
               std::string_view uuid) -> std::string {
  return log_path(run, stream) + ".partial-" + std::string(uuid);
}

auto read_tail(sql::Db& db, const std::string& run, LogStream stream,
               const sql::Stmt& row) -> Tail {
  if (!row.u64(1) || row.u64(1) >= kFrameText) broken();
  const auto path =
      tail_path(run, stream, history_files::uuid_text(row.blob(0)));
  const auto size = history_files::size(db, path);
  if (!size) broken();
  return {path, row.u64(1), *size};
}

auto active_tail(sql::Db& db, const std::string& run, LogStream stream)
    -> Tail {
  auto row = db.prepare_cached(
      "SELECT tail,plain FROM log_tails WHERE run=" TSUGUMI_RUN_KEY(
          1) " AND stream=?2");
  if (!row.bind(1, run).bind(2, static_cast<int>(stream)).step()) return {};
  return read_tail(db, run, stream, row);
}

// Tail records are append-only. Publishing a sealed frame retires the old
// tail generation; a reader's snapshot always addresses one representation.
auto visit_tail(sql::Db& db, const Tail& tail, uint64_t from,
                uint64_t text_before, auto visit) -> void {
  if (from == tail.size) return;
  const auto bytes = history_files::read(db, tail.path, tail.size, from);
  std::string_view rest(bytes);
  uint64_t total = text_before;
  while (!rest.empty()) {
    const auto h = take(rest, header_size(take(rest, 8)));
    auto fields = h;
    take(fields, number(fields));  // Card path
    number(fields);                // Invocation
    const auto size = number(fields);
    const auto at = tail.size - rest.size();
    const auto text = take(rest, size);
    total += size;
    visit(h, text, at);
  }
  if (total != tail.plain || total > kFrameText) broken();
}

auto close_tail(sql::Db& db, const std::string& run, LogStream stream,
                Tail& tail, std::string_view last_header = {},
                std::string_view last_text = {}) -> void {
  std::string headers, text;
  visit_tail(db, tail, 0, 0, [&](auto h, auto part, auto) {
    headers += h;
    text += part;
  });
  headers += last_header;
  text += last_text;
  if (text.empty()) return;
  store_frame(db, run, stream, headers, text);
  if (!tail.path.empty()) {
    db.prepare("DELETE FROM log_tails WHERE run=" TSUGUMI_RUN_KEY(1)
               " AND stream=?2")
        .bind(1, run)
        .bind(2, static_cast<int>(stream))
        .run();
    history_files::retire(db, tail.path);
    tail = {};
  }
}

auto advance(sql::Db& db, const std::string& run, LogStream stream,
             const std::string& card, uint64_t inv, std::string_view text)
    -> uint64_t {
  auto row = db.prepare(R"SQL(INSERT INTO log_ends VALUES(?,?,?,?,?,?)
    ON CONFLICT(run,stream,card,invocation) DO UPDATE SET
    bytes=bytes+excluded.bytes, lf=lf+excluded.lf RETURNING bytes)SQL");
  const auto key = history_keys::run(db, run);
  row.bind(1, key)
      .bind(2, static_cast<int>(stream))
      .bind(3, history_keys::card(db, key, card))
      .bind(4, inv)
      .bind(5, static_cast<uint64_t>(text.size()))
      .bind(6, static_cast<uint64_t>(std::ranges::count(text, '\n')));
  row.step();
  return row.u64(0);
}
}  // namespace

auto initialize(sql::Db& db) -> void {
  db.exec(R"SQL(
CREATE TABLE IF NOT EXISTS log_truncations(
  run INTEGER NOT NULL, card INTEGER NOT NULL, invocation INTEGER NOT NULL,
  limit_bytes INTEGER NOT NULL, PRIMARY KEY(run,card,invocation)) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS log_ends(
  run INTEGER NOT NULL, stream INTEGER NOT NULL, card INTEGER NOT NULL, invocation INTEGER NOT NULL,
  bytes INTEGER NOT NULL, lf INTEGER NOT NULL,
  PRIMARY KEY(run,stream,card,invocation)) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS log_tails(
  run INTEGER NOT NULL, stream INTEGER NOT NULL, tail BLOB NOT NULL, plain INTEGER NOT NULL,
  PRIMARY KEY(run,stream)) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS log_frames(
  run INTEGER NOT NULL, stream INTEGER NOT NULL, offset INTEGER NOT NULL, prefix INTEGER NOT NULL,
  packed INTEGER NOT NULL, plain INTEGER NOT NULL, lf INTEGER NOT NULL,
  PRIMARY KEY(run,stream,offset)) WITHOUT ROWID;
)SQL");
}

auto seal(sql::Db& db, const std::string& run) -> void {
  // Most invocations have no open streams. Finish the scan before close_tail
  // starts deleting rows from the same table.
  auto row = db.prepare_cached(
      "SELECT tail,plain,stream FROM log_tails WHERE run=" TSUGUMI_RUN_KEY(1));
  row.bind(1, run);
  std::vector<std::pair<LogStream, Tail>> tails;
  while (row.step()) {
    const auto stream = static_cast<LogStream>(row.i64(2));
    tails.emplace_back(stream, read_tail(db, run, stream, row));
  }
  for (auto& [stream, tail] : tails) close_tail(db, run, stream, tail);
}

auto append(sql::Db& db, const std::string& run, const CardPath& card,
            uint64_t invocation, LogStream stream, const std::string& text)
    -> std::vector<LogEnd> {
  const auto key = path_key(card);
  auto tail = active_tail(db, run, stream);
  std::string_view rest(text);
  while (!rest.empty()) {
    const size_t n = std::min<size_t>(rest.size(), kFrameText - tail.plain);
    const bool full = n == kFrameText - tail.plain;
    auto chunk = rest.substr(0, n);
    rest.remove_prefix(n);
    const auto h = header(key, invocation, chunk, rest.size());
    if (full)
      close_tail(db, run, stream, tail, h, chunk);
    else {
      if (tail.path.empty()) tail.path = tail_path(run, stream, crypto::uuid4());
      auto entry = envelope(h);
      entry += chunk;
      history_files::append(db, tail.path, entry);
      tail.size += entry.size();
      tail.plain += n;
      db.prepare(
            "INSERT INTO log_tails VALUES(?,?,?,?) ON CONFLICT(run,stream) "
            "DO UPDATE SET plain=excluded.plain")
          .bind(1, history_keys::run(db, run))
          .bind(2, static_cast<int>(stream))
          .bind_blob(3, history_files::uuid_bytes(tail.path.substr(
                            tail.path.size() - 36)))
          .bind(4, tail.plain)
          .run();
    }
  }
  std::vector<LogEnd> ends{
      {run, {}, {}, stream, advance(db, run, stream, "", 0, text)}};
  if (!card.empty()) {
    advance(db, run, stream, key, 0, text);
    ends.push_back({run, card, invocation, stream,
                    advance(db, run, stream, key, invocation, text)});
  }
  return ends;
}

namespace {
struct ScopeKey {
  std::string run;
  LogStream stream;
  std::optional<std::string> card;
  std::optional<uint64_t> inv;
  bool terminal;
  auto operator==(const ScopeKey&) const -> bool = default;
};

// Reader connections are leased exclusively. Keep the last requested scope
// on each connection and extend it up to the ends visible in this snapshot.
struct Cache {
  std::optional<ScopeKey> key;
  Scope scope;
};
auto reader_cache(sql::Db& db) -> Cache& {
  constexpr auto name = "tsugumi.history.log";
  auto* cache = static_cast<Cache*>(sqlite3_get_clientdata(db.get(), name));
  if (!cache) {
    cache = new Cache;
    if (sqlite3_set_clientdata(db.get(), name, cache, [](void* p) {
          delete static_cast<Cache*>(p);
        }) != SQLITE_OK)
      throw sql::Error("cannot attach history index to reader");
  }
  return *cache;
}

auto extend(sql::Db& db, Scope& scope, const ScopeKey& key,
            const std::string& path, uint64_t end, const Tail& pending)
    -> void {
  const auto& [run, stream, card, inv, terminal] = key;
  if (end != scope.closed_end) {
    scope.frames.resize(scope.closed_frames);
    scope.tail_path.clear();
    scope.tail_text = scope.tail_size = 0;
    auto frames = db.prepare(
        "SELECT offset,prefix,packed,plain,lf FROM log_frames WHERE run="
        TSUGUMI_RUN_KEY(1) " AND stream=?2 AND offset>=?3 ORDER BY offset");
    frames.bind(1, run)
        .bind(2, static_cast<int>(stream))
        .bind(3, scope.closed_end);

    while (frames.step()) {
      const auto start = frames.u64(0), prefix = frames.u64(1);
      const auto packed = frames.u64(2), plain = frames.u64(3);
      if (start != scope.closed_end || !plain || plain > kFrameText ||
          start > end || prefix > end - start || packed > end - start - prefix)
        broken();
      scope.closed_end = start + prefix + packed;
      const auto h =
          history_files::read(db, path, start + prefix + packed, start, prefix);
      if (prefix < 8 ||
          header_size(std::string_view(h).substr(0, 8)) != prefix - 8)
        broken();
      auto directory = std::string_view(h).substr(8);
      const auto size = number(directory);
      if (ZSTD_getFrameContentSize(directory.data(), directory.size()) != size)
        broken();
      const auto headers =
          history_zstd::decompress(directory, size, kBrokenIndex);
      const auto lf = index_headers(
          scope, {path, scope.closed_text, start + prefix, packed, plain, true},
          headers, key.card, key.inv, key.terminal);
      if (lf != frames.u64(4)) broken();
      scope.closed_text += plain;
    }
    if (scope.closed_end != end) broken();
    scope.closed_frames = scope.frames.size();
  }
  uint64_t global = scope.closed_text + scope.tail_text;
  visit_tail(db, pending, scope.tail_size, scope.tail_text,
             [&](auto headers, auto text, auto at) {
               index_headers(
                   scope,
                   {pending.path, global, at, text.size(), text.size(), false},
                   headers, card, inv, terminal);
               global += text.size();
             });
  scope.tail_path = pending.path;
  scope.tail_text = pending.plain;
  scope.tail_size = pending.size;
}

auto indexed_scope(sql::Db& db, ScopeKey key) -> const Scope& {
  auto& cache = reader_cache(db);
  const auto path = log_path(key.run, key.stream);
  const uint64_t end = history_files::size(db, path).value_or(0);
  const auto pending = active_tail(db, key.run, key.stream);
  auto& scope = cache.scope;
  if (cache.key != key || end < scope.closed_end ||
      (end == scope.closed_end &&
       (pending.path != scope.tail_path || pending.size < scope.tail_size))) {
    scope = {};
    cache.key = key;
  }
  try {
    extend(db, scope, key, path, end, pending);
    auto totals = db.prepare(
        "SELECT bytes,lf FROM log_ends WHERE run=" TSUGUMI_RUN_KEY(1)
        " AND stream=?2 AND card=coalesce(" TSUGUMI_CARD_KEY(1, 3)
        ", iif(?3='', 0, NULL)) AND invocation=?4");
    totals.bind(1, key.run)
        .bind(2, static_cast<int>(key.stream))
        .bind(3, key.card.value_or(""))
        .bind(4, key.inv.value_or(0));
    const bool exists = totals.step();
    if (scope.bytes != (exists ? totals.u64(0) : 0) ||
        scope.lfs != (exists ? totals.u64(1) : 0))
      broken();
  } catch (...) {
    cache.key.reset();
    throw;
  }
  return scope;
}
}  // namespace

auto page(sql::Db& db, const std::string& run,
          const std::optional<CardPath>& card, std::optional<uint64_t> inv,
          LogStream stream, uint64_t offset, bool tail, uint64_t limit,
          std::optional<uint64_t> before, bool terminal,
          std::optional<uint64_t> since, LogRead out) -> LogRead {
  const auto& scope = indexed_scope(
      db, {run, stream,
           card.transform([](const auto& path) { return path_key(path); }), inv,
           terminal});
  out.exists = scope.bytes != 0;
  out.size = scope.bytes;
  PageReader reader{db, scope, SIZE_MAX, {}};
  if (terminal) {
    out.raw_size = scope.bytes;
    out.size = 4 * scope.cells;
    out.reset = since && scope.redrawn_at > *since;
    tail |= out.reset;
    limit -= limit % 4;
  }
  const auto edge = tail ? out.size : before.value_or(offset);
  if (edge > out.size || (terminal && edge % 4))
    throw Failed(FailureKind::invalid_range, "invalid log position");
  if (tail || before) offset = edge > limit ? edge - limit : 0;
  auto stop = tail || before ? edge : std::min(out.size, offset + limit);
  if (terminal) {
    const auto begin = offset / 4, end = stop / 4;
    out.line_number = scope.lfs + 1;
    out.starts_line = scope.line_start == begin;
    if (begin < end) {
      auto it = std::prev(scope.screen.upper_bound(begin));
      // A CR may have redrawn the cell at begin; its source bytes need not
      // be adjacent to those of the preceding cell on the screen.
      const auto first_raw =
          reader.raw_position(it->second.scalar + begin - it->first);
      out.line_number = reader.line(first_raw);
      if (begin) {
        const auto prev = std::prev(scope.screen.upper_bound(begin - 1));
        const auto prev_raw =
            reader.raw_position(prev->second.scalar + begin - 1 - prev->first);
        out.starts_line = reader.range(prev_raw, 1) == "\n";
      } else
        out.starts_line = true;
      for (; it != scope.screen.end() && it->first < end; ++it) {
        const auto& [cell, span] = *it;
        const auto first = span.scalar + std::max(begin, cell) - cell;
        const auto last = span.scalar + std::min(end, cell + span.count) - cell;
        const auto start = reader.raw_position(first);
        const auto finish = reader.raw_position(last);
        out.text += reader.range(start, finish - start);
      }
    }
  } else if (scope.bytes) {
    const auto from = offset ? offset - 1 : 0;
    const auto part = reader.part_at(from);
    const auto start = part->start;
    const auto bytes =
        reader.range(start, std::min(scope.bytes, stop + 1) - start);
    auto inside = [&](uint64_t at) {
      return at < scope.bytes &&
             text::is_utf8_continuation(bytes.at(at - start));
    };
    if (tail || before) {
      while (offset < stop && inside(offset)) ++offset;
      if (before && inside(stop))
        throw Failed(FailureKind::invalid_range,
                     "before is not on a UTF-8 character boundary");
    } else {
      if (inside(offset))
        throw Failed(FailureKind::invalid_range,
                     "offset is not on a UTF-8 character boundary");
      while (stop > offset && inside(stop)) --stop;
    }
    out.line_number =
        1 + part->lf_before +
        std::count(bytes.begin(), bytes.begin() + (offset - start), '\n');
    out.starts_line = !offset || bytes.at(offset - 1 - start) == '\n';
    out.text = bytes.substr(offset - start, stop - offset);
  }
  out.offset = offset;
  out.next_offset = stop;
  out.truncated = ((tail || before) && offset > 0) || stop < out.size;
  return out;
}
}  // namespace tsugumi::history_log
