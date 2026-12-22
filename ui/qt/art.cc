#include <QPainter>
#include <QQuickImageProvider>
#include <QSvgRenderer>

#include "session.hh"

namespace tsugumi::qt {
namespace {
// The same seeded triangulation and branch as Loading/TsugumiArt.swift.
void Ground(QPainter& p, QSize size) {
  const QPointF end(size.width(), size.height());
  QLinearGradient gradient(QPointF{}, end);
  gradient.setColorAt(0, QColor("#2d5a5c"));
  gradient.setColorAt(1, QColor("#132b33"));
  p.fillRect(QRectF(QPointF{}, end), gradient);
  quint64 state = 7ULL * 0x9E3779B97F4A7C15ULL;
  const auto next = [&](double a, double b) {
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    return a + (b - a) * double(state >> 11) / double(1ULL << 53);
  };
  QPointF grid[6][8];
  for (int y = 0; y <= 5; y++)
    for (int x = 0; x <= 7; x++) {
      auto dx = (x == 0 || x == 7) ? 0 : next(-.35, .35);
      auto dy = (y == 0 || y == 5) ? 0 : next(-.35, .35);
      grid[y][x] = {(x + dx) * size.width() / 7, (y + dy) * size.height() / 5};
    }
  for (int y = 0; y < 5; y++)
    for (int x = 0; x < 7; x++) {
      auto a = grid[y][x], b = grid[y][x + 1], c = grid[y + 1][x],
           d = grid[y + 1][x + 1];
      for (const auto& tri : {QPolygonF{a, b, d}, QPolygonF{a, d, c}}) {
        auto shade = next(-.05, .07);
        p.setBrush(QColor::fromRgbF(1, 1, 1, std::max(0., shade)));
        p.drawPolygon(tri);
        p.setBrush(QColor::fromRgbF(0, 0, 0, std::max(0., -shade) + .02 * y));
        p.drawPolygon(tri);
      }
    }
}

class Art : public QQuickImageProvider {
 public:
  Art() : QQuickImageProvider(Image) {}
  QImage requestImage(const QString& id, QSize* size,
                      const QSize& requested) override {
    QSize target = requested.isValid() ? requested : QSize(564, 461);
    *size = target;
    QImage image(target, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setPen(Qt::NoPen);
    if (id == "ground") {
      Ground(painter, target);
    } else {
      painter.setRenderHint(QPainter::Antialiasing);
      painter.scale(target.width() / 563., target.height() / 461.);
      painter.setBrush(QColor("#7a5236"));
      painter.drawPolygon(
          QPolygonF{{-6, 417}, {569, 411}, {569, 421}, {-6, 437}});
      painter.setBrush(QColor("#553824"));
      painter.drawPolygon(
          QPolygonF{{-6, 427}, {569, 416}, {569, 421}, {-6, 437}});
      painter.setBrush(QColor("#a9b77a"));
      painter.drawPolygon(QPolygonF{{101, 421}, {71, 441}, {93, 449}});
      painter.drawPolygon(QPolygonF{{462, 421}, {492, 441}, {470, 449}});
      QSvgRenderer bird(QString(":/tsugumi-icon.svg"));
      bird.render(&painter, "tsugumi-bird", QRectF(0, 0, 563, 417));
    }
    return image;
  }
};
}  // namespace
void InstallArtwork(QQmlEngine& engine) {
  engine.addImageProvider("art", new Art);
}
}  // namespace tsugumi::qt
