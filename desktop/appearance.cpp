#include "graphics.h"
#include "dialog.h"
#include "language.h"
#include "window.h"
#include "windowframe.h"
#include <QStyleHints>

namespace {
class Controls final : public QProxyStyle {
public:
  inline static bool reduceMotion = false;
  Controls() : QProxyStyle("Fusion") {}
  int styleHint(StyleHint hint, const QStyleOption *option,
                const QWidget *widget,
                QStyleHintReturn *result) const override {
    if (reduceMotion && (hint == SH_Widget_Animate ||
                         hint == SH_Widget_Animation_Duration))
      return 0;
    if (hint == SH_DialogButtonBox_ButtonsHaveIcons)
      return 0;
    return QProxyStyle::styleHint(hint, option, widget, result);
  }
  void drawPrimitive(PrimitiveElement element, const QStyleOption *option,
                     QPainter *p,
                     const QWidget *widget = nullptr) const override {
    if (element != PE_IndicatorItemViewItemCheck &&
        element != PE_IndicatorCheckBox) {
      QProxyStyle::drawPrimitive(element, option, p, widget);
      return;
    }
    const auto flags = option->state;
    const bool dark = option->palette.base().color().lightness() < 128;
    const bool checked = flags & (State_On | State_NoChange);
    const auto accent = QColor(dark ? "#BBAFFF" : "#6150B0");
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    if (!(flags & State_Enabled) ||
        (widget && widget->property("locked").toBool()))
      p->setOpacity(.42);
    auto r = QRectF(option->rect).adjusted(.8, .8, -.8, -.8);
    p->setPen(
        QPen(checked ? accent : QColor(dark ? "#838797" : "#848799"), 1.35));
    if (checked)
      p->setBrush(accent);
    else
      p->setBrush(Qt::NoBrush);
    p->drawRoundedRect(r, 3, 3);
    if (checked) {
      p->translate(r.topLeft());
      p->scale(r.width() / 14., r.height() / 14.);
      p->setPen(QPen(QColor(dark ? "#20203A" : "#FBFBFE"), 1.9, Qt::SolidLine,
                     Qt::RoundCap, Qt::RoundJoin));
      if (flags & State_NoChange)
        p->drawLine(3, 7, 11, 7);
      else
        p->drawPolyline(QPolygonF{{3, 7}, {6, 10}, {11, 4}});
    }
    p->restore();
  }
};

void drawMark(QPainter &p) {
  p.setPen(Qt::NoPen);
  // Match the launcher icon without requiring Qt SVG at runtime.
  QLinearGradient layers(3, 0, 37, 0);
  layers.setColorAt(0, QColor("#B5ACFF"));
  layers.setColorAt(1, QColor("#8271E4"));
  p.setBrush(layers);
  QPainterPath edge;
  edge.moveTo(3, 16.5);
  edge.lineTo(18, 24.3);
  edge.quadTo(20, 25.3, 22, 24.3);
  edge.lineTo(37, 16.5);
  edge.lineTo(37, 20.5);
  edge.quadTo(37, 22.2, 35.4, 23);
  edge.lineTo(22, 30);
  edge.quadTo(20, 31, 18, 30);
  edge.lineTo(4.6, 23);
  edge.quadTo(3, 22.2, 3, 20.5);
  edge.closeSubpath();
  p.drawPath(edge);
  p.drawPath(edge.translated(0, 8));
  QLinearGradient face(3, 2, 37, 21);
  face.setColorAt(0, QColor("#DDD7FF"));
  face.setColorAt(1, QColor("#A79BFA"));
  p.setBrush(face);
  QPainterPath top;
  top.moveTo(18, 2);
  top.quadTo(20, 1, 22, 2);
  top.lineTo(36, 9.4);
  top.quadTo(39, 11.1, 36, 12.8);
  top.lineTo(22, 20.2);
  top.quadTo(20, 21.2, 18, 20.2);
  top.lineTo(4, 12.8);
  top.quadTo(1, 11.1, 4, 9.4);
  top.closeSubpath();
  p.drawPath(top);
  p.setPen(
      QPen(QColor("#382F6E"), 2.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  p.drawPolyline(QPolygonF{{14.4, 11}, {18.4, 14.1}, {25.6, 8.1}});
}

QIcon applicationIcon() {
  static const QIcon icon = [] {
    QIcon result;
    for (int pixels : {16, 22, 24, 32, 36, 40, 44, 48, 56, 64, 72, 96, 128, 256})
      result.addPixmap(rasterIcon(pixels, 40, drawMark));
    return result;
  }();
  return icon;
}
} // namespace

// The resource is linked into a static library. Register it explicitly so
// the executable and the offscreen test target use exactly the same faces.
static void installFonts() {
  Q_INIT_RESOURCE(fonts);
  for (auto face : {"Manrope-Regular", "Manrope-Medium", "Manrope-SemiBold",
                    "Manrope-Bold", "SpaceGrotesk-Bold"}) {
    const auto path = QStringLiteral(":/fonts/%1.ttf").arg(face);
    if (QFontDatabase::addApplicationFont(path) < 0)
      qWarning() << "ScopeFS could not load" << path;
  }
  auto base = QApplication::font();
  base.setStyleName({});
  base.setFamilies({"ScopeFS Manrope", "Inter", "Ubuntu Sans", "DejaVu Sans"});
  // Keep desktop text scaling, with a 13 px baseline at 96 logical DPI.
  base.setPointSizeF(qMax(9.75, base.pointSizeF() * .90));
  base.setWeight(QFont::Normal);
  base.setHintingPreference(QFont::PreferVerticalHinting);
  // A scaled VM display has no fixed RGB subpixel layout.
  base.setStyleStrategy(QFont::StyleStrategy(QFont::PreferAntialias |
                                             QFont::NoSubpixelAntialias));
  QApplication::setFont(base);
}

void Window::sizeSettingsButton() {
  const int side = folderHeader->indexOf(settings) >= 0
                       ? add->height()
                       : qMax(26, settings->iconSize().height() + 18);
  settings->setFixedSize(side, side);
}

void Window::typography() {
  const auto base = QApplication::font();
  const int h = QFontMetrics(base).height();
  auto button = base;
  button.setWeight(QFont::DemiBold);
  setFont(base);
  for (auto *w : findChildren<QWidget *>()) {
    if (w->window() != this)
      continue;
    if (auto b = qobject_cast<QPushButton *>(w)) {
      b->setCursor(Qt::PointingHandCursor);
      b->setFont(button);
      b->setIconSize(QSize(h, h));
    } else {
      w->setFont(base);
    }
  }
  auto square = [h](QPushButton *button, int extra, int icon) {
    const int side = qMax(26, h + extra);
    button->setFixedSize(side, side);
    button->setIconSize(QSize(icon, icon));
  };
  square(add, 14, h);
  sizeSettingsButton();
  for (auto key : {"edit", "renameVolume", "deleteVolume"})
    square(findChild<QPushButton *>(key), 10, h - 2);
  profiles->setMinimumWidth(qMax(156, 9 * h) +
                            findChild<QPushButton *>("edit")->width() + 2);
  const int copySize = qMax(32, h + 14);
  copyPath->setFixedSize(copySize, copySize);
  address->setFont(button);
  tabs->setFont(button);
  profiles->setFont(button);
  auto heading = base;
  heading.setWeight(QFont::Bold);
  heading.setLetterSpacing(QFont::PercentageSpacing, 97);
  heading.setPointSizeF(base.pointSizeF() * 1.56);
  name->setFont(heading);
  findChild<QLabel *>("settingsTitle")->setFont(heading);
  heading.setPointSizeF(base.pointSizeF() * 1.1);
  for (auto *l : findChildren<QLabel *>("settingLabel"))
    l->setFont(heading);
  findChild<QLabel *>("settingsSection")->setFixedHeight(add->height());
  auto brand = heading;
  brand.setFamilies(
      {"ScopeFS Space Grotesk", "ScopeFS Manrope", "DejaVu Sans"});
  brand.setPointSizeF(base.pointSizeF() * 1.78);
  brand.setLetterSpacing(QFont::PercentageSpacing, 96);
  title->setFont(brand);
  title->setText(QStringLiteral("Scope<span style='color:%1'>FS</span>")
                     .arg(palette().base().color().lightness() < 128
                              ? "#B8AEFF"
                              : "#6752C7"));
  auto sub = base;
  sub.setPointSizeF(qMax(9., base.pointSizeF() * .92));
  for (auto l : findChildren<QLabel *>())
    if (l->window() == this &&
        (l->objectName() == "caption" || l->objectName() == "fileStats" ||
         l == skippedNotice || l == shareTarget))
      l->setFont(sub);
  sub.setWeight(QFont::Bold);
  sub.setPointSizeF(qMax(8.25, base.pointSizeF() * .8));
  sub.setLetterSpacing(QFont::AbsoluteSpacing, 1.25);
  for (auto id : {"volumeSection", "settingsSection"})
    findChild<QLabel *>(id)->setFont(sub);
  setWindowIcon(applicationIcon());
  emblem->setFixedSize(h * 2, h * 2);
  tree->setIconSize(QSize(h - 1, h - 1));
  tree->setIndentation(h + 2);
  profiles->setIconSize(QSize(h - 1, h - 1));
  audit->verticalHeader()->setDefaultSectionSize(h + 14);
  if (!isVisible()) {
    const int railWidth = qMax(246, h * 13);
    split->setSizes({railWidth, qMax(480, width() - railWidth)});
  }
  updateGeometry();
}

namespace {
QPalette themePalette(bool dark) {
  QPalette pal;
  auto color = [&](QPalette::ColorRole role, const char *d, const char *l) {
    pal.setColor(role, QColor(dark ? d : l));
  };
  color(QPalette::Window, "#191A21", "#FBFBFE");
  color(QPalette::Base, "#191A21", "#FBFBFE");
  color(QPalette::Button, "#262730", "#F6F6FA");
  color(QPalette::AlternateBase, "#1E1F28", "#F9F9FC");
  color(QPalette::Highlight, "#32314B", "#ECE9FD");
  color(QPalette::HighlightedText, "#E3DFFF", "#40397C");
  for (auto role : {QPalette::Text, QPalette::WindowText, QPalette::ButtonText})
    color(role, "#ECECF3", "#272837");
  color(QPalette::PlaceholderText, "#9799A7", "#717383");
  return pal;
}

QString themeName(const QString &mode) {
  if (mode == "system")
    return QObject::tr("Systemeinstellung");
  return mode == "light" ? QObject::tr("Hell") : QObject::tr("Dunkel");
}

// The three previews are radio buttons, so arrow keys and assistive
// technologies get the same exclusive choice as a pointer click.
class ThemeOption final : public QRadioButton {
public:
  explicit ThemeOption(const QString &mode) : QRadioButton(themeName(mode)) {
    setObjectName(mode);
    setCursor(Qt::PointingHandCursor);
    QSizePolicy policy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    policy.setHeightForWidth(true);
    setSizePolicy(policy);
  }
  int heightForWidth(int width) const override {
    return qBound(60, (width - 24) * 70 / 128, 140) + fontMetrics().height() + 33;
  }
  QSize sizeHint() const override {
    auto metrics = fontMetrics();
    return {qMax(120, metrics.horizontalAdvance(themeName("system")) + 18),
            heightForWidth(220)};
  }
  QSize minimumSizeHint() const override {
    return {sizeHint().width(), heightForWidth(sizeHint().width())};
  }

protected:
  bool hitButton(const QPoint &pt) const override {
    return rect().contains(pt);
  }
  void paintEvent(QPaintEvent *) override {
    // A stylesheet change can leave Qt's previous highlight on child widgets.
    const bool dark = window()->palette().base().color().lightness() < 128;
    const auto colors = themePalette(dark);
    const QColor accent(dark ? "#BBAFFF" : "#6150B0");
    const QColor edge(dark ? "#393A46" : "#DBDCE7");
    const QColor muted(dark ? "#B1B4C2" : "#62657A");
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    auto bounds = QRectF(rect()).adjusted(2, 2, -2, -2);
    p.setBrush(isChecked() ? colors.highlight() : colors.alternateBase());
    p.setPen(QPen(isChecked()    ? accent
                  : underMouse() ? muted
                                 : edge,
                  hasFocus() ? 2 : 1));
    p.drawRoundedRect(bounds, 10, 10);
    auto preview = bounds.adjusted(10, 10, -10, -fontMetrics().height() - 19);
    QPainterPath clip;
    clip.addRoundedRect(preview, 5, 5);
    p.save();
    p.setClipPath(clip);
    p.translate(preview.topLeft());
    p.scale(preview.width() / 128., preview.height() / 70.);
    p.setPen(Qt::NoPen);
    auto draw = [&](bool night) {
      auto bar = [&](int x, int y, int w, int h, const QColor &color) {
        p.setBrush(color);
        p.drawRoundedRect(QRectF(x, y, w, h), 2, 2);
      };
      const QColor item(night ? "#535562" : "#D0D1DF");
      p.fillRect(0, 0, 128, 70, QColor(night ? "#1A1B21" : "#FBFBFE"));
      p.fillRect(0, 0, 37, 70, QColor(night ? "#131419" : "#EFEFF6"));
      bar(7, 9, 8, 8, QColor("#B2B4E7"));
      bar(18, 11, 12, 4, item);
      bar(5, 25, 27, 8, QColor(night ? "#424461" : "#D5D6F1"));
      bar(8, 40, 20, 3, item);
      bar(8, 50, 16, 3, item);
      bar(47, 10, 29, 5, QColor(night ? "#C1C3D0" : "#73758A"));
      for (int y : {25, 45}) {
        bar(46, y, 72, 15, QColor(night ? "#2D2E38" : "#F0F0F6"));
        bar(51, y + 4, 7, 7, y == 25 ? QColor("#ADAEDC") : QColor("#8BB8A6"));
        bar(63, y + 6, y == 25 ? 33 : 25, 3, item);
      }
    };
    draw(objectName() == "dark");
    if (objectName() == "system") {
      p.setClipRect(QRectF(64, 0, 64, 70), Qt::IntersectClip);
      draw(true);
    }
    p.restore();
    p.setPen(edge);
    p.setBrush(Qt::NoBrush);
    p.drawPath(clip);
    if (isChecked()) {
      p.setPen(Qt::NoPen);
      p.setBrush(accent);
      const auto center = preview.topRight() + QPointF(-11, 11);
      p.drawEllipse(center, 8, 8);
      p.setPen(QPen(QColor(dark ? "#261F47" : "#FFFFFF"), 1.7, Qt::SolidLine,
                    Qt::RoundCap, Qt::RoundJoin));
      p.drawPolyline(QPolygonF{center + QPointF(-3.5, 0),
                               center + QPointF(-1, 2.5),
                               center + QPointF(3.5, -2.5)});
    }
    p.setPen(isChecked() ? accent : colors.text().color());
    p.drawText(bounds.adjusted(0, preview.height() + 10, 0, -2),
               Qt::AlignCenter, text());
  }
};
} // namespace

void Window::loadAppearance() {
  // Remember the desktop's original palette before installing ScopeFS colors.
  // Some platforms (and Qt before 6.5) don't expose a color scheme hint.
  static const bool originalDark =
      QApplication::palette().base().color().lightness() < 128;
  static bool installed = false;
  if (!installed) {
    QApplication::setStyle(new Controls);
    installFonts();
    installed = true;
  }
  QSettings prefs("ScopeFS", "Desktop");
  Controls::reduceMotion = prefs.value("view/reduceMotion", false).toBool();
  colorMode = prefs.value("view/theme").toString();
  if (colorMode != "light" && colorMode != "dark" && colorMode != "system")
    colorMode = prefs.value("view/dark", true).toBool() ? "dark" : "light";
  systemDark = originalDark;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
  auto *hints = QGuiApplication::styleHints();
  auto prefersDark = [](Qt::ColorScheme scheme) {
    return scheme == Qt::ColorScheme::Unknown ? originalDark
                                              : scheme == Qt::ColorScheme::Dark;
  };
  systemDark = prefersDark(hints->colorScheme());
  // Apply after Qt has finished processing the platform palette change.
  connect(
      hints, &QStyleHints::colorSchemeChanged, this,
      [this, prefersDark](Qt::ColorScheme scheme) {
        systemDark = prefersDark(scheme);
        if (colorMode == "system")
          applyAppearance();
      },
      Qt::QueuedConnection);
#endif
}

void Window::applyAppearance() {
  const bool dark = colorMode == "system" ? systemDark : colorMode == "dark";
  updateGeneralSummary();
  paletteFor(dark);
  typography();
}

void Window::updateGeneralSummary() {
  const auto code = language::effective(language::preference());
  const auto name = code == "en" ? QStringLiteral("English")
                                 : QStringLiteral("Deutsch");
  auto summary = name + QStringLiteral(" · ") + themeName(colorMode);
  if (colorMode == "system")
    summary += tr(" · %1").arg(themeName(systemDark ? "dark" : "light"));
  general->setAccessibleDescription(summary);
}

QWidget *Window::generalSettings() {
  auto d = new QWidget;
  d->setObjectName("generalPage");
  auto col = new QVBoxLayout(d);
  col->setContentsMargins(0, 0, 0, 0);
  col->setSpacing(8);
  auto divider = [col] {
    auto rule = new QFrame;
    rule->setObjectName("settingDivider");
    rule->setFixedHeight(1);
    col->addSpacing(4);
    col->addWidget(rule);
    col->addSpacing(4);
  };

  auto selector = [col, d](const QString &key) {
    auto row = new QHBoxLayout;
    auto label = new QLabel;
    label->setObjectName("settingLabel");
    auto box = new dialog::Choice;
    box->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    box->setObjectName(key);
    box->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    box->setMinimumWidth(qMax(200, 12 * d->fontMetrics().height()));
    label->setBuddy(box);
    row->addWidget(label, 1);
    row->addWidget(box);
    col->addLayout(row);
    return std::pair{label, box};
  };
  auto [languageLabel, choice] = selector("language");
  choice->addItem(tr("Systemeinstellung"), "system");
  choice->addItem("Deutsch", "de");
  choice->addItem("English", "en");
  choice->setCurrentIndex(choice->findData(language::preference()));
  auto [viewLabel, mode] = selector("viewMode");
  viewMode = mode;
  mode->addItem(QString(), "full");
  mode->addItem(QString(), "minimal");
  auto saved = QSettings("ScopeFS", "Desktop").value("view/mode");
  mode->setCurrentIndex(qMax(0, mode->findData(saved)));
  auto viewHint = dialog::note({});
  col->addWidget(viewHint);
  divider();

  auto scheme = new QLabel;
  scheme->setObjectName("settingLabel");
  col->addWidget(scheme);
  auto choices = new QHBoxLayout;
  choices->setSpacing(8);
  auto group = new QButtonGroup(d);
  for (auto mode : {"light", "dark", "system"}) {
    auto option = new ThemeOption(mode);
    choices->addWidget(option, 1);
    group->addButton(option);
    option->setChecked(colorMode == mode);
  }
  col->addLayout(choices);
  auto note = dialog::note({});
  col->addWidget(note);
  divider();

  auto motion = new QCheckBox;
  motion->setObjectName("reduceMotion");
  motion->setChecked(Controls::reduceMotion);
  col->addWidget(motion, 0, Qt::AlignLeft);
  col->addStretch();

  auto translate = [=] {
    languageLabel->setText(tr("Sprache"));
    choice->setAccessibleName(languageLabel->text());
    choice->setItemText(0, tr("Systemeinstellung"));
    viewLabel->setText(tr("Ansicht"));
    mode->setAccessibleName(viewLabel->text());
    mode->setItemText(0, tr("Vollständig"));
    mode->setItemText(1, tr("Minimal"));
    viewHint->setText(tr("Die Minimalansicht zeigt Freigaben und Ignorefile. "
                         "Mit „Zurück“ öffnest du die gewählte Ansicht."));
    mode->setAccessibleDescription(viewHint->text());
    scheme->setText(tr("Farbschema"));
    for (auto *option : group->buttons())
      option->setText(themeName(option->objectName()));
    note->setText(
        tr("Die Systemeinstellung übernimmt das Farbschema deines Desktops."));
    motion->setText(tr("Animationen reduzieren"));
  };
  translate();
  connect(this, &Window::languageChanged, d, translate);
  connect(choice, &QComboBox::currentIndexChanged, d, [this, choice] {
    const auto code = choice->currentData().toString();
    QSettings("ScopeFS", "Desktop").setValue("view/language", code);
    language::apply(code);
    emit languageChanged();
    trayState = {};
    skippedNotice->clear();
    render();
    tree->viewport()->update();
    if (!minimal() && tabs->currentIndex() == 2) {
      emit statusUpdated();
      log();
    }
  });
  connect(group, &QButtonGroup::buttonToggled, d,
          [this](QAbstractButton *option, bool checked) {
            if (!checked)
              return;
            colorMode = option->objectName();
            QSettings("ScopeFS", "Desktop").setValue("view/theme", colorMode);
            applyAppearance();
          });
  connect(motion, &QCheckBox::toggled, d, [this](bool on) {
    Controls::reduceMotion = on;
    QSettings("ScopeFS", "Desktop").setValue("view/reduceMotion", on);
    if (on) {
      if (coverFade.state() == QAbstractAnimation::Running)
        coverFade.setCurrentTime(coverFade.duration());
      finishPageReveal();
    }
  });
  return d;
}

QIcon Window::glyph(QString key) const {
  const bool dark = palette().base().color().lightness() < 128;
  static QHash<QString, QIcon> cache;
  const auto id = (dark ? "dark/" : "light/") + key;
  if (auto existing = cache.constFind(id); existing != cache.cend())
    return existing.value();
  auto icon = lineIcon([&](QPainter &p) {
    QColor stroke(dark ? "#A5A9B7" : "#596078");
    if (key == "renameVolume")
      stroke = QColor(dark ? "#BCBECA" : "#56596B");
    if (key == "copied")
      stroke = QColor(dark ? "#A1CFBC" : "#35725D");
    if (key == "edit" || key == "settings" || key == "new" ||
        key == "permissions" || key == "copyPath")
      stroke = QColor(dark ? "#BAAEFF" : "#6354B4");
    if (key == "stopLocal" || key == "deleteVolume")
      stroke = QColor(dark ? "#EEACB0" : "#AA4553");
    if (key == "volume" || key == "network")
      stroke = QColor(dark ? "#AFAFDC" : "#63659D");
    const bool rowAction =
        key == "edit" || key == "renameVolume" || key == "deleteVolume";
    p.setPen(QPen(stroke, rowAction ? 1.8 : 1.55, Qt::SolidLine, Qt::RoundCap,
                  Qt::RoundJoin));
    if (key == "volume") {
      p.drawPolygon(QPolygonF{{2, 8}, {12, 3}, {22, 8}, {12, 13}});
      for (int y : {12, 16})
        p.drawPolyline(
            QPolygonF{{2., double(y)}, {12., y + 5.}, {22., double(y)}});
    } else if (key == "renameVolume") {
      p.drawPolygon(QPolygonF{{4, 15}, {16, 3}, {21, 8}, {9, 20}, {3, 21}});
      p.drawLine(13, 6, 18, 11);
    } else if (key == "deleteVolume") {
      p.drawLine(3, 6, 21, 6);
      p.drawPolyline(QPolygonF{{9, 6}, {9, 3}, {15, 3}, {15, 6}});
      p.drawPolyline(QPolygonF{{5, 6}, {6, 20}, {7, 21}, {17, 21},
                               {18, 20}, {19, 6}});
      p.drawLine(10, 10, 10, 17);
      p.drawLine(14, 10, 14, 17);
    } else if (key == "edit") {
      p.drawPolygon(QPolygonF{{4, 2}, {14, 2}, {20, 8}, {20, 22}, {4, 22}});
      p.drawPolyline(QPolygonF{{14, 2}, {14, 8}, {20, 8}});
      p.drawLine(8, 15, 16, 15);
    } else if (key == "settings") {
      p.translate(12, 12);
      p.drawEllipse(QPointF(0, 0), 3.25, 3.25);
      QPainterPath edge;
      edge.moveTo(-2.2, -9.6);
      for (int i = 0; i < 6; ++i) {
        QTransform t;
        t.rotate(i * 60);
        auto pt = [&](double x, double y) { return t.map(QPointF(x, y)); };
        edge.quadTo(pt(-2.05, -10.65), pt(-1.1, -10.65));
        edge.lineTo(pt(1.1, -10.65));
        edge.quadTo(pt(2.05, -10.65), pt(2.2, -9.6));
        edge.lineTo(pt(2.45, -8.25));
        edge.quadTo(pt(2.5, -7.95), pt(3, -7.75));
        edge.quadTo(pt(4.15, -7.2), pt(5.2, -6.45));
        edge.quadTo(pt(5.6, -6.1), pt(6, -6.28));
        edge.lineTo(pt(7.21, -6.705));
      }
      edge.closeSubpath();
      p.drawPath(edge);
    } else if (key == "new") {
      p.setPen(QPen(stroke, 2, Qt::SolidLine, Qt::RoundCap));
      p.drawLine(12, 5, 12, 19);
      p.drawLine(5, 12, 19, 12);
    } else if (key == "settingsBack") {
      p.drawPolyline(QPolygonF{{11, 5}, {4, 12}, {11, 19}});
      p.drawLine(4, 12, 20, 12);
    } else if (key == "permissions") {
      p.drawLine(3, 7, 6, 7);
      p.drawLine(11, 7, 21, 7);
      p.drawLine(3, 17, 13, 17);
      p.drawLine(18, 17, 21, 17);
      p.drawEllipse(QPointF(8.5, 7), 2.5, 2.5);
      p.drawEllipse(QPointF(15.5, 17), 2.5, 2.5);
    } else if (key == "copyPath") {
      p.drawRoundedRect(QRectF(8, 8, 13, 13), 2.5, 2.5);
      QPainterPath back;
      back.moveTo(5, 16);
      back.quadTo(3, 16, 3, 13.5);
      back.lineTo(3, 5.5);
      back.quadTo(3, 3, 5.5, 3);
      back.lineTo(13.5, 3);
      back.quadTo(16, 3, 16, 5);
      p.drawPath(back);
    } else if (key == "copied") {
      p.setPen(QPen(stroke, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
      p.drawPolyline(QPolygonF{{4, 12}, {9.5, 17.5}, {20, 6}});
    } else if (key == "network") {
      for (QPoint pt : {QPoint(5, 12), QPoint(18, 5), QPoint(18, 19)})
        p.drawEllipse(pt, 3, 3);
      p.drawLine(8, 10, 15, 6);
      p.drawLine(8, 14, 15, 18);
    } else if (key == "connect") {
      p.drawEllipse(QPointF(7, 12), 4, 4);
      p.drawLine(11, 12, 21, 12);
      p.drawLine(17, 12, 17, 16);
      p.drawLine(21, 12, 21, 15);
    } else if (key == "stopLocal") {
      p.drawEllipse(QPointF(12, 12), 9, 9);
      p.setBrush(stroke);
      p.setPen(Qt::NoPen);
      p.drawRoundedRect(QRectF(8.5, 8.5, 7, 7), 1.6, 1.6);
    } else if (key == "general") {
      for (int y : {5, 12, 19}) {
        const int x = y == 12 ? 15 : 9;
        p.drawLine(3, y, x - 2, y);
        p.drawEllipse(QPointF(x, y), 2, 2);
        p.drawLine(x + 2, y, 21, y);
      }
    } else if (key == "folder") {
      p.drawPolygon(
          QPolygonF{{2, 5}, {9, 5}, {12, 8}, {22, 8}, {22, 19}, {2, 19}});
      p.drawLine(2, 10, 22, 10);
    }
  });
  cache.insert(id, icon);
  return icon;
}

void Window::paletteFor(bool dark) {
  const auto pal = themePalette(dark);
  QApplication::setPalette(pal);
  setPalette(pal);
  for (auto *w : findChildren<QWidget *>())
    w->setPalette(pal);

  auto css = QString::fromLatin1(R"QSS(
    QWidget#canvas,QWidget#settingsPage,QMainWindow,QDialog {background:palette(base);}
    QLabel,QCheckBox,QTabBar,QListWidget {color:palette(text);}
    QSplitter::handle {background:@edge;}
    QWidget#rail {background:@rail;}
    QLabel#volumeSection,QLabel#settingsSection,QLabel#caption,QLabel#shareTarget,QLabel#skippedNotice,QLabel#fileStats {color:@muted;}
    QLabel#menuTitle {color:@accent;font-weight:bold;}
    QLabel#notice {background:@raised;padding:8px 10px;border-radius:7px;color:palette(text);}
    QLineEdit,QPlainTextEdit,QComboBox,QPushButton {
      color:palette(text);background:@raised;
      border:1px solid @edge;border-radius:8px;padding:6px 12px;
    }
    QPushButton {font-weight:600;}
    QLineEdit,QPlainTextEdit {background:@rail;padding:7px 9px;}
    QComboBox {padding-right:25px;}
    QComboBox::drop-down {width:23px;border:none;}
    QPushButton:hover,QComboBox:hover {background:@hover;}
    QPushButton:pressed {background:@edge;}
    QPushButton:focus,QComboBox:focus,QLineEdit:focus,QPlainTextEdit:focus {border-color:@accent;}
    QPushButton:disabled,QComboBox:disabled {background:@surface;border-color:@edge;color:@dim;}
    QPushButton#clearMarks,QPushButton#folder {
      background:transparent;border-color:transparent;color:@muted;
    }
    QPushButton#new,QPushButton#settings,QPushButton#edit,QPushButton#renameVolume,QPushButton#deleteVolume {
      padding:0;background:transparent;border-color:transparent;border-radius:7px;
    }
    QPushButton#settings:hover,QPushButton#edit:hover,QPushButton#renameVolume:hover {background:@raised;}
    QPushButton#settings:checked {background:@tint;}
    QPushButton#deleteVolume:hover {background:@stopFill;}
    QPushButton#edit:pressed,QPushButton#renameVolume:pressed,QPushButton#settings:pressed,QPushButton#new:enabled:pressed {background:@edge;}
    QPushButton#deleteVolume:pressed {background:@stopEdge;}
    QPushButton#settings:focus {border-color:@accent;}
    QWidget#settingsMenu QPushButton {
      background:transparent;border-color:transparent;text-align:left;
      padding:10px 12px;border-radius:9px;
    }
    QWidget#settingsMenu QPushButton:hover {background:@hover;}
    QWidget#settingsMenu QPushButton:checked {background:@tint;color:@accent;}
    QWidget#settingsMenu QPushButton:focus {border-color:@selectedEdge;}
    QWidget#settingsMenu QPushButton:disabled {color:@dim;}
    QFrame#settingDivider {background:@edge;}
    QPushButton#new:enabled {background:@tint;}
    QPushButton#new:enabled:hover {border-color:@selectedEdge;}
    QPushButton#copyPath {padding:0;border-radius:9px;}
    QPushButton#copyPath:enabled {background:@tint;border-color:transparent;}
    QPushButton#copyPath:enabled:hover {border-color:@selectedEdge;}
    QPushButton#copyPath:enabled:pressed {background:@hover;}
    QPushButton#copyPath:enabled:focus {border-color:@accent;}
    QPushButton#clearMarks:hover,QPushButton#folder:hover {
      background:@hover;color:palette(text);
    }
    QPushButton#permissions,QPushButton#acceptVolume {
      padding:6px 13px;
    }
    QPushButton#acceptVolume:enabled {
      color:@onAccent;background:@accent;border-color:@accent;
    }
    QPushButton#acceptVolume:enabled:hover {
      background:@accentHover;border-color:@accentHover;
    }
    QPushButton#permissions:enabled {color:@accent;background:@tint;border-color:@tint;}
    QPushButton#permissions:enabled:hover {border-color:@accent;}
    QPushButton#stopLocal {padding:7px 13px;background:@stopFill;color:@danger;border-color:@stopEdge;border-radius:9px;}
    QPushButton#stopLocal:enabled:hover {border-color:@danger;}
    QPushButton#settingsBack {background:@surface;color:palette(text);}
    QPushButton#settingsBack:hover {background:@hover;}
    QPushButton#new:enabled:focus,
    QPushButton#stopLocal:focus,QPushButton#permissions:enabled:focus,QPushButton#settingsBack:focus {border-color:@accent;}
    QPushButton#saveCredentials:enabled:focus,
    QPushButton#acceptVolume:enabled:focus {border-color:palette(text);}
    QPushButton#hide,QPushButton#stopLocal:hover {color:@danger;}
    QListWidget#profiles {background:transparent;border:none;outline:0;}
    QListWidget#profiles::item {background:@surface;border-radius:9px;padding:9px 7px 9px 61px;margin:2px 0;}
    QListWidget#profiles::item:hover {background:@hover;}
    QListWidget#profiles::item:selected {background:@tint;color:@accent;}
    QTabBar::tab {color:@muted;padding:7px 12px;margin:0 3px 0 0;border-radius:8px;}
    QTabBar::tab:hover {color:palette(text);background:@hover;}
    QTabBar::tab:selected {background:@tint;color:@accent;}
    QTreeView#tree,QTableWidget {border:1px solid @edge;border-radius:13px;background:@surface; padding:8px;
      gridline-color:@edge;selection-background-color:@tint;selection-color:palette(text);outline:0;}
    QTreeView#tree::item:hover {background:@hover;border-radius:5px;}
    QTreeView#tree::item {padding:0px 6px;}
    QToolTip {
      color:palette(text);background:@raised;border:1px solid @outline;padding:4px 6px;
    }
    QHeaderView::section {padding:7px 4px;background:@raised;color:@muted;border:none;}
    QDialog QPushButton {padding:5px 12px;}
    QDialog[sheet="true"] {border:1px solid @edge;border-radius:13px;background:palette(base);}
    QDialog[sheet="true"] QDialogButtonBox QPushButton:default {background:@tint;color:@accent;border-color:@tint;}
    QDialog[sheet="true"] QDialogButtonBox QPushButton:default:hover {border-color:@accent;}
    QLabel#credentialStatus {background:@raised;color:@muted;border-radius:6px;padding:4px 8px;}
    QWidget#credentialsPage QLineEdit:read-only {background:transparent;border-color:transparent;padding:8px 0;}
    QWidget#credentialsPage QLineEdit:read-only:focus {color:@accent;}
    QPushButton#saveCredentials:enabled {background:@accent;color:@onAccent;border-color:@accent;}
    QPushButton#saveCredentials:enabled:hover {background:@accentHover;border-color:@accentHover;}
    QLabel#dialogTitle,QLabel#settingLabel {font-weight:600;color:palette(text);}
    QDialog QPlainTextEdit {padding:12px;}
    QDialog QTabBar::tab {padding:6px 12px;}
    QFrame#rightsMenu {border:1px solid @edge;background:@raised;border-radius:9px;}
    QCheckBox {spacing:8px;padding:4px;}
    QCheckBox:hover {color:@accent;background:@hover;border-radius:4px;}
    QAbstractItemView {background:palette(base);color:palette(text);}
    QMenu {background:@raised;color:palette(text);border:1px solid @outline;padding:5px;}
    QMenu::item {padding:6px 24px 6px 12px;border-radius:5px;}
    QMenu::item:disabled {color:@muted;}
    QMenu::item:selected {background:@tint;color:@accent;}
    QMenu::separator {height:1px;background:@outline;margin:5px 8px;}
    QScrollBar:vertical {width:7px;background:transparent;}
    QScrollBar::handle:vertical {background:@outline;border-radius:3px;min-height:28px;}
    QScrollBar::handle:vertical:hover {background:@muted;}
    QScrollBar::handle:vertical:disabled {background:transparent;}
    QScrollBar::add-line:vertical,QScrollBar::sub-line:vertical {height:0;}
  )QSS");
  css.replace("@rail", dark ? "#13141A" : "#F3F4F9")
      .replace("@surface", dark ? "#1E1F28" : "#FFFFFF")
      .replace("@raised", dark ? "#262730" : "#F6F6FA")
      .replace("@edge", dark ? "#343540" : "#E1E2EB")
      .replace("@stopFill", dark ? "#302429" : "#FFF4F4")
      .replace("@stopEdge", dark ? "#55363F" : "#F2D5D9")
      .replace("@outline", dark ? "#4C4D60" : "#CCCFDC")
      .replace("@selectedEdge", dark ? "#50496B" : "#CFC9EE")
      .replace("@dim", dark ? "#9092A5" : "#707387")
      .replace("@muted", dark ? "#A6A9BB" : "#606479")
      .replace("@hover", dark ? "#2D2E3A" : "#EEEEF6")
      .replace("@accentHover", dark ? "#CDC4FF" : "#52429D")
      .replace("@accent", dark ? "#BBAFFF" : "#6150B0")
      .replace("@onAccent", dark ? "#261F47" : "#FBFBFE")
      .replace("@tint", dark ? "#312E49" : "#ECE9FD")
      .replace("@danger", dark ? "#F1AEB8" : "#AB3848");
  css.replace("palette(base)", pal.base().color().name())
      .replace("palette(text)", pal.text().color().name());
  setStyleSheet(css);
  copyPath->setIcon(glyph(copyFeedback->isActive() ? "copied" : "copyPath"));
  for (auto id : {"edit", "settings", "stopLocal", "renameVolume",
                  "deleteVolume", "permissions", "new", "settingsBack", "general", "connect"})
    findChild<QPushButton *>(id)->setIcon(glyph(id));
  QSignalBlocker block(profiles);
  for (int row = 0; row < profiles->count(); row++)
    profiles->item(row)->setIcon(glyph("volume"));
}

namespace {
// Paint the dimming inside the parent. This also works without a compositor.
class Scrim final : public QWidget {

public:
  explicit Scrim(QWidget *parent) : QWidget(parent) {
    setObjectName("scrim");
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setGeometry(parent->rect());
    parent->installEventFilter(this);
    show();
    raise();
  }

protected:
  bool eventFilter(QObject *obj, QEvent *e) override {
    if (e->type() == QEvent::Resize && obj == parentWidget())
      setGeometry(parentWidget()->rect());
    return false;
  }
  void paintEvent(QPaintEvent *) override {
    const int opacity = palette().base().color().lightness() < 128 ? 105 : 59;
    QPainter(this).fillRect(rect(), QColor(7, 8, 15, opacity));
  }
};
} // namespace

void Window::prepareDialog(QDialog *d) {
  d->setProperty("sheet", true);
  d->setFont(font());
  auto frame = new WindowFrame(d);
  connect(frame, &WindowFrame::interacting, d, [d] {
    if (auto enter = d->findChild<QPropertyAnimation *>("enter"))
      delete enter;
  });
  d->installEventFilter(this);
}

bool Window::ask(QWidget *parent, QString title, QString text,
                 QDialogButtonBox::StandardButton action) {
  dialog::Prompt prompt(parent, title, text, action);
  prepareDialog(&prompt);
  auto buttons = prompt.findChild<QDialogButtonBox *>();
  buttons->button(QDialogButtonBox::Cancel)->setText(tr("Abbrechen"));
  if (action == QDialogButtonBox::Discard)
    buttons->button(action)->setText(tr("Entfernen"));
  return prompt.exec() == QDialog::Accepted;
}

bool Window::eventFilter(QObject *watched, QEvent *event) {
  if ((watched == sections && (event->type() == QEvent::Resize ||
                               event->type() == QEvent::Show)) ||
      (event->type() == QEvent::LayoutRequest &&
       (watched == split->widget(0) ||
        watched == static_cast<QScrollArea *>(sections->currentWidget())->widget())))
    updatePageMinimum();
  if (watched == windowHandle() && nativeResize.isActive() && event->spontaneous() &&
      (event->type() == QEvent::WindowStateChange || event->type() == QEvent::Resize)) {
    // Finish after Qt has applied the configure. Sending a different size
    // while maximized would violate the compositor's current configuration.
    restored = windowHandle()->windowState() == Qt::WindowNoState;
    nativeResize.start(0);
  }
  auto d = qobject_cast<QDialog *>(watched);
  if (!d || !d->property("sheet").toBool())
    return QMainWindow::eventFilter(watched, event);
  if (event->type() == QEvent::WindowStateChange && d->isMaximized()) {
    if (auto enter = d->findChild<QPropertyAnimation *>("enter"))
      enter->stop();
    d->clearMask();
  }
  if (!d->isMaximized() &&
      (event->type() == QEvent::Resize || event->type() == QEvent::Show)) {
    QPainterPath edge;
    edge.addRoundedRect(QRectF(d->rect()), 13, 13);
    d->setMask(QRegion(edge.toFillPolygon().toPolygon()));
  }
  if (event->type() == QEvent::Show) {
    auto parent = d->parentWidget()->window();
    auto area = parent->screen()->availableGeometry();
    auto center = parent->mapToGlobal(parent->rect().center());
    QRect placed(QPoint(), d->size());
    placed.moveCenter(center);
    int x = qBound(area.left(), placed.x(),
                   qMax(area.left(), area.right() - d->width() + 1));
    int y = qBound(area.top(), placed.y(),
                   qMax(area.top(), area.bottom() - d->height() + 1));
    QPoint end(x, y);
    auto veil = new Scrim(parent);
    connect(d, &QDialog::finished, veil, &QObject::deleteLater);
    connect(d, &QObject::destroyed, veil, &QObject::deleteLater);
    slide(d, end, qMin(12, y - area.top()));
  }
  return QMainWindow::eventFilter(watched, event);
}

void Window::slide(QWidget *w, QPoint end, int offset) {
  if (!offset ||
      style()->styleHint(QStyle::SH_Widget_Animation_Duration) <= 0) {
    w->move(end);
    return;
  }
  auto animation = new QPropertyAnimation(w, "pos", w);
  animation->setObjectName("enter");
  animation->setDuration(qAbs(offset) > 8 ? 155 : 125);
  animation->setEasingCurve(QEasingCurve::OutCubic);
  auto start = end - QPoint(0, offset);
  w->move(start);
  animation->setStartValue(start);
  animation->setEndValue(end);
  // Start after the initial paint. Software-rendered desktops can spend
  // longer than the entire transition laying out a newly mapped window.
  QTimer::singleShot(20, animation, [animation] {
    animation->start(QAbstractAnimation::DeleteWhenStopped);
  });
}
