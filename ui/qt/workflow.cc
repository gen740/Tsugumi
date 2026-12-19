#include "workflow.hh"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineF>
#include <QRectF>
#include <QRegularExpression>
#include <QTextDocument>
#include <cmath>
#include <stdexcept>
#include <utility>

#include "layout_document_generated.h"

namespace tsugumi::qt {
namespace {
namespace L = Tsugumi::Layout;

[[noreturn]] void Invalid(const QString& path) {
  throw std::runtime_error(path.toStdString());
}

// A project may be opened before it is trusted by the host. Follow only
// document paths below its folder, including when entering a child.
auto DocumentPath(const QDir& folder, const QString& relative) -> QString {
  const QFileInfo file(folder.filePath(relative));
  const auto path = file.canonicalFilePath();
  const auto local = folder.relativeFilePath(path);
  if (path.isEmpty() || QDir::isAbsolutePath(local) || local == ".." ||
      local.startsWith("../"))
    Invalid(file.filePath());
  return path;
}

auto Read(const QDir& folder, const QString& relative, bool optional = false)
    -> QByteArray {
  if (optional && !folder.exists(relative)) return {};
  QFile file(DocumentPath(folder, relative));
  if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly))
    Invalid(relative);
  const auto bytes = file.readAll();
  if (file.error() != QFile::NoError) Invalid(relative);
  return bytes;
}

auto Object(const QDir& folder, const QString& name) -> QJsonObject {
  const auto doc = QJsonDocument::fromJson(Read(folder, name));
  if (!doc.isObject()) Invalid(name);
  return doc.object();
}

auto String(const flatbuffers::String* s) -> QString {
  return s ? QString::fromUtf8(s->c_str(), s->size()) : QString();
}

struct Card {
  QString id, kind, title, description, recording;
  bool resident = false;
  QStringList inputs, outputs;
  QRectF box;
  QHash<QString, QPointF> junctions;

  // The default SwiftUI grid is 20 points. Gather ports around the
  // centre, tightening their pitch until they fit CardGeometry's label band.
  auto Pitch(int count) const -> double {
    if (kind == "merge") return (count == 2 || count == 4) ? 40 : 20;
    for (double pitch : {80., 60., 40., 20.})
      if ((count - 1) * pitch <= 144) return pitch;
    return 10;
  }
  auto Port(bool output, const QString& port) const -> QPointF {
    const auto& ports = output ? outputs : inputs;
    const auto i = ports.indexOf(port);
    const auto x = id.startsWith('@')
                       ? box.left() + box.width() * (i + 1) / (ports.size() + 1)
                       : box.center().x() + (i - (ports.size() - 1) * .5) *
                                                Pitch(ports.size());
    return {x, output ? box.bottom() : box.top()};
  }
};

void AddPort(QStringList& ports, const QString& name) {
  if (!ports.contains(name)) ports.append(name);
}

auto ReadCard(const QDir& dir, const QString& id, const L::CardPlace* place)
    -> Card {
  static const QRegularExpression valid("^[a-z][a-z0-9_]{0,63}$");
  if (!valid.match(id).hasMatch()) Invalid("tsugumi.json");
  const auto prefix = "definitions/" + id + "/";
  const auto def = Object(dir, prefix + "_card.json");
  Card c;
  c.id = c.title = id;
  c.kind = def["type"].toString();
  c.recording = def["recordIO"].toString();
  c.resident = def["reuseWorker"].toBool();
  const auto readme = QString::fromUtf8(Read(dir, prefix + "README.md", true));
  if (readme.startsWith("---")) {
    for (auto line : QStringView(readme).sliced(3).tokenize(u'\n')) {
      line = line.trimmed();
      if (line == u"---") break;
      if (line.startsWith(u"title:"))
        c.title = line.sliced(6).trimmed().toString();
      if (line.startsWith(u"description:"))
        c.description = line.sliced(12).trimmed().toString();
    }
  }
  if (c.kind == "draft") {
    const auto end = readme.indexOf("\n---", 3);
    if (end >= 0 && !readme.mid(end + 4).trimmed().isEmpty())
      c.description = readme.mid(end + 4).trimmed();
  }
  if (c.title.isEmpty()) c.title = id;
  if (place) {
    if (auto order = place->inputOrder())
      for (auto p : *order) AddPort(c.inputs, String(p));
    if (auto order = place->outputOrder())
      for (auto p : *order) AddPort(c.outputs, String(p));
    if (auto forks = place->junctions())
      for (auto j : *forks)
        if (j->x() && j->y())
          c.junctions.insert(String(j->port()), {*j->x(), *j->y()});
  }
  for (const QJsonValue p : def["inputs"].toArray())
    AddPort(c.inputs, p["name"].toString());
  // Layout only stores the user's order. Unwired ports still exist when
  // the last connection has been removed, including on a fresh layout.
  if (c.kind == "trigger" || c.kind == "merge" || c.kind == "collect" ||
      c.kind == "checkpoint") {
    if (c.kind == "collect" || c.kind == "checkpoint") AddPort(c.inputs, "in");
    AddPort(c.outputs, "out");
  } else if (c.kind == "draft") {
    AddPort(c.inputs, {});
    AddPort(c.outputs, {});
  } else if (c.kind == "subgraph") {
    const auto file = "externals/" + id + "/tsugumi.json";
    if (dir.exists(file)) {
      const auto boundary = Object(dir, file)["boundary"].toObject();
      for (const QJsonValue p : boundary["inputs"].toArray())
        AddPort(c.inputs, p["name"].toString());
      for (const QJsonValue p : boundary["outputs"].toArray())
        AddPort(c.outputs, p["name"].toString());
    }
  } else if (c.kind == "code") {
    // Only discover labels here. Schema resolution and type checking belong
    // to the project daemon, including includes and partially written Cards.
    auto text = QString::fromUtf8(Read(dir, prefix + "_outputs.fbs", true));
    static const QRegularExpression comment(R"(//[^\n]*|/\*[\s\S]*?\*/)");
    static const QRegularExpression table(
        R"(\btable\s+Outputs\b[^{]*\{([^}]*)\})");
    static const QRegularExpression field(R"((?:^|;)\s*(\w+)\s*:)");
    const auto fields = table.match(text.remove(comment)).captured(1);
    auto matches = field.globalMatch(fields);
    while (matches.hasNext()) AddPort(c.outputs, matches.next().captured(1));
  }
  return c;
}

struct Wire {
  QString from, output, to, input;
};

// Derive SVG and hit testing from one path, including loops and forks.
auto Svg(const QPainterPath& path) -> QString {
  QString svg;
  for (int i = 0; i < path.elementCount(); ++i) {
    const auto e = path.elementAt(i);
    if (e.isMoveTo()) svg += 'M';
    if (e.isLineTo()) svg += 'L';
    if (e.isCurveTo()) svg += 'C';
    svg += QString::number(e.x) + " " + QString::number(e.y) + " ";
  }
  return svg;
}

// Cache the route in workflow coordinates. Only a long forward connection
// needs an obstacle check. Short links are single cubic curves.
auto Route(QPointF a, QPointF b, const QHash<QString, Card>& cards,
           QRectF& bounds, double& left, double& right) -> QPainterPath {
  QPainterPath path(a);
  const auto forward = b.y() > a.y();
  bool blocked = false, clear_source = true, clear_target = true;
  if (b.y() - a.y() > 64) {
    const auto span = QRectF(a, b).normalized().adjusted(-8, 0, 8, 0);
    for (const auto& card : cards) {
      if (!card.box.intersects(span)) continue;
      blocked = true;
      const auto crosses = [&](double x) {
        return x > card.box.left() - 8 && x < card.box.right() + 8;
      };
      clear_source &= !crosses(a.x());
      clear_target &= !crosses(b.x());
    }
  }
  if (forward && !blocked) {
    const auto mid = (a.y() + b.y()) / 2;
    path.cubicTo({a.x(), mid}, {b.x(), mid}, b);
    return path;
  }
  double lane;
  if (forward && clear_source)
    lane = a.x();
  else if (forward && clear_target)
    lane = b.x();
  else
    lane = a.x() < b.x() ? (left -= 24) : (right += 24);

  const double exit = a.y() + 18, entry = b.y() - 18;
  QList<QPointF> points{a};
  if (lane != a.x()) points << QPointF(a.x(), exit) << QPointF(lane, exit);
  if (lane != b.x()) points << QPointF(lane, entry) << QPointF(b.x(), entry);
  points << b;
  for (qsizetype i = 1; i + 1 < points.size(); ++i) {
    const auto p = points[i];
    bounds |= QRectF(p, QSizeF(1, 1));
    const QLineF before(p, points[i - 1]), after(p, points[i + 1]);
    const auto radius =
        std::min({10., before.length() / 2, after.length() / 2});
    if (!radius) continue;
    path.lineTo(before.pointAt(radius / before.length()));
    path.quadTo(p, after.pointAt(radius / after.length()));
  }
  path.lineTo(b);
  return path;
}

auto Frame(QRectF r) -> QVariantMap {
  if (!std::isfinite(r.x()) || !std::isfinite(r.y()) ||
      !std::isfinite(r.width()) || !std::isfinite(r.height()))
    Invalid("layout.bin");
  return {{"left", r.x()}, {"top", r.y()}, {"w", r.width()}, {"h", r.height()}};
}
}  // namespace

auto ChildFolder(const QDir& folder, const QString& id) -> QDir {
  return QDir(DocumentPath(folder, "externals/" + id));
}

// Keep sibling workflows in the sidebar. The breadcrumb uses the title of
// the containing Card, while the window title is always the root project.
auto ReadOutline(const QDir& folder, const QVariantMap& graph) -> QVariantList {
  QVariantList rows;
  const auto append = [&](auto& self, const QDir& dir, const QString& scope,
                          const QString& name,
                          const QVariantList& nodes) -> void {
    const auto position = rows.size();
    rows.append(QVariantMap{{"scope", scope}, {"name", name}});
    for (const auto& node : nodes) {
      const auto card = node.toMap();
      if (card["kind"] != "subgraph") continue;
      const auto id = card["key"].toString();
      QVariantList children;
      QDir child;
      try {
        child = ChildFolder(dir, id);
        if (child.exists("externals") &&
            child.canonicalPath() != dir.canonicalPath()) {
          const auto document = Object(child, "tsugumi.json");
          for (const QJsonValue entry : document["canvas"]["cards"].toArray()) {
            const auto key = entry["id"].toString();
            if (!child.exists("externals/" + key)) continue;
            const auto inner = ReadCard(child, key, nullptr);
            children.append(QVariantMap{
                {"key", key}, {"kind", inner.kind}, {"title", inner.title}});
          }
        }
      } catch (const std::exception&) {
        // Report the document error on entry, without hiding the parent.
      }
      self(self, child, scope.isEmpty() ? id : scope + "/" + id,
           card["title"].toString(), children);
    }
    auto row = rows[position].toMap();
    row.insert("expandable", rows.size() > position + 1);
    rows[position] = row;
  };
  append(append, folder, {}, graph.value("name").toString(),
         graph.value("cards").toList());
  return rows;
}

auto ReadLibrary(const QDir& folder) -> QVariantList {
  QVariantList library;
  QDir dir(folder.filePath("externals"));
  for (const auto& id : dir.entryList(
           QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name)) {
    try {
      const auto child = ChildFolder(folder, id);
      const auto project = Object(child, "tsugumi.json");
      QVariantList entries;
      const QDir definitions(child.filePath("definitions"));
      for (const auto& key : definitions.entryList(
               QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks,
               QDir::Name)) {
        const auto card = ReadCard(child, key, nullptr);
        entries.append(QVariantMap{{"key", key},
                                   {"title", card.title},
                                   {"kind", card.kind},
                                   {"description", card.description}});
      }
      library.append(
          QVariantMap{{"key", id}, {"name", id}, {"cards", entries}});
    } catch (const std::exception&) {
      // An incomplete external does not prevent browsing its parent.
      continue;
    }
  }
  return library;
}

auto ReadWorkflow(const QDir& folder, QList<QPainterPath>& routes)
    -> QVariantMap {
  const auto project = Object(folder, "tsugumi.json");
  const auto graph = project["canvas"].toObject();
  if (!graph["cards"].isArray() || !graph["connections"].isArray())
    Invalid("tsugumi.json");
  const auto bytes = Read(folder, "layout.bin", true);
  const L::Layout* layout = nullptr;
  QHash<QString, const L::CardPlace*> places;
  if (!bytes.isEmpty()) {
    flatbuffers::Verifier verifier(
        reinterpret_cast<const uint8_t*>(bytes.constData()), bytes.size());
    if (!L::VerifyLayoutBuffer(verifier)) Invalid("layout.bin");
    layout = L::GetLayout(bytes.constData());
    if (auto list = layout->cards())
      for (const auto* p : *list) places.insert(String(p->key()), p);
  }

  QHash<QString, Card> cards;
  QStringList order;
  QList<Wire> wires;
  for (const QJsonValue value : graph["cards"].toArray()) {
    auto id = value["id"].toString();
    if (cards.contains(id)) Invalid("tsugumi.json");
    auto card = ReadCard(folder, id, places.value(id));
    if (card.recording.isEmpty() || card.recording == "project")
      card.recording = project["recordIO"].toBool() ? "on" : "off";
    if (card.kind == "subgraph" || card.kind == "draft") card.recording = "off";
    if (card.recording == "on" && card.resident) card.recording = "live";
    cards.insert(id, card);
    order.append(id);
  }
  const auto connect = [&](const Wire& wire) {
    if (!cards.contains(wire.from) || !cards.contains(wire.to))
      Invalid("tsugumi.json");
    AddPort(cards[wire.from].outputs, wire.output);
    AddPort(cards[wire.to].inputs, wire.input);
    if (cards[wire.to].recording == "on" && cards[wire.from].recording == "off")
      cards[wire.to].recording = "live";
    wires.append(wire);
  };
  for (const QJsonValue value : graph["connections"].toArray()) {
    const auto from = value["from"].toObject(), to = value["to"].toObject();
    connect({from["card"].toString(), from["port"].toString(),
             to["card"].toString(), to["port"].toString()});
  }
  const auto boundary = project["boundary"].toObject();
  for (bool input : {true, false}) {
    const auto ports = boundary[input ? "inputs" : "outputs"].toArray();
    if (ports.empty()) continue;
    Card bar;
    bar.id = bar.kind = input ? "@in" : "@out";
    cards.insert(bar.id, bar);
    for (const QJsonValue p : ports) {
      auto id = p["card"].toString(), port = p["port"].toString(),
           name = p["name"].toString();
      connect(input ? Wire{bar.id, name, id, port}
                    : Wire{id, port, bar.id, name});
    }
  }

  QRectF bounds;
  // Keep saved coordinates and put any as-yet unplaced Cards below them.
  int missing = 0;
  for (bool saved : {true, false}) {
    const auto start = bounds.isNull() ? 0 : bounds.bottom() + 60;
    for (const auto& id : order) {
      auto p = places.value(id);
      const bool positioned = p && p->x() && p->y();
      if (saved != positioned) continue;
      auto& c = cards[id];
      const int inCount = c.inputs.size(), outCount = c.outputs.size();
      const auto span = std::max((inCount - 1) * c.Pitch(inCount),
                                 (outCount - 1) * c.Pitch(outCount));
      double w = std::max(240., 40 * std::ceil((span + 32) / 40));
      double h = 46 + (inCount && c.Pitch(inCount) >= 26 ? 15 : 0) +
                 (outCount && c.Pitch(outCount) >= 26 ? 15 : 0);
      if (c.kind == "draft") h = 86;
      if (c.kind == "trigger") {
        w = 120;
        h = 34;
      }
      if (c.kind == "merge") {
        w = std::max(
            80., 40 * std::ceil(((inCount - 1) * c.Pitch(inCount) + 16) / 40));
        h = std::max(40., 20 * std::ceil(w / 80));
      } else if (c.kind == "collect") {
        w = 80;
        h = 44;
      }
      if (c.kind == "checkpoint") {
        w = 160;
        h = 34;
      }
      c.box = positioned ? QRectF(*p->x(), *p->y(), w, h)
                         : QRectF((missing % 4) * 280,
                                  start + (missing / 4) * 120, w, h);
      if (!saved) ++missing;
      bounds |= c.box;
    }
  }
  const auto area = bounds;
  for (const auto& id : {QString("@in"), QString("@out")}) {
    if (!cards.contains(id)) continue;
    const bool input = id == "@in";
    auto& c = cards[id];
    c.box = {area.left(), input ? area.top() - 100 : area.bottom() + 60,
             area.width(), 40};
    if (layout && layout->boundary()) {
      const auto p =
          input ? layout->boundary()->inputs() : layout->boundary()->outputs();
      if (p && p->x() && p->y()) c.box.moveTopLeft({*p->x(), *p->y()});
    }
    bounds |= c.box;
  }

  QVariantList nodes, bars, notes, links, forks, ports;
  double left = area.left(), right = area.right();
  const auto route = [&](QPointF a, QPointF b) {
    auto path = Route(a, b, cards, bounds, left, right);
    routes.append(path);
    return Svg(path);
  };
  for (const auto& id : order) {
    const auto& c = cards[id];
    auto node = Frame(c.box);
    node.insert({{"key", id},
                 {"title", c.title},
                 {"kind", c.kind},
                 {"description", c.description},
                 {"inputPitch", c.Pitch(c.inputs.size())},
                 {"outputPitch", c.Pitch(c.outputs.size())},
                 {"recording", c.recording},
                 {"inputs", c.inputs},
                 {"outputs", c.outputs}});
    nodes.append(node);
    for (bool output : {false, true}) {
      for (const auto& name : output ? c.outputs : c.inputs) {
        const auto point = c.Port(output, name);
        ports.append(QVariantMap{
            {"card", id},
            {"port", name},
            {"output", output},
            {"x", point.x()},
            {"y", point.y()},
            {"label", c.title + (name.isEmpty() ? "" : "  ·  " + name)}});
      }
    }
    for (auto j = c.junctions.cbegin(); j != c.junctions.cend(); ++j) {
      if (!c.outputs.contains(j.key())) continue;
      bounds |= QRectF(j.value(), QSizeF(1, 1));
      forks.append(QVariantMap{{"left", j->x()}, {"top", j->y()}});
      links.append(
          QVariantMap{{"from", id},
                      {"to", ""},
                      {"path", route(c.Port(true, j.key()), j.value())}});
      routes.last() = {};
    }
  }
  for (const auto& c : std::as_const(cards)) {
    if (!c.id.startsWith('@')) continue;
    auto bar = Frame(c.box);
    bar.insert({{"key", c.id}, {"inputs", c.inputs}, {"outputs", c.outputs}});
    bars.append(bar);
  }
  for (const auto& w : wires) {
    const auto& source = cards[w.from];
    const auto a =
        source.junctions.value(w.output, source.Port(true, w.output));
    const auto b = cards[w.to].Port(false, w.input);
    const auto svg = route(a, b);
    const auto middle = routes.last().pointAtPercent(.5);
    links.append(QVariantMap{{"from", w.from},
                             {"to", w.to},
                             {"output", w.output},
                             {"input", w.input},
                             {"middle", middle},
                             {"path", svg}});
    if (w.from == "@in" || w.to == "@out") routes.last() = {};
  }
  if (layout && layout->notes()) {
    for (const auto* n : *layout->notes()) {
      if (!String(n->scope()).isEmpty()) continue;
      const QRectF box(n->x().value_or(0), n->y().value_or(0),
                       n->width().value_or(240), n->height().value_or(120));
      auto note = Frame(box);
      const auto id = String(n->id());
      if (id.contains('/') || id.contains('\\')) Invalid("layout.bin");
      // Display local Markdown as plain text. The scene does not fetch
      // images or open links while previewing an untrusted project.
      QTextDocument markdown;
      markdown.setMarkdown(
          QString::fromUtf8(Read(folder, "notes/" + id + ".md", true)),
          QTextDocument::MarkdownFeatures(
              QTextDocument::MarkdownDialectGitHub) |
              QTextDocument::MarkdownNoHTML);
      note.insert("body", markdown.toPlainText());
      note.insert("size", n->fontSize().value_or(13));
      note.insert("color", String(n->color()));
      notes.append(note);
      bounds |= box;
    }
  }
  QVariantList groups;
  if (layout && layout->groups()) {
    for (const auto* group : *layout->groups()) {
      if (!String(group->scope()).isEmpty() || !group->cards()) continue;
      QStringList ids;
      QRectF box;
      for (const auto* item : *group->cards()) {
        const auto id = String(item);
        if (!cards.contains(id)) continue;
        box |= cards[id].box;
        ids << id;
      }
      if (ids.isEmpty()) continue;
      box.adjust(-16, -31, 16, 16);
      auto entry = Frame(box);
      entry.insert({{"name", String(group->name())},
                    {"color", String(group->color())},
                    {"cards", ids}});
      groups.append(entry);
      bounds |= box;
    }
  }
  if (bounds.isNull()) bounds = QRectF(0, 0, 320, 180);
  return {{"name", project["name"].toString()},
          {"cards", nodes},
          {"groups", groups},
          {"bars", bars},
          {"notes", notes},
          {"ports", ports},
          {"wires", links},
          {"forks", forks},
          {"bounds", Frame(bounds)}};
}
}  // namespace tsugumi::qt
