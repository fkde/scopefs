#include "language.h"
#include "dialog.h"
#include "window.h"

using dialog::note;
namespace {
QStringList lines(const Array &a) {
  QStringList list;
  for (auto v : a)
    list << v.toString();
  return list;
}
} // namespace

void Window::editVolume(QString folder) {
  const bool create = !folder.isEmpty();
  const bool locked = !create && state == "active";
  const auto key = id;
  const auto revision = rev;
  if (pending || (!create && !locked && state != "inactive"))
    return;
  auto d = new QDialog(this);
  d->setObjectName("editor");
  d->setAttribute(Qt::WA_DeleteOnClose);
  d->setWindowTitle(create
                        ? tr("Projekt hinzufügen")
                        : tr("Ignorefile · %1").arg(draft["name"].toString()));
  prepareDialog(d);
  auto col = new QVBoxLayout(d);
  col->setContentsMargins(20, 8, 20, 20);
  col->setSpacing(10);
  QLineEdit *title = nullptr;
  if (create) {
    col->addWidget(note(folder));
    col->addWidget(note(tr("Name")));
    title = new QLineEdit(QFileInfo(folder).fileName());
    title->setObjectName("volumeName");
    title->setPlaceholderText(tr("z. B. Example"));
    title->setMaxLength(128);
    col->addWidget(title);
    col->addSpacing(7);
  }
  col->addWidget(note(create ? tr("Ignorefile")
                             : tr("ScopeFS speichert die Muster intern und "
                                  "blendet passende Dateien und Ordner aus.")));
  auto patterns = new QPlainTextEdit;
  patterns->setObjectName("patterns");
  patterns->setAccessibleName(tr("Ignorefile"));
  auto code = QFontDatabase::systemFont(QFontDatabase::FixedFont);
  code.setPointSizeF(font().pointSizeF());
  patterns->setFont(code);
  patterns->setTabChangesFocus(true);
  patterns->setLineWrapMode(QPlainTextEdit::NoWrap);
  patterns->setPlaceholderText(".env\n.gitea/deploy.yaml\n*.log\n**/cache/*");
  auto previous = lines(create ? defaults : draft["exclude"].toArray());
  patterns->setReadOnly(locked);
  if (locked)
    col->addWidget(note(tr("Das Ignorefile ist schreibgeschützt, solange die "
                           "Freigabe aktiv ist.")));
  patterns->setPlainText(previous.join("\n"));
  col->addWidget(patterns, 1);
  col->addWidget(
      note(tr("Ein Muster pro Zeile. Groß- und Kleinschreibung spielt keine Rolle. "
              "*.log gilt überall, .gitea/deploy.yaml ab dem Projektordner. "
              "* und ? gelten innerhalb eines Namens, ** über mehrere Ebenen.")));
  auto problem = note({}, "notice");
  problem->hide();
  col->addWidget(problem);
  auto buttons = new QHBoxLayout;
  col->addSpacing(6);
  col->addLayout(buttons);
  buttons->addStretch();
  auto cancel = new QPushButton(tr("Abbrechen"));
  auto ok = new QPushButton(create ? tr("Hinzufügen") : tr("Übernehmen"));
  ok->setObjectName("acceptVolume");
  ok->setDefault(true);
  buttons->addWidget(cancel);
  buttons->addWidget(ok);
  if (locked) {
    ok->setEnabled(false);
    ok->hide();
    cancel->setText(tr("Schließen"));
  }
  connect(cancel, &QPushButton::clicked, d, &QDialog::reject);
  if (title) {
    connect(title, &QLineEdit::textChanged, d,
            [ok](QString text) { ok->setEnabled(!text.trimmed().isEmpty()); });
    ok->setEnabled(!title->text().trimmed().isEmpty());
  }
  connect(ok, &QPushButton::clicked, d, [=, this] {
    QStringList next;
    for (auto line : patterns->toPlainText().split('\n')) {
      line = line.trimmed();
      if (line.isEmpty() || line.startsWith('#'))
        continue;
      if (line.startsWith('!')) {
        problem->setText(tr("Ausnahmen mit ! werden nicht unterstützt. Treffer "
                            "bleiben gesperrt."));
        problem->show();
        return;
      }
      if (!next.contains(line))
        next.append(line);
    }
    bool removed = false;
    for (auto &old : previous)
      if (!next.contains(old))
        removed = true;
    if (removed && !ask(d, tr("Muster aus dem Ignorefile entfernen"),
                        tr("Wenn du diese Muster entfernst, können bisher "
                           "gesperrte Dateien sichtbar werden. Fortfahren?")))
      return;
    if (!create && (key != id || revision != rev || selecting)) {
      problem->setText(tr("Projekt geändert. Bitte das Ignorefile erneut öffnen."));
      problem->show();
      return;
    }
    auto p = create ? Obj{{"schema", 1},
                          {"source", folder},
                          {"mode", "read_only"},
                          {"rules", Array{Obj{{"path", "/"},
                                              {"scope", "self"},
                                              {"visible", "allow"},
                                              {"read", "allow"}}}}}
                    : draft;
    if (title)
      p["name"] = title->text().trimmed();
    p["exclude"] = Array::fromStringList(next);
    if (!create && p == draft) {
      d->accept();
      return;
    }
    QPointer<QDialog> dialog = d;
    d->setEnabled(false);
    persist(
        p, create, removed,
        [dialog] {
          if (dialog)
            dialog->accept();
        },
        [dialog, problem](Obj e) {
          if (!dialog)
            return;
          dialog->setEnabled(true);
          if (!e.isEmpty()) {
            problem->setText(
                e["code"] == "CONFLICT"
                    ? tr("Dieser Projektname ist bereits vergeben.")
                    : language::message(e["message"].toString()));
            problem->show();
          }
        });
  });
  d->resize(qMin(width() - 36, 540), qMin(height() - 30, 460));
  d->open();
  if (title)
    title->setFocus();
  else
    patterns->setFocus();
}

bool Window::canManage(const QString &status, FolderAction action) const {
  return online && !pending && !listing && !settings->isChecked() &&
         (status == "inactive" ||
          (action == FolderAction::Ignorefile && status == "active"));
}

void Window::manage(QListWidgetItem *item, FolderAction action) {
  if (!item || item->isHidden())
    return;
  const auto key = item->data(Qt::UserRole).toString();
  if (key.isEmpty() || !canManage(sessionFor(key)["status"].toString(), action))
    return;
  // A row action may belong to a different project than the detail view.
  // Only open its dialog after the matching profile has arrived.
  auto open = [this, key, action] {
    auto current = profiles->currentItem();
    if (!current || current->isHidden() || current->data(Qt::UserRole) != key ||
        id != key || !canManage(state, action) ||
        draft["source"].toString().isEmpty() || !isVisible() ||
        QApplication::activeModalWidget())
      return;
    switch (action) {
    case FolderAction::Ignorefile:
      return editVolume();
    case FolderAction::Rename:
      return renameSelected();
    case FolderAction::Remove:
      return removeSelected();
    }
  };
  if (id == key && !selecting)
    return open();
  {
    QSignalBlocker guard(profiles);
    profiles->setCurrentItem(item);
  }
  select(key, open);
}

void Window::renameSelected() {
  const auto key = id;
  const auto revision = rev;
  QInputDialog d(this);
  prepareDialog(&d);
  d.setWindowTitle(tr("Projekt umbenennen"));
  d.setLabelText(tr("Name"));
  d.setTextValue(draft["name"].toString());
  d.setOkButtonText(tr("Umbenennen"));
  d.setCancelButtonText(tr("Abbrechen"));
  d.ensurePolished();
  // QInputDialog normally locks the height to a single row of text.
  d.layout()->setSizeConstraint(QLayout::SetMinimumSize);
  d.setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
  d.layout()->setContentsMargins(20, 6, 20, 20);
  d.layout()->setSpacing(13);
  d.findChild<QLabel *>()->setObjectName("dialogTitle");
  d.resize(385, d.sizeHint().height());
  if (d.exec() != QDialog::Accepted || key != id || revision != rev ||
      selecting || !canManage(state, FolderAction::Rename))
    return;
  QString next = d.textValue().trimmed();
  if (next.isEmpty() || next == draft["name"].toString())
    return;
  auto p = draft;
  p["name"] = next;
  persist(p);
}

void Window::removeSelected() {
  const auto key = id;
  const auto revision = rev;
  const auto question = tr("„%1“ aus ScopeFS entfernen?").arg(draft["name"].toString());
  const auto detail = tr("Regeln, Zugangsdaten und Protokoll dieses "
                         "Projekts werden gelöscht. Alle Projektdateien bleiben erhalten.");
  if (!ask(this, tr("Projekt entfernen"), question + "\n\n" + detail,
           QDialogButtonBox::Discard) || key != id || revision != rev ||
      selecting || !canManage(state, FolderAction::Remove))
    return;
  action("profile.delete", {{"profile_id", key}, {"expected_revision", rev}},
         [this](auto) {
           ++epoch;
           search->clear();
           load({});
           list();
           refresh();
         }, true);
}

static bool hasWriteRules(const Obj &profile) {
  for (QJsonValue rule : profile["rules"].toArray())
    if (rule["write"] == "allow" || rule["create"] == "allow" ||
        rule["delete"] == "allow")
      return true;
  return false;
}

void Window::rights(QPoint pos, QModelIndex row) {
  if (model.locked || (!row.isValid() && model.marks.isEmpty()) || preview() ||
      !online || pending || popup)
    return;
  auto frame = new QFrame(this, Qt::Popup | Qt::FramelessWindowHint);
  popup = frame;
  frame->setObjectName("rightsMenu");
  frame->setAttribute(Qt::WA_DeleteOnClose);
  frame->setFont(font());
  auto col = new QVBoxLayout(frame);
  col->setContentsMargins(16, 14, 16, 12);
  col->setSpacing(6);
  col->addWidget(
      note(row.isValid() ? row.data().toString() : tr("Rechte für die Auswahl"),
           "menuTitle"));
  const auto choices = row.isValid()
                           ? Array{Obj{{"path", model.item(row)->path},
                                       {"dir", model.item(row)->dir},
                                       {"checked", true}}}
                           : model.selection();
  auto view = new QPushButton(tr("Lesen"));
  auto edit = new QPushButton(tr("Bearbeiten"));
  view->setObjectName("viewPreset");
  edit->setObjectName("editPreset");
  col->addWidget(view);
  col->addWidget(edit);
  col->addWidget(note(tr("Einzelne Rechte")));
  QPointer<QFrame> guard = frame;
  const QStringList keys{"read", "write", "delete"};
  const QStringList labels{tr("Lesbar"), tr("Schreibbar"),
                           tr("Löschen und Verschieben")};
  QList<QCheckBox *> checks;
  for (int j = 0; j < 3; j++) {
    auto check = new QCheckBox(labels[j]);
    checks << check;
    check->setObjectName(keys[j]);
    col->addWidget(check);
    check->setEnabled(false);
  }
  auto reset = new QPushButton(tr("Kein Zugriff"));
  reset->setObjectName("hide");
  col->addWidget(reset);
  auto help =
      note(draft["mode"] == "read_only" && hasWriteRules(draft)
               ? tr("Ältere Schreibregeln sind gesperrt. Vor dem "
                    "Aktivieren fragt ScopeFS nach.")
               : tr("Bearbeiten erlaubt Lesen, Schreiben und Erstellen. "
                    "Löschen und Verschieben bleiben aus."));
  help->setFixedWidth(qMax(240, fontMetrics().height() * 14));
  col->addWidget(help);
  auto state = [guard, checks, reset](Array rights) {
    if (!guard)
      return;
    reset->setEnabled(true);
    for (int j = 0; j < 3; j++) {
      auto v = rights.at(j);
      auto check = checks[j];
      check->setCheckState(v.isNull()   ? Qt::PartiallyChecked
                           : v.toBool() ? Qt::Checked
                                        : Qt::Unchecked);
      check->setTristate(v.isNull());
      check->setEnabled(true);
    }
  };
  auto params = Obj{
      {"profile_id", id}, {"expected_revision", rev}, {"selection", choices}};
  action("policy.selection", params,
         [state](auto v) { state(v["rights"].toArray()); });
  auto update = [=, this](QJsonValue change) {
    if (!guard || pending || model.locked)
      return;
    for (auto check : checks)
      check->setEnabled(false);
    reset->setEnabled(false);
    auto request = params;
    request["expected_revision"] = rev;
    request["change"] = change;
    action(
        "policy.selection", request, [this, state, guard, change](auto result) {
          render();
          if (model.locked)
            return;
          auto profile = result["profile"].toObject();
          if (!hasWriteRules(profile)) {
            profile["mode"] = "read_only";
          } else if (change == "edit" || change["write"].toBool() ||
                     change["delete"].toBool()) {
            if (draft["mode"] == "read_only" && hasWriteRules(draft)) {
              if (guard)
                guard->close();
              if (!ask(this, tr("Schreibschutz aufheben?"),
                      tr("Dadurch werden auch alle älteren Schreib- und "
                         "Löschregeln dieses Projekts wieder wirksam. "
                         "Fortfahren?")))
                return;
            }
            profile["mode"] = "direct";
          }
          auto parents = lines(result["parents"].toArray());
          if (!parents.isEmpty()) {
            auto extra =
                change["delete"].toBool()
                    ? tr(" Damit auch einzelne Einträge löschbar sind, wird am "
                         "jeweiligen Elternordner das Löschrecht gesetzt.")
                : change == "edit" || change["write"].toBool()
                    ? tr(" Beim Bearbeiten einer Datei wird das Erstellen im "
                         "direkten Elternordner erlaubt.")
                    : QString();
            if (guard)
              guard->close();
            if (!ask(this, tr("Übergeordnete Ordner"),
                    tr("Diese Ordner müssen sichtbar und lesbar sein.%1 Die "
                       "Änderungen gelten nur für die Ordner "
                       "selbst.\n\n%2\n\nFortfahren?")
                        .arg(extra, parents.join("\n"))))
              return;
          }
          if (guard && change.isString())
            guard->close();
          persist(
              profile, false, false,
              [state, result] { state(result["rights"].toArray()); },
              [this, guard](Obj e) {
                if (guard)
                  guard->close();
                if (!e.isEmpty())
                  error(e);
              });
        }, true);
  };
  for (int j = 0; j < 3; j++) {
    connect(checks[j], &QCheckBox::clicked, frame,
            [update, key = keys[j], check = checks[j]](bool on) {
              if (check->checkState() == Qt::PartiallyChecked) {
                check->setCheckState(Qt::Checked);
                on = true;
              }
              update(Obj{{key, on}});
            });
  }
  connect(view, &QPushButton::clicked, frame, [update] { update("view"); });
  connect(edit, &QPushButton::clicked, frame, [update] { update("edit"); });
  connect(reset, &QPushButton::clicked, frame, [update] { update("hide"); });
  frame->adjustSize();
  auto screen = QGuiApplication::screenAt(pos);
  auto area = (screen ? screen : QGuiApplication::primaryScreen())
                  ->availableGeometry()
                  .adjusted(6, 6, -6, -6);
  pos.setX(qMax(area.left(), qMin(pos.x(), area.right() - frame->width())));
  pos.setY(qMax(area.top(), qMin(pos.y(), area.bottom() - frame->height())));
  slide(frame, pos, qMin(7, pos.y() - area.top()));
  frame->show();
}
