#include "graphics.h"
#include "window.h"
#include <algorithm>

namespace {
enum Indicator { Idle, Published, Transition, Attention };

QIcon indicatorIcon(Indicator state) {
  // Render the layered ScopeFS mark at native panel sizes. The badge shape
  // distinguishes a live share from a warning even on monochrome panels.
  QIcon icon;
  for (int size : {16, 20, 22, 24, 28, 32, 36, 40, 48, 64}) {
    icon.addPixmap(rasterIcon(size, 24, [state](QPainter &p) {
      const QColor edge("#2e294a");
      const QColor accent(state == Idle ? "#b0b3c2" : "#bfaeff");
      p.setPen(QPen(edge, 1.1, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
      for (int y : {10, 5, 0}) {
        p.setBrush(y == 0 ? accent.lighter(113) : accent.darker(100 + y * 3));
        p.drawPolygon(QPolygonF{
            {1, 6.5 + y}, {11, 1.5 + y}, {21, 6.5 + y}, {11, 11.5 + y}});
      }
      // Some XEmbed panels keep the previous pixels where the new image
      // is transparent. Paint the same opaque badge in every state.
      p.setBrush(QColor(state == Published   ? "#66e4b6"
                        : state == Attention ? "#ffb56b"
                        : state == Idle      ? "#c0c3ce"
                                             : "#eeeaff"));
      p.drawEllipse(QPointF(17.5, 17.5), 5.7, 5.7);
      p.setPen(QPen(edge, 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
      if (state == Published)
        p.drawPolyline(QPolygonF{{14.7, 17.5}, {16.8, 19.5}, {20.4, 15.6}});
      else if (state == Attention) {
        p.drawLine(QPointF(17.5, 14.6), QPointF(17.5, 18));
        p.drawPoint(QPointF(17.5, 20.5));
      } else if (state == Idle) {
        p.drawLine(QPointF(15, 17.5), QPointF(20, 17.5));
      } else {
        p.drawPolyline(QPolygonF{{17.5, 14.6}, {17.5, 17.5}, {19.6, 18.7}});
      }
    }));
  }
  return icon;
}
} // namespace

void Window::Show() {
  setWindowState(windowState() & ~Qt::WindowMinimized);
  show();
  auto target = QApplication::activeModalWidget();
  if (!target)
    target = this;
  target->raise();
  target->activateWindow();
  refresh();
}

void Window::enableTray() {
  if (tray)
    return;
  trayMenu = new QMenu(this);
  trayMenu->setObjectName("shareMenu");
  tray = new QSystemTrayIcon(this);
  tray->setObjectName("shareTray");
  tray->setContextMenu(trayMenu);
  connect(tray, &QSystemTrayIcon::activated, this, [this](auto reason) {
    if (reason == QSystemTrayIcon::DoubleClick)
      Show();
    else if (reason == QSystemTrayIcon::Trigger && !trayMenu->isVisible()) {
      auto pos = QCursor::pos();
      const auto icon = tray->geometry();
      auto screen = QGuiApplication::screenAt(pos);
      if (screen && icon.contains(pos)) {
        const auto bounds = screen->availableGeometry();
        const auto size = trayMenu->sizeHint();
        const int above = icon.top() - size.height() - 5;
        pos.setY(above >= bounds.top() ? above : icon.bottom() + 6);
        pos.setX(qMax(bounds.left(),
                      qMin(icon.left(), bounds.right() - size.width() - 5)));
      }
      trayMenu->popup(pos);
    }
  });
  const QKeySequence keys(Qt::CTRL | Qt::SHIFT | Qt::Key_D);
  auto shortcut = new QShortcut(keys, this);
  shortcut->setAutoRepeat(false);
  connect(shortcut, &QShortcut::activated, this, [this] {
    const auto live = activeVolumes();
    if (!live.isEmpty() && live.first()["samba"].isObject())
      stopVolumes(live);
  });
  updateTray(activeVolumes());
  tray->show();
}

void Window::updateTray(const Array &live) {
  if (!tray)
    return;
  if (isHidden() && tray->isVisible() &&
      !QSystemTrayIcon::isSystemTrayAvailable())
    show();

  // Do not export credentials, paths, or independent local FUSE mounts.
  Obj items;
  bool stopped = false, preparing = false;
  for (const QJsonValue item : live) {
    if (!online || !item["samba"].isObject())
      continue;
    const auto key = item["profile_id"].toString();
    const auto state = item["samba"]["state"].toString();
    stopped |= state == "stopped";
    preparing |= state != "ready" && state != "mounted";
    items.insert(key, Obj{{"session", item["session_id"]},
                          {"name", volumes.value(key)["name"]},
                          {"state", state}});
  }
  const int count = items.size();
  Indicator kind = Idle;
  QString title = tr("Keine aktive Freigabe");
  if (connecting || batch) {
    kind = Transition;
    title = connecting ? tr("Status wird geprüft …")
                       : tr("Freigaben werden aktualisiert …");
  } else if (!online) {
    kind = Attention;
    title = tr("Dienst nicht erreichbar");
  } else if (count) {
    if (stopped || serverStatus.state == SharedServer::Failed ||
        serverStatus.problem != SharedServer::None) {
      kind = Attention;
      title = tr("Freigaben prüfen");
    } else if (preparing || serverStatus.state != SharedServer::Ready ||
               (!serverStatus.localOnly &&
                serverStatus.networkHost.isEmpty())) {
      kind = Transition;
      title = tr("Freigaben starten …");
    } else {
      kind = Published;
      title = count == 1 ? tr("1 Freigabe aktiv")
                         : tr("%1 Freigaben aktiv").arg(count);
      if (serverStatus.localOnly)
        title += tr(" · nur lokal");
    }
  }

  const bool enabled = online && !pending && !listing;
  const Obj next{{"items", items}, {"title", title}, {"enabled", enabled}};
  if (next == trayState)
    return;
  trayState = next;
  tray->setIcon(indicatorIcon(kind));
  tray->setToolTip("ScopeFS · " + title);
  // A native StatusNotifier host can read the menu without aboutToShow.
  // Keep the exported menu current, but stable between actual state changes.
  for (auto *sub :
       trayMenu->findChildren<QMenu *>(QString(), Qt::FindDirectChildrenOnly))
    sub->deleteLater();
  trayMenu->clear();
  auto header = trayMenu->addAction(title);
  header->setEnabled(false);
  header->setObjectName("trayStatus");
  auto keys = items.keys();
  std::sort(keys.begin(), keys.end(), [&](const QString &a, const QString &b) {
    return QString::localeAwareCompare(items.value(a)["name"].toString(),
                                       items.value(b)["name"].toString()) < 0;
  });
  for (const auto &key : keys) {
    auto item = items.value(key).toObject();
    auto label = item["name"].toString();
    if (label.isEmpty())
      label = tr("Projekt");
    label.replace('&', "&&");
    if (item["state"] == "stopped")
      label += tr(" · Fehler");
    auto menu = trayMenu->addMenu(label);
    auto view = menu->addAction(tr("Projekt anzeigen"));
    view->setEnabled(enabled && volumes.contains(key));
    connect(
        view, &QAction::triggered, this,
        [this, key] {
          Show();
          if (pending || QApplication::activeModalWidget())
            return;
          settings->setChecked(false);
          if (settings->isChecked())
            return; // The user chose to keep editing credentials.
          search->clear();
          for (int i = 0; i < profiles->count(); ++i)
            if (profiles->item(i)->data(Qt::UserRole).toString() == key) {
              profiles->setCurrentRow(i);
              break;
            }
        },
        Qt::QueuedConnection);
    auto stop = menu->addAction(tr("Freigabe deaktivieren"));
    stop->setObjectName("stopShare");
    stop->setEnabled(enabled);
    const auto sid = item["session"].toString();
    connect(
        stop, &QAction::triggered, this,
        [this, key, sid] { stopShare(key, sid); }, Qt::QueuedConnection);
  }
  trayMenu->addSeparator();
  trayMenu->addAction(tr("ScopeFS öffnen"), this, &Window::Show);
  if (count) {
    auto stop = trayMenu->addAction(tr("Alle Freigaben deaktivieren"));
    stop->setObjectName("stopShares");
    stop->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_D));
    stop->setAutoRepeat(false);
    stop->setEnabled(enabled);
    connect(
        stop, &QAction::triggered, this,
        [this, live] {
          if (activeVolumes() == live)
            stopVolumes(live);
        },
        Qt::QueuedConnection);
  }
  trayMenu->addSeparator();
  auto quit = trayMenu->addAction(tr("ScopeFS beenden"));
  quit->setEnabled(!pending);
  connect(quit, &QAction::triggered, this, [this, count] {
    if (pending || QApplication::activeModalWidget() || !canLeaveCredentials())
      return;
    if (count &&
        !ask(this, tr("ScopeFS beenden?"),
             tr("Die Freigaben bleiben aktiv. Nur die Oberfläche beenden?")))
      return;
    tray->hide();
    qApp->quit();
  });
}
