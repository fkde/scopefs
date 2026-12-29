#pragma once
#include <QtWidgets>

// The header stays outside the scrolling pages and belongs to the window
// itself. The window manager still handles dragging, snapping and resizing.
class WindowFrame final : public QWidget {
  Q_OBJECT
  QToolButton *minimize, *maximize, *closeButton;
  QList<QWidget *> grips;
  void updateFrame();
  void updateLabels();
  void toggleMaximized();

protected:
  bool eventFilter(QObject *, QEvent *) override;
  void paintEvent(QPaintEvent *) override;
  void mousePressEvent(QMouseEvent *) override;
  void mouseDoubleClickEvent(QMouseEvent *) override;
  void changeEvent(QEvent *) override;

public:
  explicit WindowFrame(QWidget *host);

signals:
  void interacting();
};
