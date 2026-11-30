#include "history_log.hh"

#include <algorithm>
#include <array>
#include <limits>
#include <ranges>

#include "history_files.hh"

namespace tsugumi::history_log {
namespace {
constexpr size_t kFrameText = 64 * 1024;
constexpr auto kOutput =
    static_cast<int>(Tsugumi::RPC::RunRecordCategory::Logs);

[[noreturn]] auto broken() -> void {
  throw sql::Error("broken history log index");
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

// The terminal layout depends only on scalar widths, LF and CR. Index their
// runs so even a cold terminal tail can skip text outside its rendered page.
auto shape(std::string_view text) -> std::string {
  std::string out;
  unsigned previous = 0;
  size_t count = 0;
  for (size_t i = 0; i < text.size();) {
    const auto c = text[i];
    size_t end = i + 1;
    while (end < text.size() &&
           (static_cast<uint8_t>(text[end]) & 0xc0) == 0x80)
      ++end;
    const auto width = end - i;
    if (width > 4) broken();
    const unsigned kind = c == '\r' ? 5 : c == '\n' ? 6 : width;
    if (kind != previous && count) {
      number(out, ((count - 1) << 3) | previous);
      count = 0;
    }
    previous = kind;
    ++count;
    i = end;
  }
  if (count) number(out, ((count - 1) << 3) | previous);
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
  uint64_t offset, packed, plain;
};
struct Part {
  size_t frame;
  uint64_t within, start, size, lf_before;
};
struct Glyphs {
  uint64_t raw, count, width;
};
struct Scope {
  std::vector<Frame> frames;
  std::vector<Part> parts;
  uint64_t bytes = 0, lfs = 0;
  // Non-overlapping spans of the final terminal screen, in scalar cells.
  std::map<uint64_t, Glyphs> screen;
  std::vector<uint64_t> lines{0};
  uint64_t cursor = 0, cells = 0, redrawn_at = 0;

  auto split(uint64_t at) -> void {
    if (!at || at >= cells) return;
    auto it = std::prev(screen.upper_bound(at));
    const auto delta = at - it->first;
    if (!delta) return;
    auto& left = it->second;
    screen.emplace(at, Glyphs{left.raw + delta * left.width, left.count - delta,
                              left.width});
    left.count = delta;
  }

  auto put(uint64_t raw, uint64_t count, uint64_t width, uint64_t end) -> void {
    if (cursor < cells) {
      redrawn_at = end;
      split(cursor);
      split(cursor + count);
      screen.erase(screen.lower_bound(cursor),
                   screen.lower_bound(cursor + count));
    }
    auto it = screen.emplace(cursor, Glyphs{raw, count, width}).first;
    if (it != screen.begin()) {
      auto prior = std::prev(it);
      auto& g = prior->second;
      if (g.width == width && prior->first + g.count == cursor &&
          g.raw + g.count * width == raw) {
        g.count += count;
        screen.erase(it);
      }
    }
    cursor += count;
    cells = std::max(cells, cursor);
  }

  auto layout(std::string_view shapes, uint64_t raw, uint64_t end) -> void {
    while (!shapes.empty()) {
      const auto code = number(shapes);
      const auto kind = code & 7;
      const auto count = (code >> 3) + 1;
      if (!kind || kind > 6) broken();
      if (kind == 5)
        cursor = lines.back();
      else if (kind == 6) {
        cursor = cells;
        const auto start = cursor;
        put(raw, count, 1, end);
        for (uint64_t i = 1; i <= count; ++i) lines.push_back(start + i);
      } else
        put(raw, count, kind, end);
      raw += count * (kind <= 4 ? kind : 1);
    }
  }
};

auto index_headers(Scope& scope, Frame frame, std::string_view headers,
                   const std::optional<std::string>& card,
                   std::optional<uint64_t> invocation, bool terminal) -> void {
  uint64_t within = 0;
  const auto frame_index = scope.frames.size();
  while (!headers.empty()) {
    const auto id = take(headers, number(headers));
    const auto inv = number(headers);
    const auto size = number(headers);
    const auto lf = number(headers);
    const auto remaining = number(headers);
    const auto layout = take(headers, number(headers));
    if (!size || size > frame.plain - within || lf > size) broken();
    if ((!card || id == *card) && (!invocation || inv == *invocation)) {
      scope.parts.push_back(
          {frame_index, within, scope.bytes, size, scope.lfs});
      if (terminal)
        scope.layout(layout, scope.bytes, scope.bytes + size + remaining);
      scope.bytes += size;
      scope.lfs += lf;
    }
    within += size;
  }
  if (within != frame.plain) broken();
  if (!scope.parts.empty() && scope.parts.back().frame == frame_index)
    scope.frames.push_back(std::move(frame));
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
  auto range(uint64_t at, uint64_t count) -> std::string {
    std::string out;
    if (!count) return out;
    for (auto it = part_at(at); count; ++it) {
      if (it == scope.parts.end()) broken();
      if (current != it->frame) {
        const auto& f = scope.frames.at(it->frame);
        decoded = history_files::read(db, f.path, f.offset + f.packed, f.offset,
                                      f.packed);
        current = it->frame;
      }
      const auto skip = at - it->start;
      const auto n = std::min(count, it->size - skip);
      out.append(decoded, it->within + skip, n);
      at += n;
      count -= n;
    }
    return out;
  }
};

auto store_frame(sql::Db& db, const std::string& run, LogStream stream,
                 std::string_view headers, std::string_view text) -> void {
  auto bytes = envelope(headers);
  const uint64_t prefix = bytes.size();
  bytes += text;
  const auto offset =
      history_files::append(db, log_path(run, stream), bytes, run,
                            stream == LogStream::output ? kOutput : -1);
  db.prepare("INSERT INTO log_frames VALUES(?,?,?,?,?,?,?)")
      .bind(1, run)
      .bind(2, static_cast<int>(stream))
      .bind(3, offset)
      .bind(4, prefix)
      .bind(5, static_cast<uint64_t>(text.size()))
      .bind(6, static_cast<uint64_t>(text.size()))
      .bind(7, static_cast<uint64_t>(std::ranges::count(text, '\n')))
      .run();
}

auto advance(sql::Db& db, const std::string& run, LogStream stream,
             const std::string& card, uint64_t inv, std::string_view text)
    -> uint64_t {
  auto row = db.prepare(R"SQL(INSERT INTO log_ends VALUES(?,?,?,?,?,?,1)
    ON CONFLICT(run_id,stream,card,invocation) DO UPDATE SET
    bytes=bytes+excluded.bytes, lf=lf+excluded.lf, appends=appends+1 RETURNING bytes)SQL");
  row.bind(1, run)
      .bind(2, static_cast<int>(stream))
      .bind(3, card)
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
  run_id TEXT NOT NULL, card TEXT NOT NULL, invocation INTEGER NOT NULL,
  limit_bytes INTEGER NOT NULL, PRIMARY KEY(run_id,card,invocation));
CREATE TABLE IF NOT EXISTS log_ends(
  run_id TEXT NOT NULL, stream INTEGER NOT NULL, card TEXT NOT NULL, invocation INTEGER NOT NULL,
  bytes INTEGER NOT NULL, lf INTEGER NOT NULL, appends INTEGER NOT NULL,
  PRIMARY KEY(run_id,stream,card,invocation)) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS log_frames(
  run_id TEXT NOT NULL, stream INTEGER NOT NULL, offset INTEGER NOT NULL, prefix INTEGER NOT NULL,
  packed INTEGER NOT NULL, plain INTEGER NOT NULL, lf INTEGER NOT NULL,
  PRIMARY KEY(run_id,stream,offset)) WITHOUT ROWID;
)SQL");
}

auto append(sql::Db& db, const std::string& run, const CardPath& card,
            uint64_t invocation, LogStream stream, const std::string& text)
    -> std::vector<LogEnd> {
  const auto key = path_key(card);
  std::string_view rest(text);
  while (!rest.empty()) {
    size_t n = std::min(rest.size(), kFrameText);
    while (n < rest.size() && (static_cast<uint8_t>(rest[n]) & 0xc0) == 0x80)
      --n;
    if (!n) broken();
    auto chunk = rest.substr(0, n);
    rest.remove_prefix(n);
    store_frame(db, run, stream, header(key, invocation, chunk, rest.size()),
                chunk);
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

auto page(sql::Db& db, const std::string& run,
          const std::optional<CardPath>& card, std::optional<uint64_t> inv,
          LogStream stream, uint64_t offset, bool tail, uint64_t limit,
          std::optional<uint64_t> before, bool terminal,
          std::optional<uint64_t> since, LogRead out) -> LogRead {
  Scope scope;
  const auto key =
      card.transform([](const auto& path) { return path_key(path); });
  const auto path = log_path(run, stream);
  auto frames = db.prepare(
      "SELECT offset,prefix,packed,plain FROM log_frames WHERE run_id=? AND "
      "stream=? ORDER BY offset");
  frames.bind(1, run).bind(2, static_cast<int>(stream));
  while (frames.step()) {
    const auto start = frames.u64(0), prefix = frames.u64(1);
    const auto packed = frames.u64(2), plain = frames.u64(3);
    const auto h =
        history_files::read(db, path, start + prefix + packed, start, prefix);
    if (prefix < 8 ||
        header_size(std::string_view(h).substr(0, 8)) != prefix - 8)
      broken();
    index_headers(scope, {path, start + prefix, packed, plain},
                  std::string_view(h).substr(8), key, inv, terminal);
  }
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
    const auto line = std::ranges::upper_bound(scope.lines, begin);
    out.line_number = line - scope.lines.begin();
    out.starts_line = *std::prev(line) == begin;
    if (begin < end) {
      for (auto it = std::prev(scope.screen.upper_bound(begin));
           it != scope.screen.end() && it->first < end; ++it) {
        const auto& [cell, span] = *it;
        const auto first = std::max(begin, cell),
                   last = std::min(end, cell + span.count);
        out.text += reader.range(span.raw + (first - cell) * span.width,
                                 (last - first) * span.width);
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
             (static_cast<uint8_t>(bytes.at(at - start)) & 0xc0) == 0x80;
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
