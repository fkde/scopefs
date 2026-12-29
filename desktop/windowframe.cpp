#include "windowframe.h"
#if QT_CONFIG(xcb)
#include <xcb/xcb.h>
#endif

namespace {
enum Action { Minimize, Maximize, Close };
constexpr int edge = 5, corner = 11;

class FrameButton final : public QToolButton {
  Action action;

public:
  FrameButton(QWidget *parent, Action action, const char *name)
      : QToolButton(parent), action(action) {
    setObjectName(name);
    setFixedSize(32, 30);
    setFocusPolicy(Qt::TabFocus);
    setAttribute(Qt::WA_Hover);
  }

  void paintEvent(QPaintEvent *) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const bool highlight = isDown() || underMouse();
    const auto ink = palette().color(QPalette::WindowText);
    const auto accent = palette().color(QPalette::Highlight);
    const bool danger = action == Close && highlight;
    if (highlight || hasFocus()) {
      QColor fill = danger ? QColor("#cb4054") : ink;
      fill.setAlpha(danger ? (isDown() ? 220 : 255) : (isDown() ? 42 : 23));
      p.setBrush(fill);
      p.setPen(hasFocus() ? QPen(accent) : QPen(Qt::NoPen));
      p.drawRoundedRect(QRectF(rect()).adjusted(.5, .5, -.5, -.5), 7, 7);
    }
    p.translate(width() / 2., height() / 2.);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(danger ? QColor(Qt::white) : ink, 1.4, Qt::SolidLine,
                  Qt::RoundCap, Qt::RoundJoin));
    if (!highlight)
      p.setOpacity(.8);
    if (action == Minimize) {
      p.drawLine(-5, 3, 5, 3);
    } else if (action == Close) {
      p.drawLine(-4, -4, 4, 4);
      p.drawLine(-4, 4, 4, -4);
    } else if (window()->isMaximized()) {
      p.drawRoundedRect(QRectF(-5, -2, 8, 8), 1.5, 1.5);
      p.drawPolyline(QPolygonF{{-2, -5}, {6, -5}, {6, 3}});
    } else {
      p.drawRoundedRect(QRectF(-5, -5, 10, 10), 1.8, 1.8);
    }
  }
};

class ResizeGrip final : public QWidget {
  const Qt::Edges edges;

public:
  ResizeGrip(WindowFrame *frame, Qt::Edges edges, Qt::CursorShape cursor)
      : QWidget(frame->parentWidget()), edges(edges), frame(frame) {
    setCursor(cursor);
    setFocusPolicy(Qt::NoFocus);
    // Keep the entire close button clickable beside the diagonal resize grip.
    if (edges == (Qt::TopEdge | Qt::RightEdge))
      setMask(QRegion(0, 0, corner, edge) |
              QRegion(corner - edge, 0, edge, corner));
  }

  void mousePressEvent(QMouseEvent *e) override {
    if (e->button() == Qt::LeftButton) {
      emit frame->interacting();
      window()->windowHandle()->startSystemResize(edges);
    }
  }
private:
  WindowFrame *frame;
};
} // namespace

WindowFrame::WindowFrame(QWidget *host) : QWidget(host) {
  setObjectName("windowFrame");
  host->setWindowFlags((host->windowFlags() & ~Qt::MSWindowsFixedSizeDialogHint) |
                       Qt::FramelessWindowHint | Qt::WindowMinMaxButtonsHint |
                       Qt::WindowCloseButtonHint);
  if (qobject_cast<QDialog *>(host))
    host->setContentsMargins(0, 46, 0, 0);
  auto row = new QHBoxLayout(this);
  row->setContentsMargins(0, edge, edge, 0);
  row->setSpacing(3);
  row->addStretch();
  minimize = new FrameButton(this, Minimize, "windowMinimize");
  maximize = new FrameButton(this, Maximize, "windowMaximize");
  closeButton = new FrameButton(this, Close, "windowClose");
  for (auto *button : {minimize, maximize, closeButton}) {
    row->addWidget(button, 0, Qt::AlignTop);
    connect(button, &QToolButton::pressed, this, &WindowFrame::interacting);
  }
  connect(closeButton, &QToolButton::clicked, host, &QWidget::close);
  connect(maximize, &QToolButton::clicked, this, &WindowFrame::toggleMaximized);
  connect(minimize, &QToolButton::clicked, host, [host] {
    // A minimized modal alone would leave a blocked parent on screen.
    auto owner = host;
    while (owner->parentWidget())
      owner = owner->parentWidget()->window();
    owner->showMinimized();
  });
  connect(host, &QWidget::windowTitleChanged, this, qOverload<>(&QWidget::update));
  grips = {new ResizeGrip(this, Qt::TopEdge, Qt::SizeVerCursor),
           new ResizeGrip(this, Qt::BottomEdge, Qt::SizeVerCursor),
           new ResizeGrip(this, Qt::LeftEdge, Qt::SizeHorCursor),
           new ResizeGrip(this, Qt::RightEdge, Qt::SizeHorCursor),
           new ResizeGrip(this, Qt::TopEdge | Qt::LeftEdge, Qt::SizeFDiagCursor),
           new ResizeGrip(this, Qt::TopEdge | Qt::RightEdge, Qt::SizeBDiagCursor),
           new ResizeGrip(this, Qt::BottomEdge | Qt::LeftEdge, Qt::SizeBDiagCursor),
           new ResizeGrip(this, Qt::BottomEdge | Qt::RightEdge, Qt::SizeFDiagCursor)};
  host->installEventFilter(this);
  updateLabels();
  updateFrame();
}

void WindowFrame::updateFrame() {
  auto host = parentWidget();
  const int w = host->width(), h = host->height();
  const bool dialog = qobject_cast<QDialog *>(host);
  setGeometry(0, 0, w, dialog ? 46 : 42);
  constexpr int e = edge, c = corner;
  const QRect areas[] = {{c, 0, w - 2*c, e}, {c, h-e, w - 2*c, e},
                         {0, c, e, h - 2*c}, {w-e, c, e, h - 2*c},
                         {0, 0, c, c}, {w-c, 0, c, c},
                         {0, h-c, c, c}, {w-c, h-c, c, c}};
  for (int i = 0; i < grips.size(); ++i) {
    grips[i]->setGeometry(areas[i]);
    grips[i]->setVisible(!host->isMaximized() && !host->isFullScreen());
  }
}

void WindowFrame::updateLabels() {
  auto describe = [](QToolButton *b, const QString &text) {
    b->setAccessibleName(text);
    b->setToolTip(text);
  };
  describe(minimize, tr("Minimieren"));
  describe(maximize, window()->isMaximized() ? tr("Wiederherstellen")
                                             : tr("Maximieren"));
  describe(closeButton, tr("Schließen"));
  maximize->update();
}

void WindowFrame::changeEvent(QEvent *e) {
  if (e->type() == QEvent::LanguageChange)
    updateLabels();
  QWidget::changeEvent(e);
}

void WindowFrame::toggleMaximized() {
  if (window()->isMaximized())
    window()->showNormal();
  else
    window()->showMaximized();
}

void WindowFrame::mousePressEvent(QMouseEvent *e) {
  if (e->button() == Qt::LeftButton) {
    emit interacting();
    window()->windowHandle()->startSystemMove();
  }
}

void WindowFrame::mouseDoubleClickEvent(QMouseEvent *e) {
  if (e->button() == Qt::LeftButton)
    toggleMaximized();
}

bool WindowFrame::eventFilter(QObject *watched, QEvent *e) {
#if QT_CONFIG(xcb)
  // X11 may expose newly added pixels before Qt flushes its backing store.
  // Give the server the same opaque background as the widget on TrueColor
  // desktops. On Wayland there is no X11 native interface.
  if ((e->type() == QEvent::Show || e->type() == QEvent::PaletteChange) &&
      QGuiApplication::platformName() == "xcb") {
    auto host = parentWidget();
    auto x11 = qGuiApp->nativeInterface<QNativeInterface::QX11Application>();
    if (x11 && x11->connection() && host->internalWinId() &&
        (host->depth() == 24 || host->depth() == 32)) {
      const quint32 pixel = host->palette().base().color().rgb();
      xcb_change_window_attributes(x11->connection(), host->internalWinId(),
                                   XCB_CW_BACK_PIXEL, &pixel);
    }
  }
#endif
  if (e->type() == QEvent::Show) {
    raise();
    for (auto *grip : grips)
      grip->raise();
  }
  if (e->type() == QEvent::WindowStateChange)
    updateLabels();
  if (e->type() == QEvent::Resize || e->type() == QEvent::Show ||
      e->type() == QEvent::WindowStateChange)
    updateFrame();
  return QWidget::eventFilter(watched, e);
}

void WindowFrame::paintEvent(QPaintEvent *) {
  auto dialog = qobject_cast<QDialog *>(parentWidget());
  if (!dialog)
    return;
  QPainter p(this);
  auto f = font();
  f.setWeight(QFont::DemiBold);
  f.setPointSizeF(f.pointSizeF() * 1.12);
  p.setFont(f);
  p.setPen(palette().color(QPalette::WindowText));
  const QRect area(20, 8, minimize->x() - 28, 38);
  p.drawText(area, Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine,
             p.fontMetrics().elidedText(dialog->windowTitle(), Qt::ElideMiddle,
                                        area.width()));
}
