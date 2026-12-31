#include "window.h"
#include "windowframe.h"
#include "filestats.h"
#include "language.h"
#include <algorithm>

namespace {
// A long path must never wrap the header and push the tree down.
class HeaderLabel final : public QLabel {
public:
  explicit HeaderLabel(Qt::Alignment side) {
    setTextFormat(Qt::PlainText);
    setTextInteractionFlags(Qt::TextSelectableByMouse);
    setAlignment(side | Qt::AlignVCenter);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  }

private:
  void paintEvent(QPaintEvent *event) override {
    if (fontMetrics().horizontalAdvance(text()) <= contentsRect().width())
      return QLabel::paintEvent(event);
    QPainter painter(this);
    painter.setPen(palette().windowText().color());
    const auto area = contentsRect();
    painter.drawText(area, int(alignment()) | Qt::TextSingleLine,
                     fontMetrics().elidedText(text(), Qt::ElideMiddle,
                                              area.width()));
  }
};

// Let QIcon pick the physical pixel size of the *current* screen on paint.
class Emblem final : public QLabel {
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    window()->windowIcon().paint(&painter, rect());
  }
};

} // namespace

void Window::finishPageReveal() {
  if (fadingPage) {
    fadingPage->setGraphicsEffect(nullptr);
    fadingPage = nullptr;
  }
}

void Window::reveal(QWidget *page) {
  finishPageReveal();
  if (coverFade.state() == QAbstractAnimation::Running || nativeResize.isActive() ||
      !page->isVisible() ||
      page->style()->styleHint(QStyle::SH_Widget_Animation_Duration) <= 0)
    return;
  fadingPage = page;
  auto fade = new QGraphicsOpacityEffect(page);
  fade->setOpacity(.72);
  page->setGraphicsEffect(fade);
  auto animation = new QPropertyAnimation(fade, "opacity", fade);
  animation->setDuration(145);
  animation->setEasingCurve(QEasingCurve::OutCubic);
  animation->setStartValue(.72);
  animation->setEndValue(1.);
  connect(animation, &QPropertyAnimation::finished, fade,
          [this] { finishPageReveal(); }, Qt::QueuedConnection);
  animation->start();
}

namespace {
// A single fill above both scroll areas and the frame also covers the pixels
// that X11 may retain from the top left of the old window on a resize.
class ViewCover final : public QWidget {
public:
  explicit ViewCover(QWidget *host) : QWidget(host) {
    setObjectName("viewCover");
    setAttribute(Qt::WA_TransparentForMouseEvents);
    hide();
    host->installEventFilter(this);
  }

  qreal opacity = 0.;

protected:
  bool eventFilter(QObject *watched, QEvent *event) override {
    if (watched == parentWidget() && event->type() == QEvent::Resize && !isHidden())
      setGeometry(parentWidget()->rect());
    return false;
  }
  void paintEvent(QPaintEvent *) override {
    auto color = parentWidget()->palette().base().color();
    color.setAlphaF(opacity);
    QPainter(this).fillRect(rect(), color);
  }
};

// Keep native keyboard and accessibility behavior while rotating the gear.
class SettingsButton final : public QPushButton {
  QVariantAnimation turn;

public:
  SettingsButton() {
    setObjectName("settings");
    setCheckable(true);
    turn.setDuration(190);
    turn.setEasingCurve(QEasingCurve::InOutCubic);
    turn.setStartValue(0.);
    turn.setEndValue(30.);
    connect(&turn, &QVariantAnimation::valueChanged, this,
            [this] { update(); });
  }
protected:
  void enterEvent(QEnterEvent *event) override {
    QPushButton::enterEvent(event);
    if (style()->styleHint(QStyle::SH_Widget_Animate)) {
      turn.setDirection(QAbstractAnimation::Forward);
      turn.start();
    }
  }
  void leaveEvent(QEvent *event) override {
    QPushButton::leaveEvent(event);
    if (turn.currentTime()) {
      turn.setDirection(QAbstractAnimation::Backward);
      turn.start();
    }
  }
  void paintEvent(QPaintEvent *) override {
    QStyleOptionButton option;
    initStyleOption(&option);
    option.icon = {};
    QPainter p(this);
    style()->drawControl(QStyle::CE_PushButton, &option, &p, this);
    const int size = iconSize().height();
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.translate(width() / 2., height() / 2.);
    p.rotate(turn.currentValue().toReal());
    p.drawPixmap(QRectF(-size / 2., -size / 2., size, size),
                 icon().pixmap(QSize(size * 2, size * 2), devicePixelRatioF()),
                 QRectF());
  }
};

} // namespace

static QString volumeTip(const QString &title, const QString &detail) {
  const bool dark = qApp->palette().base().color().lightness() < 128;
  auto line = [](const QString &text) {
    const QFontMetrics metrics(QToolTip::font());
    return metrics.elidedText(text, Qt::ElideMiddle,
                              40 * metrics.averageCharWidth()).toHtmlEscaped();
  };
  return QStringLiteral("<qt><p style='color:%1; margin:0 0 3px 0'>"
                        "<nobr><b>%2</b></nobr></p><nobr>%3</nobr></qt>")
      .arg(dark ? "#BBAFFF" : "#6150B0", line(title), line(detail));
}

// One set of buttons for the whole viewport. Moving the pointer never
// selects an item, changes its size hint or starts a profile request.
class VolumeDelegate final : public QStyledItemDelegate {
  QListWidget *list;
  QPersistentModelIndex target;
  QPoint pointer{-1, -1};
  static constexpr int gap = 2, inset = 4;
  static constexpr int ribbonWidth = 51, tip = 5;

  // Keep the switch and its hit area inside the row, clear of the label
  // and of the vertical gap between adjacent folders.
  static QRect switchArea(const QRect &row) {
    return {row.left(), row.top() + 2, ribbonWidth, row.height() - 4};
  }

  static void drawRibbon(QPainter *p, const QRectF &area, bool dark,
                         bool selected) {
    const auto x = area.right();
    const auto y = area.center().y();
    QPainterPath ribbon;
    ribbon.moveTo(x, area.top());
    ribbon.lineTo(x + tip, y);
    ribbon.lineTo(x, area.bottom());
    ribbon.lineTo(area.left() + 9, area.bottom());
    ribbon.arcTo(area.left(), area.bottom() - 18, 18, 18, -90, -90);
    ribbon.lineTo(area.left(), area.top() + 9);
    ribbon.arcTo(area.left(), area.top(), 18, 18, 180, -90);
    ribbon.closeSubpath();
    // Tint the existing background so hover and selection span the row.
    QColor shade(dark ? "#C1B9FF" : "#564699");
    shade.setAlpha(selected ? 35 : 21);
    p->fillPath(ribbon, shade);
  }

  bool eventFilter(QObject *watched, QEvent *event) override {
    if (watched != list->viewport())
      return QStyledItemDelegate::eventFilter(watched, event);
    switch (event->type()) {
    case QEvent::HoverEnter:
    case QEvent::HoverMove:
      pointer = static_cast<QHoverEvent *>(event)->position().toPoint();
      break;
    case QEvent::HoverLeave:
    case QEvent::Hide:
      pointer = {-1, -1};
      break;
    case QEvent::Resize:
      break;
    default:
      return false;
    }
    updateActions();
    return false;
  }

public:
  static constexpr int ManageRole = Qt::UserRole + 4;
  static constexpr int IgnoreRole = Qt::UserRole + 5;
  QPushButton *ignorefile, *rename, *remove;

  explicit VolumeDelegate(QListWidget *view)
      : QStyledItemDelegate(view), list(view) {
    auto action = [view](QString name) {
      auto b = new QPushButton(view->viewport());
      b->setObjectName(name);
      b->setFocusPolicy(Qt::NoFocus);
      b->hide();
      return b;
    };
    ignorefile = action("edit");
    rename = action("renameVolume");
    remove = action("deleteVolume");
    view->viewport()->setAttribute(Qt::WA_Hover);
    view->viewport()->installEventFilter(this);
    connect(view->verticalScrollBar(), &QScrollBar::valueChanged, this,
            &VolumeDelegate::updateActions);
  }

  QListWidgetItem *actionItem() const {
    return target.isValid() && list->indexAt(pointer) == target
               ? list->itemFromIndex(target)
               : nullptr;
  }

  void updateActions() {
    auto next = list->viewport()->rect().contains(pointer)
                    ? list->indexAt(pointer)
                    : QModelIndex();
    if (!next.data(IgnoreRole).toBool())
      next = {};
    const bool editable = next.data(ManageRole).toBool();
    const bool wasEditable = !rename->isHidden();
    if (target != next || editable != wasEditable) {
      // Scrolling, filtering or a status change must never retarget a press.
      for (auto *b : {ignorefile, rename, remove})
        b->setDown(false);
    }
    if (target != next) {
      if (target.isValid())
        list->update(target);
      target = next;
      if (target.isValid())
        list->update(target);
    }
    const auto rect = target.isValid() ? list->visualRect(target) : QRect();
    int x = rect.right() + 1 - inset;
    auto place = [&](QPushButton *b, bool show, QString label) {
      const auto project = show ? target.data().toString() : QString();
      if (show) {
        x -= b->width();
        b->move(x, rect.top() + (rect.height() - b->height()) / 2);
        x -= gap;
      }
      const auto name = show ? label + " · " + project : label;
      if (b->accessibleName() != name) {
        b->setAccessibleName(name);
        b->setToolTip(show ? volumeTip(label, project) : label);
      }
      b->setEnabled(show);
      b->setVisible(show);
    };
    place(remove, editable, Window::tr("Aus ScopeFS entfernen"));
    place(rename, editable, Window::tr("Umbenennen"));
    place(ignorefile, target.isValid(),
          editable ? Window::tr("Ignorefile bearbeiten")
                   : Window::tr("Ignorefile ansehen"));
  }

  bool editorEvent(QEvent *event, QAbstractItemModel *model,
                   const QStyleOptionViewItem &opt,
                   const QModelIndex &idx) override {
    if (!(idx.flags() & Qt::ItemIsUserCheckable))
      return false;
    if (event->type() == QEvent::MouseButtonRelease ||
        event->type() == QEvent::MouseButtonPress ||
        event->type() == QEvent::MouseButtonDblClick) {
      auto mouse = static_cast<QMouseEvent *>(event);
      if (mouse->button() != Qt::LeftButton ||
          !switchArea(opt.rect).contains(mouse->position().toPoint()))
        return false;
      if (event->type() != QEvent::MouseButtonRelease)
        return true;
    } else if (event->type() != QEvent::KeyPress ||
               static_cast<QKeyEvent *>(event)->key() != Qt::Key_Space ||
               static_cast<QKeyEvent *>(event)->isAutoRepeat())
      return false;
    return model->setData(idx,
                          idx.data(Qt::CheckStateRole).toInt() == Qt::Checked
                              ? Qt::Unchecked
                              : Qt::Checked,
                          Qt::CheckStateRole);
  }
  void paint(QPainter *p, const QStyleOptionViewItem &opt,
             const QModelIndex &idx) const override {
    auto option = opt;
    initStyleOption(&option, idx);
    auto text = idx.data(Qt::UserRole + 2).toString();
    auto small = option.font;
    small.setPointSizeF(qMax(9., small.pointSizeF() * .87));
    // Only the hovered row needs space for its actions. Keep the name
    // anchored beside the switch, including in a narrow sidebar.
    int trailing = QFontMetrics(small).horizontalAdvance(text) + 10;
    if (idx == target) {
      trailing = ignorefile->width() + inset;
      if (idx.data(ManageRole).toBool())
        trailing += rename->width() + remove->width() + 2 * gap;
      text.clear();
      option.state |= QStyle::State_MouseOver;
    }
    option.features &= ~QStyleOptionViewItem::HasCheckIndicator;
    option.icon = {};
    option.features &= ~QStyleOptionViewItem::HasDecoration;
    const auto room = option.rect.width() - ribbonWidth - tip - trailing - 16;
    option.text = option.fontMetrics.elidedText(option.text, Qt::ElideRight,
                                                qMax(0, room));
    option.widget->style()->drawControl(QStyle::CE_ItemViewItem, &option, p,
                                        option.widget);
    p->save();
    const bool dark = qApp->palette().base().color().lightness() < 128;
    const bool on = idx.data(Qt::CheckStateRole).toInt() == Qt::Checked;
    p->setRenderHint(QPainter::Antialiasing);
    const QRectF area = switchArea(opt.rect);
    drawRibbon(p, area, dark, option.state & QStyle::State_Selected);
    if (!(idx.flags() & Qt::ItemIsUserCheckable))
      p->setOpacity(.45);
    p->setPen(Qt::NoPen);
    p->setBrush(on ? QColor("#347861") : QColor(dark ? "#676A76" : "#898C9C"));
    QRectF rect(0, 0, 33, 19);
    rect.moveCenter(area.center());
    p->drawRoundedRect(rect, 9.5, 9.5);
    p->setBrush(Qt::white);
    p->drawEllipse(QPointF(rect.left() + (on ? 23.5 : 9.5), rect.center().y()),
                   6.4, 6.4);
    p->setOpacity(1.);
    p->setPen(QColor(dark ? "#BCBECA" : "#56596B"));
    p->setFont(small);
    p->drawText(opt.rect.adjusted(0, 0, -10, 0),
                Qt::AlignVCenter | Qt::AlignRight, text);
    p->restore();
  }
};
static QString statusText(QString s) {
  const QMap<QString, QString> labels{
      {"active", QObject::tr("Aktiv")},
      {"inactive", QObject::tr("Inaktiv")},
      {"mounting", QObject::tr("Wird eingebunden")},
      {"revoking", QObject::tr("Sperre ausstehend")},
      {"blocked_busy", QObject::tr("Gesperrt · noch belegt")},
      {"error", QObject::tr("Fehler · bereinigen")}};
  return labels.value(s, QObject::tr("Status unbekannt"));
}
static QLabel *label(QString text = {}, bool heading = false) {
  auto l = new QLabel(text);
  l->setTextFormat(Qt::PlainText);
  l->setWordWrap(true);
  l->setTextInteractionFlags(Qt::TextSelectableByMouse);
  if (heading) {
    auto f = l->font();
    f.setBold(true);
    f.setPointSizeF(f.pointSizeF() + 2);
    l->setFont(f);
  }
  return l;
}
static QPushButton *button(QBoxLayout *row, QString text, QString key = {}) {
  auto b = new QPushButton(text);
  b->setObjectName(key);
  row->addWidget(b);
  return b;
}
static QHBoxLayout *line(QBoxLayout *col) {
  auto r = new QHBoxLayout;
  col->addLayout(r);
  return r;
}
static void reserveSpace(QWidget *widget, bool reserve = true) {
  auto policy = widget->sizePolicy();
  policy.setRetainSizeWhenHidden(reserve);
  widget->setSizePolicy(policy);
}
QWidget *Window::settingsPage(QStackedWidget *navigation, QStackedWidget *details) {
  // Reuse the folder rail, including its splitter and bottom actions.
  auto menu = new QWidget;
  menu->setObjectName("settingsMenu");
  auto items = new QVBoxLayout(menu);
  items->setContentsMargins(0, 0, 0, 0);
  items->setSpacing(4);
  auto caption = new QLabel;
  caption->setObjectName("settingsSection");
  caption->setContentsMargins(7, 0, 0, 0);
  items->addWidget(caption);
  items->addSpacing(6);
  auto group = new QButtonGroup(menu);
  general = button(items, {}, "general");
  credentials = button(items, {}, "connect");
  for (auto *item : {general, credentials}) {
    item->setCheckable(true);
    group->addButton(item);
  }
  general->setChecked(true);
  items->addStretch();
  navigation->addWidget(menu);

  auto page = new QWidget;
  page->setObjectName("settingsPage");
  auto col = new QVBoxLayout(page);
  col->setContentsMargins(20, 0, 20, 14);
  col->setSpacing(14);
  auto top = line(col);
  auto heading = label();
  heading->setObjectName("settingsTitle");
  top->addWidget(heading, 1);
  auto back = button(top, {}, "settingsBack");
  connect(back, &QPushButton::clicked, this,
          [this] { settings->setChecked(false); });
  // Escape also works while the compact view is still fading out.
  auto escape = new QShortcut(QKeySequence(Qt::Key_Escape), this);
  escape->setEnabled(false);
  connect(escape, &QShortcut::activated, back, &QPushButton::click);
  details->addWidget(generalSettings());
  col->addWidget(details, 1);

  connect(this, &Window::languageChanged, page, [=, this] {
    caption->setText(tr("Einstellungen").toUpper());
    general->setText(tr("Darstellung"));
    credentials->setText(tr("Zugangsdaten"));
    for (auto *item : {general, credentials})
      item->setAccessibleName(item->text());
    heading->setText(group->checkedButton()->text());
    back->setText(tr("Zurück"));
    updateGeneralSummary();
  });

  // Credentials are fetched only on explicit selection. Destroy the form on
  // exit so neither revealed passwords nor late replies survive navigation.
  auto showGeneral = [=, this] {
    general->setChecked(true);
    heading->setText(general->text());
    details->setCurrentIndex(0);
    delete details->widget(1);
  };
  connect(general, &QPushButton::clicked, page, [=, this] {
    if (!canLeaveCredentials()) {
      credentials->setChecked(true);
      credentials->setFocus();
      return;
    }
    showGeneral();
    general->setFocus();
  });
  connect(credentials, &QPushButton::clicked, page, [=, this] {
    if (details->currentIndex() == 1)
      return;
    heading->setText(credentials->text());
    details->addWidget(credentialSettings());
    details->setCurrentIndex(1);
    credentials->setFocus();
  });
  auto switchPage = [=, this] {
    const bool on = settings->isChecked();
    if (!on)
      showGeneral();
    navigation->setCurrentIndex(on ? 1 : 0);
    sections->setCurrentIndex(on ? 1 : 0);
    updateLayout();
    if (on)
      general->setFocus();
    else
      settings->setFocus();
    render();
  };

  auto cover = new ViewCover(this);
  coverFade.setObjectName("coverFade");
  coverFade.setEasingCurve(QEasingCurve::InOutSine);
  connect(&coverFade, &QVariantAnimation::valueChanged, cover,
          [cover](const QVariant &v) {
            cover->opacity = v.toReal();
            cover->update();
          });
  auto fadeTo = [this, cover](qreal opacity, int duration) {
    // Reconfiguring a stopped QVariantAnimation recalculates its value at
    // the old time. Preserve the painted opacity when reversing direction.
    const auto from = cover->opacity;
    coverFade.setCurrentTime(0);
    coverFade.setDuration(duration);
    coverFade.setStartValue(from);
    coverFade.setEndValue(opacity);
    coverFade.start();
  };
  auto showContent = [=, this] {
    if (cover->isHidden())
      return;
    // Render the new layout under the still-opaque cover before revealing it.
    layout()->activate();
    repaint();
    if (isVisible() && style()->styleHint(QStyle::SH_Widget_Animation_Duration) > 0)
      fadeTo(0., 240);
    else
      cover->hide();
  };
  nativeResize.setSingleShot(true);
  connect(&nativeResize, &QTimer::timeout, page, [=, this] {
    if (windowHandle())
      windowHandle()->removeEventFilter(this);
    // On X11 a quick maximize/restore can cancel out without a configure.
    // Apply the requested normal size on timeout too. Wayland still needs
    // confirmation from the compositor before we can change the size.
    if (!isMaximized() && (restored || QGuiApplication::platformName() == "xcb"))
      resize(viewSize());
    // A quick Escape can arrive before the first configure.
    if (navigation->currentIndex() != int(settings->isChecked()))
      switchPage();
    if (!nativeResize.isActive())
      showContent();
  });
  auto changeSize = [=, this] {
    // Flush the final, opaque frame at the old size before issuing a resize.
    cover->opacity = 1.;
    repaint();
    switchPage();
    if (!nativeResize.isActive())
      showContent();
  };
  connect(&coverFade, &QVariantAnimation::finished, page, [=, this] {
    if (coverFade.endValue().toReal() == 1.)
      changeSize();
    else
      cover->hide();
  });
  connect(settings, &QPushButton::toggled, page, [=, this](bool on) {
    if (!on && !canLeaveCredentials()) {
      QSignalBlocker block(settings);
      settings->setChecked(true);
      return;
    }
    escape->setEnabled(on);
    if (popup)
      popup->close();
    if (nativeResize.isActive())
      return;
    coverFade.stop();
    if (!minimal() || !isVisible() || isMinimized() ||
        style()->styleHint(QStyle::SH_Widget_Animation_Duration) <= 0) {
      cover->hide();
      switchPage();
      if (!minimal())
        reveal(sections->currentWidget());
      return;
    }
    finishPageReveal();
    if (cover->isHidden()) {
      cover->opacity = 0.;
      cover->setGeometry(rect());
      cover->show();
      cover->raise();
    }
    // A second click during fade-out can cancel the pending switch.
    if (navigation->currentIndex() == int(on)) {
      fadeTo(0., 160);
    } else if (!accountEditor.isNull()) {
      // Discard sensitive fields immediately once leaving is confirmed.
      changeSize();
    } else {
      fadeTo(1., 80);
    }
  });
  return page;
}

void Window::updatePageMinimum() {
  if (sections->isHidden())
    return;
  // QScrollArea only reserves space for scrollbars. Measure its content.
  // Both pages share one window size in the full view, so navigating to
  // settings and back must not enlarge the user's file window.
  QSize needed;
  for (int i = 0; i < sections->count(); ++i) {
    if (currentView != &fullGeometry && i != sections->currentIndex())
      continue;
    auto page = static_cast<QScrollArea *>(sections->widget(i))->widget();
    needed = needed.expandedTo(page->minimumSizeHint())
                 .expandedTo(page->minimumSize());
    if (page->hasHeightForWidth()) {
      // Wrapped text needs room at the narrowest width, while theme
      // previews grow with the actual width. Cover both in a single resize.
      // The preferred height would also count the generous default of lists.
      auto height = [page](int width) {
        return page->layout()->totalMinimumHeightForWidth(width);
      };
      const int width = qMax(needed.width(), sections->contentsRect().width());
      needed.setHeight(std::max({needed.height(), height(needed.width()), height(width)}));
    }
  }
  needed = needed.grownBy(sections->contentsMargins());
  // Keep the content reachable on screens too small for the entire form.
  auto limit = screen()->availableGeometry().size();
  limit.rwidth() -= split->widget(0)->minimumSizeHint().width() +
                    split->handleWidth();
  sections->setMinimumSize(needed.boundedTo(limit.expandedTo(QSize(0, 0))));
}

void Window::updateLayout() {
  // Keep the full view in place when navigating its settings. Settings
  // opened from the compact list have their own normal and maximized bounds.
  auto next = settings->isChecked()
                  ? (currentView == &minimalGeometry ? &settingsGeometry : currentView)
                  : (minimal() ? &minimalGeometry : &fullGeometry);
  if (next == currentView) {
    updatePageMinimum();
    return;
  }
  if (isVisible()) {
    currentView->maximized = isMaximized();
    currentView->bounds = isMaximized() ? normalGeometry() : geometry();
    currentView->railWidth = split->widget(0)->width();
  }
  currentView = next;
  const bool compact = currentView == &minimalGeometry;
  // X11 otherwise anchors resize increments to the changing minimum size.
  // At 150% scaling, hiding Stop All shifts that grid by one physical pixel.
  // Give the compact list a fixed, nonzero base and keep Qt's defaults elsewhere.
  if (QGuiApplication::platformName() == "xcb")
    setBaseSize(compact ? QSize(1, 1) : QSize(0, 0));
  if (compact) {
    folderHeader->insertWidget(folderHeader->indexOf(add), settings);
    setTabOrder(settings, add);
  } else {
    railFooter->insertWidget(0, settings);
    setTabOrder(service, settings);
  }
  // Moving between the folder page and the rail changes the button's parent.
  sizeSettingsButton();
  settings->show();
  // Only the two-pane layout needs a stable footer beside the gear.
  reserveSpace(stopAll, !compact);
  auto rail = split->widget(0);
  rail->setMinimumWidth(
      compact ? title->sizeHint().width() + emblem->width() +
                    frame->minimumSizeHint().width() + 40 : 0);
  // Moving the gear changes the width available to the page immediately.
  rail->layout()->activate();
  sections->setVisible(!compact);
  updatePageMinimum();
  // The splitter normally propagates new limits on the next event loop
  // pass. Release the old minimum before restoring the compact geometry.
  split->refresh();
  layout()->invalidate();
  layout()->activate();
  resizeView();
  if (!compact) {
    const int railWidth = currentView->railWidth;
    split->setSizes({railWidth,
                     qMax(1, width() - railWidth - split->handleWidth())});
    // The settings of the compact view can be narrower than the file view.
    // The stack already grew with its minimum, but not the page inside it.
    sections->layout()->invalidate();
    sections->layout()->activate();
  }
}

QSize Window::viewSize() const {
  // Only the folder list has a size of its own. Everything else starts as
  // small as its content permits and keeps the size chosen by the user.
  const auto initial =
      currentView == &minimalGeometry ? minimalSize : minimumSizeHint();
  return (currentView->bounds.isValid() ? currentView->bounds.size() : initial)
      .expandedTo(minimumSizeHint())
      .boundedTo(screen()->availableGeometry().size());
}

void Window::resizeView() {
  const auto &saved = *currentView;
  const auto targetSize = viewSize();
  if (!isVisible()) {
    resize(targetSize);
    return;
  }
  const auto platform = QGuiApplication::platformName();
  const bool wayland = platform.startsWith("wayland");
  const bool maximize = saved.maximized;
  if (wayland || (platform == "xcb" && (isMaximized() || maximize))) {
    if (!isMaximized())
      resize(targetSize);
    if (isMaximized() != maximize) {
      // Wait for Qt's native state/size notification. A compositor may also
      // decline the request, in which case just reveal the current layout.
      restored = false;
      windowHandle()->installEventFilter(this);
      nativeResize.start(750);
      if (maximize)
        showMaximized();
      else
        showNormal();
    }
    return;
  }

  if (isMaximized() && saved.maximized)
    return;
  if (isMaximized())
    showNormal();
  const auto available = screen()->availableGeometry();
  QRect target(saved.bounds.topLeft(), targetSize);
  if (!saved.bounds.isValid())
    target.moveCenter(minimalGeometry.bounds.isValid() && currentView == &settingsGeometry
                          ? minimalGeometry.bounds.center() : geometry().center());
  target.moveLeft(qBound(available.left(), target.left(),
                         available.right() + 1 - target.width()));
  target.moveTop(qBound(available.top(), target.top(),
                        available.bottom() + 1 - target.height()));
  setGeometry(target);
  if (saved.maximized)
    showMaximized();
}

Window::Window() {
  loadAppearance();
  setWindowTitle(tr("ScopeFS"));
  setWindowIcon(QIcon::fromTheme("scopefs"));
  split = new QSplitter;
  split->setHandleWidth(1);
  split->setChildrenCollapsible(false);
  setCentralWidget(split);
  auto rail = new QWidget;
  rail->setObjectName("rail");
  auto left = new QVBoxLayout(rail);
  left->setContentsMargins(14, 20, 14, 14);
  left->setSpacing(10);
  auto railHeader = line(left);
  railHeader->setSpacing(9);
  railHeader->setContentsMargins(3, 0, 0, 0);
  emblem = new Emblem;
  emblem->setObjectName("emblem");
  railHeader->addWidget(emblem);
  title = new QLabel;
  title->setObjectName("wordmark");
  title->setTextFormat(Qt::RichText);
  title->setAccessibleName("ScopeFS");
  railHeader->addWidget(title, 1);
  left->addSpacing(10);
  auto navigation = new QStackedWidget;
  left->addWidget(navigation, 1);
  auto folders = new QWidget;
  navigation->addWidget(folders);
  auto folderList = new QVBoxLayout(folders);
  folderList->setContentsMargins(0, 0, 0, 0);
  folderList->setSpacing(10);
  auto caption = label();
  caption->setObjectName("volumeSection");
  caption->setContentsMargins(7, 0, 0, 0);
  caption->setTextInteractionFlags(Qt::NoTextInteraction);
  folderHeader = line(folderList);
  folderHeader->setSpacing(6);
  folderHeader->addWidget(caption, 1);
  add = button(folderHeader, {}, "new");
  search = new QLineEdit;
  search->setClearButtonEnabled(true);
  auto colors = search->palette();
  colors.setColor(QPalette::PlaceholderText, QColor("#B4CBD8"));
  search->setPalette(colors);

  folderList->addWidget(search);

  profiles = new QListWidget;
  profiles->setObjectName("profiles");
  rows = new VolumeDelegate(profiles);
  profiles->setItemDelegate(rows);
  profiles->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  folderList->addWidget(profiles, 1);
  auto compactActions = line(folderList);
  configure = button(compactActions, {}, "configure");
  service = button(left, {}, "service");
  railFooter = line(left);
  railFooter->setSpacing(8);
  settings = new SettingsButton;
  railFooter->addWidget(settings);
  stopAll = button(railFooter, {}, "stopAll");
  reserveSpace(stopAll);
  connect(stopAll, &QPushButton::clicked, this,
          [this] { stopVolumes(activeVolumes()); });
  auto content = new QWidget;
  content->setObjectName("canvas");
  auto col = new QVBoxLayout(content);
  col->setContentsMargins(20, 0, 20, 10);
  col->setSpacing(10);
  split->addWidget(rail);
  sections = new QStackedWidget;
  sections->setContentsMargins(0, 38, 0, 0);
  auto details = new QStackedWidget;
  auto options = settingsPage(navigation, details);
  for (auto *page : {content, options}) {
    auto scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(page);
    sections->addWidget(scroll);
  }
  split->addWidget(sections);
  split->setStretchFactor(1, 1);
  split->setSizes({265, 925});
  notice = label();
  notice->setObjectName("notice");
  notice->setWordWrap(true);
  auto top = line(col);
  auto project = new QVBoxLayout;
  project->setSpacing(2);
  name = new HeaderLabel(Qt::AlignLeft);
  name->setObjectName("name");
  source = new HeaderLabel(Qt::AlignLeft);
  source->setObjectName("caption");
  project->addWidget(name);
  project->addWidget(source);
  top->addLayout(project, 1);
  top->setSpacing(10);
  auto connection = new QVBoxLayout;
  connection->setSpacing(2);
  address = new HeaderLabel(Qt::AlignRight);
  address->setObjectName("smbAddress");
  shareTarget = new HeaderLabel(Qt::AlignRight);
  shareTarget->setObjectName("shareTarget");
  connection->addWidget(address);
  connection->addWidget(shareTarget);
  top->addLayout(connection, 1);
  copyPath = button(top, {}, "copyPath");
  copyFeedback = new QTimer(this);
  copyFeedback->setSingleShot(true);
  connect(copyFeedback, &QTimer::timeout, this,
          [this] { copyPath->setIcon(glyph("copyPath")); });
  connect(copyPath, &QPushButton::clicked, this, [this] {
    const auto target = shareTarget->text();
    if (target.isEmpty())
      return;
    QApplication::clipboard()->setText(target);
    copyPath->setIcon(glyph("copied"));
    copyFeedback->start(1400);
  });
  // The project switch controls SMB. A CLI-only FUSE mount is independent.
  stopLocal = button(top, {}, "stopLocal");
  cleanup = button(top, {}, "cleanup");
  networkButton = button(top, {}, "network");
  connect(networkButton, &QPushButton::clicked, this, &Window::chooseNetwork);
  auto nav = line(col);
  nav->setSpacing(8);
  tabs = new QTabBar;
  tabs->setObjectName("views");
  tabs->setExpanding(false);
  tabs->setDrawBase(false);
  // Reserve the width of all tabs instead of hiding some behind arrows.
  tabs->setUsesScrollButtons(false);
  // Opening the first project must not enlarge the window.
  reserveSpace(tabs);
  for (int i = 0; i < 3; ++i)
    tabs->addTab(QString());
  nav->addWidget(tabs);
  nav->addStretch();
  permissions = button(nav, {}, "permissions");
  reserveSpace(permissions);
  pages = new QStackedWidget;
  col->addWidget(pages, 1);
  auto files = new QWidget;
  auto pane = new QVBoxLayout(files);
  pane->setContentsMargins(0, 0, 0, 0);
  pages->addWidget(files);
  tree = new QTreeView;
  tree->setObjectName("tree");
  tree->setModel(&model);
  tree->setHeaderHidden(true);
  tree->setUniformRowHeights(true);
  tree->setMinimumHeight(190);
  tree->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
  tree->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  tree->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  tree->setContextMenuPolicy(Qt::CustomContextMenu);
  auto delegate = new RightsDelegate(tree);
  tree->setItemDelegate(delegate);
  connect(delegate, &RightsDelegate::choose, this,
          [this](QModelIndex row, QPoint pos) { rights(pos, row); });
  tree->setMouseTracking(true);
  pane->addWidget(tree, 1);
  auto footer = line(pane);
  skippedNotice = label();
  skippedNotice->setObjectName("skippedNotice");
  skippedTimeout.setSingleShot(true);
  connect(&skippedTimeout, &QTimer::timeout, skippedNotice, &QLabel::clear);
  footer->addWidget(skippedNotice);
  more = button(footer, {}, "more");
  more->hide();
  clearMarks = button(footer, {}, "clearMarks");
  reserveSpace(clearMarks);
  fileStats = new FileStats;
  footer->addWidget(fileStats, 1);
  connect(this, &Window::languageChanged, fileStats, &FileStats::display);
  auto reload = new QShortcut(QKeySequence(Qt::Key_F5), files);
  reload->setAutoRepeat(false);
  connect(reload, &QShortcut::activated, this, [this] {
    if (online && !id.isEmpty() && !pending && !selecting && !listing) {
      fileStats->recount();
      rebuild(true);
    }
  });
  history();
  col->addWidget(notice);
  auto welcome = new QWidget;
  auto introduction = new QVBoxLayout(welcome);
  introduction->addStretch();
  addFirst = new QPushButton;
  addFirst->setObjectName("addFirst");
  connect(addFirst, &QPushButton::clicked, add, &QPushButton::click);
  introduction->addWidget(addFirst, 0, Qt::AlignHCenter);
  introduction->addStretch();
  pages->addWidget(welcome);

  auto translateView = [this, caption] {
    caption->setText((minimal() ? tr("Freigaben") : tr("Ordner")).toUpper());
  };
  connect(this, &Window::languageChanged, this, translateView);
  connect(this, &Window::languageChanged, this, [this] {
    auto describe = [](QPushButton *button, const QString &name) {
      button->setAccessibleName(name);
      button->setToolTip(name);
    };
    describe(add, tr("Ordner hinzufügen"));
    describe(settings, tr("Einstellungen"));
    rows->updateActions();
    search->setPlaceholderText(tr("Ordner suchen"));
    profiles->setAccessibleName(tr("Ordner öffnen und freigeben"));
    profiles->setAccessibleDescription(
        tr("Leertaste zum Freigeben oder Beenden, Strg+I für das Ignorefile, "
           "F2 zum Umbenennen und Entf zum Entfernen aus ScopeFS."));
    tabs->setTabText(0, tr("Dateien"));
    tabs->setTabText(1, tr("Agentenansicht"));
    tabs->setTabText(2, tr("Protokoll"));
    addFirst->setText(tr("Projektordner hinzufügen"));
    stopAll->setText(tr("Alle Freigaben beenden"));
    service->setText(tr("Dienst starten"));
    stopLocal->setText(tr("Lokale Ansicht beenden"));
    cleanup->setText(tr("Bereinigen"));
    networkButton->setText(tr("Netzwerk …"));
    configure->setText(tr("Rechte festlegen"));
    permissions->setText(tr("Rechte ändern"));
    more->setText(tr("Mehr laden"));
    clearMarks->setText(tr("Auswahl aufheben"));
  });
  emit languageChanged();

  // Reuse the project actions and error banner so both views follow the
  // same selection, read-only and pending-request checks in render().
  auto placeActions = [=, this] {
    if (minimal()) {
      compactActions->addWidget(addFirst);
      folderList->addWidget(notice);
    } else {
      introduction->insertWidget(1, addFirst, 0, Qt::AlignHCenter);
      col->addWidget(notice);
    }
    updateLayout();
  };
  connect(configure, &QPushButton::clicked, this, [this] {
    viewMode->setCurrentIndex(viewMode->findData("full"));
    tabs->setCurrentIndex(0);
    tree->setFocus();
  });
  connect(viewMode, &QComboBox::currentIndexChanged, this, [=, this] {
    QSettings("ScopeFS", "Desktop").setValue("view/mode", viewMode->currentData());
    if (popup)
      popup->close();
    translateView();
    placeActions();
    rebuild();
    if (!minimal() && tabs->currentIndex() == 2) {
      emit statusUpdated();
      log();
    }
  });
  connect(tabs, &QTabBar::currentChanged, this, [this](int tab) {
    if (popup)
      popup->close();
    render();
    if (tab == 2)
      log();
    else
      rebuild();
    reveal(pages->currentWidget());
  });
  connect(search, &QLineEdit::textChanged, this, [this](QString s) {
    for (int i = 0; i < profiles->count(); i++) {
      auto a = profiles->item(i);
      a->setHidden(!a->data(Qt::UserRole + 1)
                        .toString()
                        .contains(s, Qt::CaseInsensitive));
    }
    // Filtering can also reset the scroll position. Resolve the visible
    // row only once Qt has applied both changes.
    profiles->doItemsLayout();
    rows->updateActions();
    if (minimal())
      render();
  });
  connect(profiles, &QListWidget::itemChanged, this,
          [this](QListWidgetItem *item) {
            auto key = item->data(Qt::UserRole).toString();
            const auto checked = item->checkState() == Qt::Checked;
            const auto current = sessionFor(key);
            render();
            if (checked && current["status"] == "inactive")
              startShare(key);
            else if (!checked && current["samba"].isObject())
              stopVolumes({current});
          });
  connect(profiles, &QListWidget::currentItemChanged, this,
          [this](QListWidgetItem *item) {
            if (item) {
              settings->setChecked(false);
              select(item->data(Qt::UserRole).toString());
            }
          });
  connect(add, &QPushButton::clicked, this, [this] {
    QFileDialog chooser(this, tr("Projektordner hinzufügen"));
    chooser.setOptions(QFileDialog::DontUseNativeDialog |
                       QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    chooser.setFileMode(QFileDialog::Directory);
    prepareDialog(&chooser);
    if (chooser.exec() != QDialog::Accepted)
      return;
    const auto path = chooser.selectedFiles().value(0);
    if (!path.isEmpty()) {
      settings->setChecked(false);
      editVolume(QDir(path).absolutePath());
    }
  });
  auto bindAction = [this](QPushButton *button, QKeySequence key,
                           FolderAction action) {
    connect(button, &QPushButton::clicked, this,
            [this, action] { manage(rows->actionItem(), action); });
    auto shortcut = new QShortcut(key, profiles);
    shortcut->setContext(Qt::WidgetShortcut);
    shortcut->setAutoRepeat(false);
    connect(shortcut, &QShortcut::activated, this,
            [this, action] { manage(profiles->currentItem(), action); });
  };
  bindAction(rows->ignorefile, Qt::CTRL | Qt::Key_I, FolderAction::Ignorefile);
  bindAction(rows->rename, Qt::Key_F2, FolderAction::Rename);
  bindAction(rows->remove, Qt::Key_Delete, FolderAction::Remove);

  connect(stopLocal, &QPushButton::clicked, this, [this] {
    const auto session = sessionFor(id);
    if (session["status"] == "active" && !session["samba"].isObject())
      stopVolumes({session});
  });
  connect(cleanup, &QPushButton::clicked, this, [this] {
    action("session.cleanup", {{"profile_id", id}},
           [this](auto) { refresh(); });
  });
  connect(service, &QPushButton::clicked, this, [this] {
    QProcess::startDetached("systemctl", {"--user", "start", "scopefsd.service",
                                          "scopefs-platform.service"});
    QTimer::singleShot(600, this, [this] { refresh(true); });
  });
  connect(tree, &QTreeView::expanded, this,
          [this](auto i) { expanded.insert(model.item(i)->path); });
  connect(tree, &QTreeView::collapsed, this,
          [this](auto i) { expanded.remove(model.item(i)->path); });
  connect(tree->selectionModel(), &QItemSelectionModel::currentChanged, this,
          [this](auto i) {
            if (i.isValid())
              focusPath = model.item(i)->path;
          });
  connect(&model, &Tree::marked, this, [this] {
    tree->viewport()->update();
    render();
  });
  connect(clearMarks, &QPushButton::clicked, &model, &Tree::clearSelection);
  connect(permissions, &QPushButton::clicked, this, [this] {
    rights(permissions->mapToGlobal(permissions->rect().bottomRight()));
  });
  connect(tree, &QTreeView::customContextMenuRequested, this, [this](QPoint p) {
    auto i = tree->indexAt(p);
    if (model.locked || !i.isValid() || preview() || model.excluded(i))
      return;
    if (model.marks.isEmpty())
      model.setData(i, Qt::Checked, Qt::CheckStateRole);
    rights(tree->viewport()->mapToGlobal(p));
  });
  for (auto key : {Qt::Key_Return, Qt::Key_Menu}) {
    auto shortcut = new QShortcut(QKeySequence(key), tree);
    shortcut->setContext(Qt::WidgetShortcut);
    connect(shortcut, &QShortcut::activated, this, [this] {
      if (model.locked || preview())
        return;
      auto i = tree->currentIndex();
      if (model.marks.isEmpty())
        model.setData(i, Qt::Checked, Qt::CheckStateRole);
      rights(tree->viewport()->mapToGlobal(tree->visualRect(i).center()));
    });
  }
  connect(&model, &Tree::problem, this, [this](QString msg) {
    restorePosition();
    actionProblem = msg;
    render();
  });
  connect(&model, &Tree::page, this, [this](QModelIndex i, int skipped) {
    if ((!model.item(i)->up && savedScroll < 0) ||
        expanded.contains(model.item(i)->path))
      tree->expand(i);
    for (int row = 0; row < model.rowCount(i); row++) {
      auto idx = model.index(row, 0, i);
      auto p = model.item(idx)->path;
      if (expanded.contains(p)) {
        tree->expand(idx);
        // Qt can defer lazy loading until the next layout. Account for
        // previously visible children before deciding the tree is ready.
        if (restorePages.value(p) > 0 && !model.rowCount(idx) &&
            model.canFetchMore(idx))
          model.fetchMore(idx);
      }
      if (p == focusPath && tree->currentIndex() != idx)
        tree->setCurrentIndex(idx);
    }
    if (skipped && !preview()) {
      skippedNotice->setText(
          tr("%n nicht unterstützte Einträge ausgeblendet", nullptr, skipped));
      skippedTimeout.start(6000);
    }
    if (model.rowCount(i) < restorePages.value(model.item(i)->path) &&
        model.canFetchMore(i))
      model.fetchMore(i);
    more->setVisible(model.canFetchMore(i));
    more->setProperty("parent", QVariant::fromValue(QPersistentModelIndex(i)));
    if (!model.loading())
      restorePosition();
    render();
  });
  connect(more, &QPushButton::clicked, this, [this] {
    auto i = more->property("parent").value<QPersistentModelIndex>();
    if (i.isValid())
      model.fetchMore(i);
  });
  poll = new QTimer(this);
  connect(poll, &QTimer::timeout, this, [this] { refresh(); });
  poll->start(2000);
  frame = new WindowFrame(this);
  applyAppearance();
  // Hidden actions must not count towards the initial size.
  render();
  // Both pages still have their pre-stylesheet size hints. Resolve the
  // layouts from the controls outwards before the first show.
  col->activate();
  details->currentWidget()->layout()->activate();
  details->layout()->activate();
  options->layout()->activate();
  left->activate();
  rail->installEventFilter(this);
  sections->installEventFilter(this);
  for (int i = 0; i < sections->count(); ++i)
    static_cast<QScrollArea *>(sections->widget(i))->widget()->installEventFilter(this);
  if (minimal()) {
    placeActions();
  } else {
    updatePageMinimum();
    layout()->activate();
    resizeView();
  }
  load({});
  refresh(true);
}
void Window::history() {
  auto history = new QWidget;
  auto historyCol = new QVBoxLayout(history);
  historyCol->setContentsMargins(0, 0, 0, 0);
  pages->addWidget(history);
  auto collect = new QCheckBox;
  collect->setObjectName("countAccess");
  auto stats = label();
  stats->setObjectName("accessStats");
  historyCol->addWidget(collect);
  historyCol->addWidget(stats);
  auto update = [this, collect, stats](bool toggle) {
    if (minimal() || tabs->currentIndex() != 2)
      return;
    const auto session = sessionFor(id);
    const auto sid = session["session_id"].toString();
    const auto ticket = stats->property("request").toULongLong() + 1;
    stats->setProperty("request", ticket);
    collect->setEnabled(false);
    if (!online || session["status"] != "active") {
      collect->setChecked(false);
      stats->setText(
          tr("Zugriffszähler sind während einer Freigabe verfügbar."));
      return;
    }
    Obj params{{"profile_id", id}, {"session_id", sid}};
    if (toggle)
      params["enabled"] = collect->isChecked();
    client.call("access.stats", params,
                [this, collect, stats, ticket, sid](auto v, Obj error) {
                  if (ticket != stats->property("request").toULongLong() ||
                      sessionFor(id)["session_id"] != sid)
                    return;
                  collect->setEnabled(error.isEmpty());
                  collect->setChecked(v["enabled"].toBool());
                  if (!error.isEmpty()) {
                    stats->setText(language::message(error["message"].toString()));
                    return;
                  }
                  if (!collect->isChecked()) {
                    stats->setText(tr("Ausgeschaltet. Keine Dateinamen oder "
                                      "Inhalte werden aufgezeichnet."));
                    return;
                  }
                  stats->setText(
                      tr("FUSE-Aufrufe aller Clients · Lesen %1 · Schreiben %2 "
                         "· Erstellen %3 · Löschen %4 · Verschieben %5 · "
                         "Metadaten %6 · Fehlgeschlagen %7 · Nicht gezählt %8")
                          .arg(v["read"].toInteger())
                          .arg(v["write"].toInteger())
                          .arg(v["create"].toInteger())
                          .arg(v["remove"].toInteger())
                          .arg(v["rename"].toInteger())
                          .arg(v["metadata"].toInteger())
                          .arg(v["failed"].toInteger())
                          .arg(v["dropped"].toInteger()));
                });
  };
  connect(collect, &QCheckBox::clicked, this, [update] { update(true); });
  connect(tabs, &QTabBar::currentChanged, this, [update] { update(false); });
  connect(this, &Window::statusUpdated, this, [update] { update(false); });
  audit = new QTableWidget(0, 4);
  audit->setEditTriggers(QAbstractItemView::NoEditTriggers);
  audit->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
  historyCol->addWidget(audit, 1);
  auto actions = line(historyCol);
  auto older = button(actions, {});
  actions->addStretch();
  auto clear = button(actions, {});
  connect(this, &Window::languageChanged, this, [this, collect, older, clear] {
    collect->setText(tr("Dateizugriffe für diese Sitzung zählen"));
    collect->setToolTip(tr("Nur Summen im Arbeitsspeicher. Ausschalten oder "
                           "Beenden löscht die Zähler."));
    audit->setHorizontalHeaderLabels(
        {tr("Ortszeit"), tr("Revision"), tr("Aktion"), tr("Ergebnis")});
    older->setText(tr("Ältere Ereignisse"));
    clear->setText(tr("Protokoll leeren"));
  });
  connect(older, &QPushButton::clicked, this,
          [this] { log(audit->rowCount()); });
  connect(clear, &QPushButton::clicked, this, [this] {
    if (!id.isEmpty() &&
        ask(this, tr("Protokoll"), tr("Ereignisse dieses Projekts löschen?")))
      action("audit.clear", {{"profile_id", id}}, [this](auto) { log(); });
  });
}
void Window::action(QString method, Obj params,
                    std::function<void(QJsonValue)> done, bool exclusive) {
  if (exclusive) {
    pending = true;
    render();
  }
  client.call(method, params, [this, done, exclusive, g = epoch](auto v, Obj e) {
    if (g != epoch)
      return;
    if (exclusive)
      pending = false;
    if (!e.isEmpty()) {
      if (popup)
        popup->close();
      error(e);
      return;
    }
    done(v);
  });
}
void Window::error(Obj e) {
  connecting = false;
  if (e["code"] == "OFFLINE") {
    online = false;
    state.clear();
    report = {};
    emit statusUpdated();
  }
  actionProblem = e["message"].toString();
  render();
}
void Window::refresh(bool reload) {
  if (loading || batch)
    return;
  loading = true;
  sessionPage(reload, {});
}
void Window::sessionPage(bool reload, Array previous) {
  client.call("share.status", {{"offset", int(previous.size())}},
              [this, reload, previous,
               version = sessionVersion](auto v, Obj e) mutable {
                if (version != sessionVersion) {
                  loading = false;
                  refresh(reload);
                  return;
                }
                if (e.isEmpty()) {
                  report = v.toObject();
                  auto rows = report["sessions"].toArray();
                  for (QJsonValue item : rows)
                    previous.append(item);
                  if (rows.size() == 200) {
                    sessionPage(reload, previous);
                    return;
                  }
                }
                if (!e.isEmpty()) {
                  loading = false;
                  error(e);
                  return;
                }
                sessions = previous;
                emit statusUpdated();
                if (online && !reload && mountProblem.isEmpty()) {
                  loading = false;
                  render();
                  return;
                }
                // Session discovery alone says nothing about FUSE. Only
                // publish readiness once the matching diagnosis is available.
                client.call("system.doctor", {}, [this, reload](auto v, Obj e) {
                  loading = false;
                  if (!e.isEmpty()) {
                    error(e);
                    return;
                  }
                  const bool first = !online;
                  if (first)
                    actionProblem.clear();
                  connecting = false;
                  online = true;
                  if (first)
                    recovered = v["recovered"].toBool();
                  defaults = v["defaults"].toArray();
                  mountProblem = v["mount_error"].toString();
                  if (mountProblem.isEmpty() && !v["fuse"].toBool())
                    mountProblem =
                        tr("FUSE ist nicht verfügbar. Bitte den Zugriff auf "
                           "/dev/fuse und die Installation von fuse3 prüfen.");
                  if (mountProblem.isEmpty() && !v["openat2"].toBool())
                    mountProblem = tr("Der Linux-Kernel erlaubt die sichere "
                                      "Pfadauflösung mit openat2 nicht.");
                  if (id.isEmpty())
                    draft["exclude"] = defaults;
                  render();
                  if (first || reload)
                    list();
                });
              });
}
void Window::list(int offset) {
  listing = true;
  render();
  client.call(
      "profile.list", {{"offset", offset}, {"with_access", true}},
      [this, offset](auto v, Obj e) {
        if (!e.isEmpty()) {
          listing = false;
          error(e);
          return;
        }
        QSignalBlocker guard(profiles);
        if (!offset) {
          profiles->clear();
          volumes.clear();
        }
        for (QJsonValue p : v.toArray()) {
          volumes.insert(p["id"].toString(), p.toObject());
          auto item = new QListWidgetItem(profiles);
          item->setIcon(glyph("volume"));
          item->setData(Qt::UserRole, p["id"].toString());
          item->setData(Qt::UserRole + 1, p["name"].toString());
          item->setHidden(!p["name"].toString().contains(search->text(),
                                                         Qt::CaseInsensitive));
          if (p["id"] == id)
            profiles->setCurrentItem(item);
        }
        render();
        if (v.toArray().size() == 200) {
          list(offset + 200);
          return;
        }
        listing = false;
        initialList = false;
        render();
        search->setVisible(profiles->count() > 7);
        if (id.isEmpty() && profiles->count()) {
          auto i = profiles->item(0);
          profiles->setCurrentItem(i);
          select(i->data(Qt::UserRole).toString());
        }
      });
}
Array Window::activeVolumes() const {
  Array live;
  for (QJsonValue item : sessions)
    if (item["status"] == "active" && item["samba"].isObject())
      live.append(item);
  return live;
}

void Window::startShare(const QString &key) {
  const auto project = volumes.value(key);
  if (!online || listing || pending || !mountProblem.isEmpty() ||
      sessionFor(key)["status"] != "inactive" || !project["configured"].toBool())
    return;
  const auto current = epoch;
  const auto choice = report["choice"].toObject();
  const auto folder = project["name"].toString();
  if (!choice.isEmpty() &&
      !ask(this, tr("Ordner im Netzwerk freigeben?"),
          tr("„%1“ ist dann über %2/%3 auf %4 erreichbar. Für lokalen Zugriff "
             "zuerst unter „Netzwerk“ auf „Nur dieser Rechner“ wechseln.")
              .arg(folder, choice["address"].toString(),
                   QString::number(choice["prefix"].toInt()),
                   choice["interface"].toString())))
    return;
  const bool direct = project["mode"] == "direct";
  if (direct &&
      !ask(this, tr("Mit Schreibrechten freigeben?"),
          tr("Änderungen an „%1“ wirken direkt auf die Originaldateien. "
             "Freigeben?").arg(folder),
          QDialogButtonBox::Ok))
    return;
  if (current != epoch || pending || !online || listing ||
      sessionFor(key)["status"] != "inactive")
    return;
  const Obj target{{"profile_id", key},
                   {"expected_revision", project["revision"]},
                   {"confirm_direct", direct}};
  Obj params{{"projects", Array{target}}};
  if (!choice.isEmpty())
    params["extend_network"] = choice;
  submitShareChange("share.start", params);
}

void Window::stopVolumes(const Array &targets) {
  if (!online || pending || targets.isEmpty())
    return;
  Array items;
  for (QJsonValue item : targets)
    items.append(Obj{{"profile_id", item["profile_id"]},
                     {"session_id", item["session_id"]}});
  submitShareChange("share.stop", {{"projects", items}});
}

void Window::submitShareChange(QString method, Obj params) {
  actionProblem.clear();
  pending = batch = true;
  ++sessionVersion;
  render();
  client.call(method, params, [this](auto, Obj error) {
    actionProblem = error["message"].toString();
    if (error.isEmpty())
      model.clearSelection();
    finishBatch();
  });
}

void Window::stopShare(const QString &key, const QString &sid) {
  for (const QJsonValue item : activeVolumes()) {
    if (item["samba"].isObject() && item["profile_id"] == key &&
        item["session_id"] == sid) {
      stopVolumes({item});
      return;
    }
  }
}

void Window::finishBatch() {
  ++sessionVersion;
  batch = pending = false;
  render();
  refresh();
}

void Window::log(int offset) {
  if (minimal() || selecting)
    return;
  if (id.isEmpty()) {
    audit->setRowCount(0);
    return;
  }
  action("audit.list", {{"profile_id", id}, {"offset", offset}},
         [this, offset](auto v) {
           audit->setRowCount(offset);
           for (QJsonValue row : v.toArray()) {
             int i = audit->rowCount();
             audit->insertRow(i);
             int c = 0;
             const QMap<QString, QString> actions{
                 {"profile.save", tr("Projekt aktualisiert")},
                 {"session.mount", tr("Einbinden")},
                 {"session.revoke", tr("Zugriff entziehen")},
                 {"session.cleanup", tr("Bereinigung")}};
             for (auto key : {"time", "revision", "operation", "result"}) {
               auto text = row[key].toVariant().toString();
               if (c == 0)
                 text = QDateTime::fromString(text, Qt::ISODate)
                            .toLocalTime()
                            .toString("dd.MM.yyyy HH:mm:ss");
               if (c == 2)
                 text = actions.value(text, text);
               if (c == 3)
                 text = text == "ok" ? tr("Erfolgreich") : statusText(text);
               if (c == 3 && !row["reason"].toString().isEmpty())
                 text += " · " + language::message(row["reason"].toString());
               audit->setItem(i, c++, new QTableWidgetItem(text));
             }
           }
         });
}
void Window::select(QString key, std::function<void()> done) {
  restorePosition();
  // Reading the selected project is independent of adding a folder and
  // sharing projects by ID. Only lock actions on the old detail view.
  selecting = true;
  const auto request = ++epoch;
  render();
  client.call("profile.get", {{"profile_id", key}, {"with_access", true}},
              [this, request, done](auto v, Obj e) {
                if (request != epoch)
                  return;
                if (!e.isEmpty()) {
                  selecting = false;
                  // Restore the selection to match the still visible details.
                  QSignalBlocker guard(profiles);
                  int row = -1;
                  for (int i = 0; i < profiles->count(); ++i)
                    if (profiles->item(i)->data(Qt::UserRole) == id)
                      row = i;
                  profiles->setCurrentRow(row);
                  error(e);
                  return;
                }
                load(v.toObject());
                if (done)
                  done();
              });
}
void Window::load(Obj saved, bool keepTree) {
  selecting = false;
  const auto oldExclusions = draft["exclude"].toArray();
  id = saved["id"].toString();
  rev = saved["revision"].toInt();
  draft = saved["profile"].toObject();
  if (!id.isEmpty())
    volumes[id] = {{"id", id},
                   {"name", draft["name"]},
                   {"mode", draft["mode"]},
                   {"revision", rev},
                   {"configured", saved["configured"]}};
  if (draft.isEmpty())
    draft = {{"schema", 1},
             {"mode", "read_only"},
             {"source", ""},
             {"rules", Array()},
             {"exclude", defaults}};
  if (keepTree && oldExclusions != draft["exclude"].toArray()) {
    model.clearSelection();
    if (popup)
      popup->close();
  }
  if (!keepTree) {
    if (popup)
      popup->close();
    expanded.clear();
    focusPath.clear();
    model.clearSelection();
    QSignalBlocker g(tabs);
    tabs->setCurrentIndex(0);
  }
  actionProblem.clear();
  render();
  rebuild(keepTree && !preview());
}
Obj Window::sessionFor(const QString &key) const {
  Obj found{{"status", online ? "inactive" : "unknown"}};
  if (online)
    for (QJsonValue s : sessions)
      if (s["profile_id"] == key) {
        found = s.toObject();
        if (s["status"] == "active")
          break;
      }
  return found;
}
void Window::render() {
  const auto session = sessionFor(id);
  state = session["status"].toString();
  const auto live = activeVolumes();
  checkServer(live);
  updateTray(live);
  const bool published = serverStatus.state == SharedServer::Ready;
  const bool failed = serverStatus.state == SharedServer::Failed;
  bool running = !live.isEmpty();
  QSet<QString> activeKeys;
  for (QJsonValue item : live)
    activeKeys.insert(item["profile_id"].toString());
  const bool networkReady = !serverStatus.networkHost.isEmpty();
  const bool accessible = published && (serverStatus.localOnly || networkReady);
  const int interval = (!online || !mountProblem.isEmpty()) ? 2000
                       : !running                           ? 5000
                       : !accessible && !failed             ? 850
                                                            : 2500;
  if (poll && poll->interval() != interval)
    poll->setInterval(interval);
  QSignalBlocker block(profiles);
  for (int row = 0; row < profiles->count(); ++row) {
    auto item = profiles->item(row);
    auto key = item->data(Qt::UserRole).toString();
    auto current = sessionFor(key);
    bool checked = activeKeys.contains(key);
    item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
    auto flags = item->flags();
    auto s = current["status"].toString();
    auto smb = current["samba"].toObject()["state"].toString();
    auto text = item->data(Qt::UserRole + 1).toString();
    const bool configured = volumes.value(key)["configured"].toBool();
    const bool canStart =
        configured && s == "inactive" && mountProblem.isEmpty();
    flags.setFlag(Qt::ItemIsUserCheckable,
                  online && !pending && !listing && (checked || canStart));
    if (item->flags() != flags)
      item->setFlags(flags);
    const auto status = !online ? tr("Offline")
                        : checked && (failed || smb == "stopped") ? tr("Fehler")
                        : checked && accessible
                            ? (networkReady ? tr("Im Netz") : tr("Nur lokal"))
                        : checked         ? tr("Startet …")
                        : s == "active"   ? tr("FUSE")
                        : s == "inactive" ? (configured ? tr("Aus") : tr("Neu"))
                        : s == "error"    ? tr("Fehler")
                        : s == "blocked_busy" ? tr("Gesperrt")
                                              : tr("Warten …");
    item->setText(text);
    item->setData(Qt::UserRole + 2, status);
    item->setData(Qt::UserRole + 3, checked && accessible);
    item->setData(VolumeDelegate::ManageRole, canManage(s, FolderAction::Rename));
    item->setData(VolumeDelegate::IgnoreRole,
                  canManage(s, FolderAction::Ignorefile));
    const auto tip = checked ? tr("Freigabe beenden")
                     : canStart ? tr("Freigabe starten")
                     : s == "active" ? tr("Lokale Ansicht geöffnet")
                     : s == "inactive" && !configured
                         ? tr("Zuerst Rechte vergeben")
                         : QString();
    item->setToolTip(
        volumeTip(text, tip.isEmpty() ? status : status + " · " + tip));
    item->setData(Qt::AccessibleTextRole, text + " · " + status);
  }
  const QString folder = draft["source"].toString();
  const bool active = state == "active", selected = !id.isEmpty(),
             has = selected && !folder.isEmpty();
  // The detail view still holds the previous ID while profile.get is in flight.
  const bool current = selected && !selecting && active;
  const bool localMount = current && !session["samba"].isObject();
  const bool shared = current && session["samba"].isObject();
  const bool globalReady = online && !pending;
  const bool ready = globalReady && !selecting && state != "mounting" &&
                     state != "revoking";
  bool marked = !model.marks.isEmpty() && tabs->currentIndex() == 0 && has;
  const bool editable = has && ready && state == "inactive";
  model.locked = selecting || state != "inactive";
  if (model.locked && popup)
    popup->close();
  service->setVisible(!connecting && !online);
  add->setEnabled(globalReady && mountProblem.isEmpty());
  profiles->setEnabled(!pending);
  rows->updateActions();
  const auto item = profiles->currentItem();
  const bool shown = item && !item->isHidden() && item->data(Qt::UserRole) == id;
  configure->setVisible(minimal() && shown && has &&
                        volumes.value(id)["configured"] == false);
  configure->setEnabled(editable);
  // Session discovery can precede both the list and the initial selection.
  // Don't offer the owner login just because the selected project is pending.
  const bool starting =
      !selected &&
      (connecting || (online && (initialList || listing || selecting || pending)));
  name->setText(has        ? draft["name"].toString()
                : selected ? tr("Projektordner")
                : starting ? tr("Ordner")
                           : tr("Willkommen bei ScopeFS"));
  source->setText(has        ? folder
                  : selected ? tr("Noch kein Ordner gewählt")
                  : starting ? tr("Ordner werden geladen …")
                             : tr("Zugriff für deine Ordner festlegen"));
  source->setToolTip(folder);
  name->setToolTip(draft["name"].toString());
  const bool needsCleanup = state == "blocked_busy" || state == "error";
  stopLocal->setVisible(localMount);
  stopLocal->setEnabled(ready && localMount);
  cleanup->setVisible(needsCleanup);
  cleanup->setEnabled(ready);
  const bool stopped = shared && session["samba"].toObject()["state"] == "stopped";
  const auto links = report.value("server").toObject().value("links").toObject();
  const auto smbLink = shared && !stopped
                           ? serverStatus.clientAddress(links.value(id).toString())
                           : QString();
  const auto target = localMount ? session["path"].toString() : smbLink;
  fileStats->setProject(!minimal() && online && has && !selecting ? id : QString(),
                        rev, draft, localMount || !smbLink.isEmpty());
  if (target != shareTarget->text()) {
    copyFeedback->stop();
    copyPath->setIcon(glyph("copyPath"));
    shareTarget->setText(target);
    shareTarget->setToolTip(target);
  }
  shareTarget->setVisible(!target.isEmpty());
  const auto copyLabel =
      localMount ? tr("Pfad kopieren") : tr("Adresse kopieren");
  copyPath->setAccessibleName(copyLabel);
  copyPath->setToolTip(copyLabel);
  copyPath->setVisible(!target.isEmpty());
  copyPath->setEnabled(ready && !target.isEmpty());
  networkButton->setVisible(shared && !report["demo"].toBool());
  networkButton->setEnabled(globalReady);
  stopAll->setVisible(running);
  stopAll->setEnabled(globalReady);
  QString status;
  if (localMount)
    status = tr("Lokale Ansicht");
  else if (!smbLink.isEmpty())
    status = networkReady ? tr("Im Netzwerk freigegeben")
                          : tr("Nur dieser Rechner");
  else if (shared)
    status = failed || stopped ? tr("SMB nicht erreichbar")
                               : tr("SMB-Verbindung wird geprüft …");
  address->setText(status);
  address->setToolTip(status);
  address->setVisible(!status.isEmpty());
  credentials->setEnabled(ready && !volumes.isEmpty() && !starting && !listing);
  credentials->setAccessibleDescription(
      starting            ? tr("Ordner werden geladen …")
      : !online           ? tr("Dienst nicht erreichbar")
      : volumes.isEmpty() ? tr("Zuerst ein Projekt hinzufügen")
      : !running          ? tr("Benutzernamen und Kennwörter festlegen")
      : serverStatus.problem != SharedServer::None
          ? tr("SMB-Verbindung eingeschränkt · Details anzeigen")
      : failed ? tr("Samba nicht erreichbar · Zum Neustart öffnen")
      : !published
          ? (live.size() == 1
                 ? tr("Eine Freigabe wird gestartet …")
                 : tr("%1 Freigaben werden gestartet …").arg(live.size()))
      : live.size() == 1 ? tr("SMB-Adresse und Kennwort für eine Freigabe")
                         : tr("SMB-Adressen und Kennwörter für %1 Freigaben")
                               .arg(live.size()));
  credentials->setToolTip(credentials->isEnabled()
                              ? QString()
                              : credentials->accessibleDescription());
  clearMarks->setEnabled(editable);
  tabs->setVisible(has);
  // Keep the previous project's audit actions inaccessible until the read
  // completes, including when switching to the history tab mid-request.
  pages->widget(1)->setEnabled(!selecting);
  tree->setEnabled(ready && savedScroll < 0 && (editable || preview()));
  more->setEnabled(tree->isEnabled());
  permissions->setVisible(has && tabs->currentIndex() == 0);
  permissions->setEnabled(editable && marked);
  permissions->setToolTip(marked ? tr("Rechte für die Auswahl ändern")
                                 : tr("Zuerst Dateien oder Ordner ankreuzen"));
  clearMarks->setVisible(marked);
  addFirst->setVisible(!starting && (!minimal() || !selected));
  addFirst->setEnabled(add->isEnabled());
  pages->setCurrentIndex(tabs->currentIndex() == 2 && selected ? 1
                         : has                                 ? 0
                                                               : 2);
  QString message = language::message(actionProblem);
  if (!online && !connecting && message.isEmpty())
    message = tr("Der Dienst ist nicht erreichbar.");
  if (online && has && !volumes.value(id)["configured"].isBool())
    message = tr("Bitte alle Freigaben deaktivieren und ScopeFS nach dem "
                 "Update neu öffnen.");
  if (online && !mountProblem.isEmpty())
    message = language::message(mountProblem);
  else if (online && state == "error" &&
           !session["message"].toString().isEmpty())
    message = language::message(session["message"].toString());
  if (message.isEmpty() && recovered && online && !running)
    message = tr("Der Dienst wurde unerwartet beendet. Bitte die Projekte "
                 "erneut freigeben.");
  if (running)
    recovered = false;
  if (message.isEmpty())
    message = networkProblem();
  if (message.isEmpty() && failed)
    message =
        tr("Samba ist nicht erreichbar. Unter „Einstellungen → Zugangsdaten“ "
           "neu starten.");
  notice->setText(message);
  notice->setVisible(!message.isEmpty());
}
void Window::restorePosition() {
  if (savedScroll < 0)
    return;
  int offset = std::exchange(savedScroll, -1);
  restorePages.clear();
  tree->doItemsLayout();
  tree->verticalScrollBar()->setValue(offset);
  tree->setAutoScroll(true);
  tree->setUpdatesEnabled(true);
  render();
}
void Window::rebuild(bool keepPosition) {
  restorePosition();
  if (!minimal() && keepPosition && model.rowCount()) {
    // Rebuild visible branches at their former depth before repainting.
    // Each pending request completes with a page or a bounded client error.
    // A fixed delay here could consume the offset before the rows exist.
    savedScroll = tree->verticalScrollBar()->value();
    auto remember = [&](auto &visit, QModelIndex i) -> void {
      if (!tree->isExpanded(i))
        return;
      restorePages.insert(model.item(i)->path, model.rowCount(i));
      for (int j = 0; j < model.rowCount(i); ++j) {
        auto child = model.index(j, 0, i);
        if (model.item(child)->dir)
          visit(visit, child);
      }
    };
    remember(remember, model.index(0, 0));
    tree->setAutoScroll(false);
    tree->setUpdatesEnabled(false);
  }
  skippedNotice->clear();
  more->hide();
  model.reset(!minimal() && !draft["source"].toString().isEmpty() ? draft : Obj(),
              preview());
  render();
}
void Window::persist(Obj profile, bool create, bool confirmed,
                     std::function<void()> done,
                     std::function<void(Obj)> failure) {
  if (pending)
    return;
  if (!create && state != "inactive") {
    if (failure)
      failure({{"message", tr("Bitte zuerst die Freigabe deaktivieren.")}});
    return;
  }
  bool keep = !create && draft["source"] == profile["source"];
  Obj params{{"profile", profile},
             {"confirm_exclusions", confirmed},
             {"with_access", true}};
  if (!create) {
    params["profile_id"] = id;
    params["expected_revision"] = rev;
  }
  auto fail = [this, failure](Obj e) {
    pending = false;
    render();
    if (failure)
      failure(e);
    else if (!e.isEmpty())
      error(e);
    if (e["code"] == "REVISION_CONFLICT")
      select(id);
  };
  pending = true;
  render();
  client.call("profile.save", params,
              [this, keep, done, fail, g = epoch](auto v, Obj e) {
                if (g != epoch)
                  return;
                if (!e.isEmpty()) {
                  fail(e);
                  return;
                }
                bool reload =
                    draft["name"] != v["profile"]["name"] || v["id"] != id;
                // A newly created project supersedes any outstanding read.
                ++epoch;
                pending = false;
                load(v.toObject(), keep);
                if (reload) {
                  search->clear();
                  list();
                }
                if (done)
                  done();
                refresh();
              });
}
void Window::closeEvent(QCloseEvent *e) {
  if (!pending && !accountEditor.isNull())
    settings->setChecked(false);
  if (pending || !accountEditor.isNull()) {
    e->ignore();
  } else if (tray && tray->isVisible() &&
             QSystemTrayIcon::isSystemTrayAvailable() &&
             !qApp->isSavingSession()) {
    e->ignore();
    hide();
  } else {
    e->accept();
  }
}
