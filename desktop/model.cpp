#include "model.h"
#include "graphics.h"
void Client::call(QString method, Obj params, Done done) {
  auto *s = new QLocalSocket(this);
  auto packet =
      QJsonDocument(
          Obj{{"v", 1}, {"id", "qt"}, {"method", method}, {"params", params}})
          .toJson(QJsonDocument::Compact) +
      '\n';
  auto finish = [this, s, done](QJsonValue v, Obj error) {
    if (s->property("done").toBool())
      return;
    s->setProperty("done", true);
    s->deleteLater();
    // A reply may open a modal window. Finish the socket notification before
    // a nested event loop can delete the socket or re-enter its read handler.
    QMetaObject::invokeMethod(
        this, [done, v, error] { done(v, error); }, Qt::QueuedConnection);
  };
  auto fail = [finish] {
    finish({}, {{"code", "OFFLINE"},
                {"message", tr("Dienst nicht erreichbar. Status unbekannt.")}});
  };
  connect(s, &QLocalSocket::connected, s, [s, packet] { s->write(packet); });
  connect(s, &QLocalSocket::errorOccurred, s, [fail](auto) { fail(); });
  connect(s, &QLocalSocket::readyRead, s, [s, finish, fail] {
    if (s->bytesAvailable() > 1048576) {
      fail();
      return;
    }
    if (!s->canReadLine())
      return;
    auto r = QJsonDocument::fromJson(s->readLine()).object();
    if (r["v"].toInt() != 1 || r["id"] != "qt") {
      fail();
      return;
    }
    finish(r["result"], r["error"].toObject());
  });
  QTimer::singleShot(30000, s, fail);
  s->connectToServer(qEnvironmentVariable("XDG_RUNTIME_DIR") +
                     "/scopefs/control.sock");
}
void Tree::reset(Obj p, bool agent) {
  beginResetModel();
  ++generation;
  requests = 0;
  draft = p;
  preview = agent;
  root.reset();
  if (!p.isEmpty()) {
    root = std::make_unique<Item>();
    root->dir = true;
    root->path = "/";
  }
  endResetModel();
  if (root)
    fetchMore(index(0, 0));
}
QModelIndex Tree::index(int row, int col, const QModelIndex &p) const {
  if (!hasIndex(row, col, p))
    return {};
  return createIndex(row, col,
                     p.isValid() ? item(p)->children[row].get() : root.get());
}
QModelIndex Tree::parent(const QModelIndex &i) const {
  if (!i.isValid())
    return {};
  auto *p = item(i)->up;
  return p ? createIndex(p->row, 0, p) : QModelIndex();
}
int Tree::rowCount(const QModelIndex &p) const {
  if (p.column() > 0)
    return 0;
  return p.isValid() ? int(item(p)->children.size()) : int(bool(root));
}
bool Tree::hasChildren(const QModelIndex &p) const {
  if (!p.isValid())
    return bool(root);
  return p.column() == 0 && item(p)->dir &&
         (canFetchMore(p) || item(p)->busy || rowCount(p) > 0);
}
bool Tree::canFetchMore(const QModelIndex &i) const {
  if (!i.isValid() || i.column() != 0)
    return false;
  auto n = item(i);
  return !excluded(i) && n->dir && !n->busy && n->offset >= 0;
}
void Tree::fetchMore(const QModelIndex &i) {
  if (!canFetchMore(i))
    return;
  auto n = item(i);
  n->busy = true;
  ++requests;
  client->call("tree.list",
               {{"draft", draft},
                {"path", n->path},
                {"preview", preview},
                {"offset", n->offset}},
               [this, n, i, g = generation](QJsonValue value, Obj error) {
                 if (g != generation)
                   return;
                 --requests;
                 auto v = value.toObject();
                 if (!error.isEmpty()) {
                   n->busy = false;
                   n->offset = -1;
                   emit problem(error["message"].toString());
                   return;
                 }
                 if (preview && n == root.get() && !v.contains("rights")) {
                   beginResetModel();
                   root.reset();
                   ++generation;
                   endResetModel();
                   return;
                 }
                 n->rights = v["rights"].toArray();
                 n->offset = v["next"].toInt(-1);
                 Array rows = v["entries"].toArray();
                 int start = int(n->children.size());
                 if (!rows.isEmpty()) {
                   beginInsertRows(i, start, start + rows.size() - 1);
                   for (QJsonValue row : rows) {
                     auto a = std::make_unique<Item>();
                     a->up = n;
                     a->row = int(n->children.size());
                     a->dir = row["dir"].toBool();
                     a->path = (n == root.get() ? "/" : n->path + "/") +
                               row["name"].toString();
                     a->rights = row["rights"].toArray();
                     n->children.push_back(std::move(a));
                   }
                   endInsertRows();
                 }
                 n->busy = false;
                 emit dataChanged(i, i);
                 emit page(i, v["skipped"].toInt());
               });
}
static QIcon projectIcon(bool folder) {
  return lineIcon([folder](QPainter &p) {
    const bool dark = qApp->palette().base().color().lightness() < 128;
    QColor stroke(folder ? (dark ? "#B3B7DF" : "#6B70A3")
                         : (dark ? "#969CA9" : "#6C7382"));
    p.setPen(QPen(stroke, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    if (folder) {
      auto fill = stroke;
      fill.setAlpha(35);
      p.setBrush(fill);
      QPainterPath shape;
      shape.moveTo(2, 6);
      shape.quadTo(2, 4, 4, 4);
      shape.lineTo(9, 4);
      shape.lineTo(12, 7);
      shape.lineTo(20, 7);
      shape.quadTo(22, 7, 22, 9);
      shape.lineTo(22, 18);
      shape.quadTo(22, 20, 20, 20);
      shape.lineTo(4, 20);
      shape.quadTo(2, 20, 2, 18);
      shape.closeSubpath();
      p.drawPath(shape);
    } else {
      p.drawPolygon(QPolygonF{{5, 2}, {14, 2}, {19, 7}, {19, 22}, {5, 22}});
      p.drawPolyline(QPolygonF{{14, 2}, {14, 7}, {19, 7}});
      p.drawLine(8, 12, 15, 12);
      p.drawLine(8, 16, 13, 16);
    }
  });
}
static QString ancestor(QString path) {
  if (path == "/")
    return {};
  return path.left(qMax<qsizetype>(1, path.lastIndexOf('/')));
}
static QString prefix(const QString &path) {
  return path == "/" ? path : path + '/';
}
bool Tree::selected(const QString &path) const {
  for (auto p = path; !p.isEmpty(); p = ancestor(p)) {
    auto it = marks.constFind(p);
    if (it != marks.cend())
      return it.value()["checked"].toBool();
  }
  return false;
}
bool Tree::excluded(const QModelIndex &i) const {
  return i.isValid() && item(i)->rights.at(0)["reason"] == "EXCLUDED";
}
Array Tree::selection() const {
  Array result;
  for (auto mark : marks)
    result.append(mark);
  return result;
}
void Tree::clearSelection() {
  marks.clear();
  emit marked();
}
Qt::ItemFlags Tree::flags(const QModelIndex &i) const {
  if (!i.isValid())
    return Qt::NoItemFlags;
  auto f = QAbstractItemModel::flags(i);
  if (!locked && !preview && !excluded(i) && item(i)->rights.size() == 5)
    f |= Qt::ItemIsUserCheckable;
  return f;
}
bool Tree::setData(const QModelIndex &i, const QVariant &value, int role) {
  if (role != Qt::CheckStateRole || !(flags(i) & Qt::ItemIsUserCheckable))
    return false;
  auto n = item(i);
  const auto p = n->path;
  const auto children = prefix(p);
  for (auto it = marks.lowerBound(children);
       it != marks.end() && it.key().startsWith(children);)
    it = marks.erase(it);
  marks.remove(p);
  bool on = value.toInt() == Qt::Checked;
  if (selected(ancestor(p)) != on)
    marks[p] = {{"path", p}, {"dir", n->dir}, {"checked", on}};
  emit dataChanged(i, i, {Qt::CheckStateRole});
  emit marked();
  return true;
}
QString Tree::summary(const QModelIndex &i) const {
  auto rights = item(i)->rights;
  if (rights.size() != 5)
    return {};
  auto yes = [&](int c) { return rights.at(c)["allowed"].toBool(); };
  if (excluded(i))
    return tr("Ausgeschlossen");
  if (!yes(0))
    return tr("Kein Zugriff");
  if (yes(1) && yes(2) && yes(3) && yes(4))
    return tr("Vollzugriff");
  if (yes(1) && yes(2) && yes(3))
    return tr("Bearbeiten");
  QStringList labels;
  if (yes(1))
    labels << tr("Lesen");
  if (yes(2))
    labels << tr("Schreiben");
  if (yes(3) && !yes(2))
    labels << tr("Erstellen");
  if (yes(4))
    labels << tr("Löschen");
  return labels.isEmpty() ? tr("Nur sichtbar") : labels.join(" · ");
}
QString Tree::explain(const QModelIndex &i, Qt::TextFormat format) const {
  if (!i.isValid())
    return {};
  const auto &rights = item(i)->rights;
  const bool tooltip = format == Qt::RichText;
  if (rights.size() != 5)
    return tr("Wird geprüft …");
  // A single unbroken filename can make Qt's entire table wider than
  // the screen. Limit only the visual version, in the tooltip's own font.
  auto displayPath = [tooltip](const QString &path) {
    if (!tooltip || path.isEmpty())
      return path;
    const QFontMetrics metrics(QToolTip::font());
    return metrics.elidedText(path, Qt::ElideMiddle,
                              34 * metrics.averageCharWidth());
  };
  if (excluded(i)) {
    const auto pattern = displayPath(rights.at(0)["rule_path"].toString());
    if (tooltip)
      return QStringLiteral("<qt><nobr><b>%1</b></nobr><br>%2</qt>")
          .arg(tr("Ausgeschlossen durch Ignorefile").toHtmlEscaped(),
               pattern.toHtmlEscaped());
    return tr("Durch ein Muster ausgeschlossen · %1").arg(pattern);
  }
  const QStringList labels{tr("Sichtbar"), tr("Lesen"), tr("Schreiben"),
                           tr("Erstellen"), tr("Löschen")};
  QStringList lines;
  if (tooltip) {
    const bool dark = qApp->palette().base().color().lightness() < 128;
    lines << QStringLiteral(
                 "<qt><style>th { color:%1; padding-bottom:6px; }"
                 ".yes { color:%2; font-weight:bold; }</style>"
                 "<table cellspacing='0' cellpadding='3'><tr>"
                 "<th align='left'>%3</th>"
                 "<th style='padding-left:16px; padding-right:16px'>%4</th>"
                 "<th align='left'>%5</th></tr>")
                 .arg(dark ? "#BBAFFF" : "#6150B0", dark ? "#94D9BC" : "#217153",
                      tr("Recht").toHtmlEscaped(), tr("Erlaubt").toHtmlEscaped(),
                      tr("Grund").toHtmlEscaped());
  }
  for (int c = 0; c < 5; ++c) {
    auto d = rights.at(c).toObject();
    const bool allowed = d["allowed"].toBool();
    const auto answer = allowed ? tr("Ja") : tr("Nein");
    const auto why = d["reason"].toString();
    const auto path = displayPath(d["rule_path"].toString());
    QString src = tr("keine Freigabe");
    if (why == "HIDDEN_ANCESTOR")
      src = tr("übergeordnetes Verzeichnis gesperrt · %1").arg(path);
    else if (why == "READ_ONLY")
      src = tr("Schreibschutz");
    else if (why.startsWith("EXPLICIT"))
      src = (d["scope"] == "self" ? tr("Eintrag %1") : tr("Teilbaum %1"))
                .arg(path);
    if (tooltip)
      lines << QStringLiteral("<tr><td>%1</td><td align='center' class='%2'>"
                              "%3</td><td>%4</td></tr>")
                   .arg(labels[c].toHtmlEscaped(), allowed ? "yes" : "no",
                        answer.toHtmlEscaped(), src.toHtmlEscaped());
    else
      lines << tr("%1  ·  %2  ·  %3").arg(labels[c], answer, src);
  }
  if (tooltip)
    return lines.join("") + "</table></qt>";
  return lines.join("\n");
}
QVariant Tree::data(const QModelIndex &i, int role) const {
  if (!i.isValid())
    return {};
  auto n = item(i);
  if (role == Qt::CheckStateRole && (flags(i) & Qt::ItemIsUserCheckable)) {
    auto key = prefix(n->path);
    auto it = marks.lowerBound(key);
    if (it != marks.cend() && it.key() == n->path)
      ++it;
    if (it != marks.cend() && it.key().startsWith(key))
      return Qt::PartiallyChecked;
    return selected(n->path) ? Qt::Checked : Qt::Unchecked;
  }
  if (role == Qt::AccessibleDescriptionRole)
    return explain(i);
  if (role == Qt::ToolTipRole)
    return explain(i, Qt::RichText);
  if (role == Qt::DecorationRole) {
    static QIcon folder, file;
    static QColor base;
    if (base != qApp->palette().base().color()) {
      base = qApp->palette().base().color();
      folder = projectIcon(true);
      file = projectIcon(false);
    }
    return n->dir ? folder : file;
  }
  if (role == Qt::DisplayRole)
    return n->up ? n->path.section('/', -1)
                 : QFileInfo(draft["source"].toString()).fileName();
  return {};
}
QSize RightsDelegate::sizeHint(const QStyleOptionViewItem &opt,
                               const QModelIndex &i) const {
  auto sz = QStyledItemDelegate::sizeHint(opt, i);
  sz.setHeight(qMax(sz.height(), opt.fontMetrics.height() + 14));
  return sz;
}
void RightsDelegate::paint(QPainter *p, const QStyleOptionViewItem &opt,
                           const QModelIndex &i) const {
  const auto *t = static_cast<const Tree *>(i.model());
  const auto text = t->summary(i) + ((i.flags() & Qt::ItemIsUserCheckable)
                                         ? QStringLiteral("  ▾")
                                         : QString());
  auto option = opt;
  const bool excluded = t->excluded(i);
  const bool dark = opt.palette.base().color().lightness() < 128;
  const bool allowed = t->item(i)->rights.at(0)["allowed"].toBool();
  const QColor muted(dark ? "#989EAE" : "#6C7081");
  auto f = opt.font;
  f.setPointSizeF(qMax(9., opt.font.pointSizeF() * .92));
  QFontMetrics fm(f);
  auto width = qMin(opt.rect.width() / 2, fm.horizontalAdvance(text) + 20);
  auto rect = opt.rect.adjusted(opt.rect.width() - width - 12, 0, -12, 0);
  option.rect.setRight(rect.left() - 6);
  if (t->preview) {
    // Keep names aligned between the editor and its read-only preview.
    auto style = opt.widget->style();
    int margin =
        style->pixelMetric(QStyle::PM_FocusFrameHMargin, &opt, opt.widget) + 1;
    option.rect.adjust(
        style->pixelMetric(QStyle::PM_IndicatorWidth, &opt, opt.widget) +
            2 * margin,
        0, 0, 0);
  } else if (t->locked || excluded || t->item(i)->rights.isEmpty()) {
    option.features |= QStyleOptionViewItem::HasCheckIndicator;
    option.state &= ~QStyle::State_Enabled;
    option.palette.setColor(QPalette::Disabled, QPalette::Text, muted);
    option.palette.setColor(QPalette::Text, muted);
    option.palette.setColor(QPalette::HighlightedText, muted);
  }
  p->save();
  if (opt.state & QStyle::State_Selected)
    p->fillRect(opt.rect, opt.palette.highlight());
  QStyledItemDelegate::paint(p, option, i);
  p->setRenderHint(QPainter::Antialiasing);
  p->setFont(f);
  const bool writable = t->item(i)->rights.at(2)["allowed"].toBool() ||
                        t->item(i)->rights.at(3)["allowed"].toBool() ||
                        t->item(i)->rights.at(4)["allowed"].toBool();
  p->setPen(t->locked && !t->preview ? muted
            : excluded               ? QColor(dark ? "#CCB69E" : "#855F36")
            : writable && allowed    ? QColor(dark ? "#C6C7EE" : "#565693")
            : allowed                ? QColor(dark ? "#A4BFBA" : "#446A65")
                                     : muted);
  p->drawText(rect.adjusted(0, 0, -4, 0), Qt::AlignVCenter | Qt::AlignRight,
              fm.elidedText(text, Qt::ElideRight, rect.width() - 8));
  p->restore();
}

bool RightsDelegate::editorEvent(QEvent *event, QAbstractItemModel *model,
                                 const QStyleOptionViewItem &opt,
                                 const QModelIndex &idx) {
  if (event->type() == QEvent::MouseButtonRelease &&
      (idx.flags() & Qt::ItemIsUserCheckable)) {
    const auto *mouse = static_cast<QMouseEvent *>(event);
    auto font = opt.font;
    font.setPointSizeF(qMax(9., font.pointSizeF() * .92));
    const auto width =
        qMin(opt.rect.width() / 2,
             QFontMetrics(font).horizontalAdvance(
                 static_cast<Tree *>(model)->summary(idx) + "  ▾") +
                 20);
    if (mouse->button() == Qt::LeftButton &&
        mouse->position().x() >= opt.rect.right() - width - 12) {
      emit choose(idx, mouse->globalPosition().toPoint());
      return true;
    }
  }
  return QStyledItemDelegate::editorEvent(event, model, opt, idx);
}
