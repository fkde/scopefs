#pragma once
#include <QIcon>
#include <QPainter>

// Rasterize from the original path at each target size. A single bitmap
// scaled by the platform style loses the small strokes on fractional scales.
template <typename Draw>
QPixmap rasterIcon(int pixels, int viewBox, Draw draw) {
  const int samples = pixels <= 64 ? 4 : 2;
  const int side = pixels * samples;
  QImage image(side, side, QImage::Format_ARGB32_Premultiplied);
  image.fill(Qt::transparent);
  QPainter p(&image);
  p.setRenderHint(QPainter::Antialiasing);
  const qreal factor = qreal(side) / viewBox;
  p.scale(factor, factor);
  draw(p);
  p.end();
  return QPixmap::fromImage(image.scaled(pixels, pixels, Qt::IgnoreAspectRatio,
                                        Qt::SmoothTransformation));
}

template <typename Draw>
QIcon lineIcon(Draw draw) {
  QIcon icon;
  for (int pixels : {16, 18, 20, 22, 24, 28, 32, 36, 40, 44, 48, 64})
    icon.addPixmap(rasterIcon(pixels, 24, draw));
  return icon;
}
