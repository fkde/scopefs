#include "language.h"
#include "dialog.h"
#include "window.h"
#include <QNetworkInterface>
#include <algorithm>
#include <chrono>

using dialog::note;
namespace {
Obj sessionIds(const Array &live) {
  Obj ids;
  for (QJsonValue item : live)
    ids.insert(item["profile_id"].toString(), item["session_id"]);
  return ids;
}

bool privateNetwork(const QNetworkAddressEntry &entry) {
  auto ip = entry.ip();
  int prefix = entry.prefixLength();
  if (ip.protocol() != QAbstractSocket::IPv4Protocol || prefix > 30)
    return false;
  for (auto block : {"192.168.0.0/16", "10.0.0.0/8", "172.16.0.0/12"}) {
    auto range = QHostAddress::parseSubnet(block);
    if (prefix >= range.second && ip.isInSubnet(range))
      return true;
  }
  return false;
}

Array networks() {
  Array result;
  auto interfaces = QNetworkInterface::allInterfaces();
  std::sort(interfaces.begin(), interfaces.end(),
            [](const auto &a, const auto &b) { return a.index() < b.index(); });
  static const QRegularExpression virtualDevice(
      "^(docker|br-|veth|virbr|podman|cni|tun|tap|tailscale|wg[0-9]|vpn|zt[a-"
      "z0-9])");
  for (const auto &device : interfaces) {
    auto flags = device.flags();
    if (!flags.testFlag(QNetworkInterface::IsUp) ||
        !flags.testFlag(QNetworkInterface::IsRunning) ||
        flags.testFlag(QNetworkInterface::IsLoopBack) ||
        flags.testFlag(QNetworkInterface::IsPointToPoint) ||
        virtualDevice.match(device.name()).hasMatch())
      continue;
    for (const auto &entry : device.addressEntries()) {
      if (privateNetwork(entry))
        result.append(Obj{{"address", entry.ip().toString()},
                          {"prefix", entry.prefixLength()},
                          {"interface", device.name()}});
    }
  }
  return result;
}

} // namespace

class Access final : public QWidget {
  Q_DECLARE_TR_FUNCTIONS(Access)
  QLineEdit *url;
  QList<QLabel *> labels;
  QWidget *addressBox;
  QCheckBox *reveal;
  QStringList context;
  quint64 generation = 0;
  QString originalName, originalPassword, revision;

  QLineEdit *field(QVBoxLayout *col, QString label, QString name) {
    auto title = note(label);
    title->setWordWrap(false);
    labels << title;
    auto row = new QHBoxLayout;
    row->setSpacing(8);
    col->addLayout(row);
    row->addWidget(title);
    auto value = new QLineEdit;
    value->setObjectName(name);
    value->setReadOnly(true);
    value->setAccessibleName(label);
    title->setBuddy(value);
    row->addWidget(value, 1);
    auto copyButton = new QPushButton(tr("Kopieren"));
    row->addWidget(copyButton);
    copyButton->setObjectName("copy_" + name);
    copyButton->setAutoDefault(false);
    copyButton->ensurePolished();
    copyButton->setMinimumWidth(copyButton->sizeHint().width() + 12);
    copyButton->setAccessibleName(tr("%1 kopieren").arg(label));
    copyButton->setEnabled(false);
    connect(value, &QLineEdit::textChanged, copyButton,
            [copyButton](const QString &text) {
              copyButton->setEnabled(!text.isEmpty());
            });
    connect(copyButton, &QPushButton::clicked, value, [value, copyButton] {
      auto clipboard = QApplication::clipboard();
      if (value->objectName() == "password") {
        auto data = new QMimeData;
        data->setText(value->text());
        data->setData("application/x-scopefs-secret", "1");
        clipboard->setMimeData(data);
        auto original = QPointer<const QMimeData>(data);
        QTimer::singleShot(30000, clipboard, [clipboard, original] {
          if (original && clipboard->mimeData() == original)
            clipboard->clear();
        });
      } else {
        clipboard->setText(value->text());
      }
      copyButton->setText(tr("Kopiert"));
      QTimer::singleShot(1400, copyButton,
                         [copyButton] { copyButton->setText(tr("Kopieren")); });
    });
    return value;
  }

public:
  QLineEdit *account, *password;
  bool saving = false;
  Access() {
    auto col = new QVBoxLayout(this);
    col->setContentsMargins(0, 0, 0, 0);
    col->setSpacing(7);
    addressBox = new QWidget;
    addressBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto layout = new QVBoxLayout(addressBox);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(7);
    col->addWidget(addressBox);
    url = field(layout, tr("SMB-Adresse"), "address");
    url->setPlaceholderText(tr("Adresse wird ermittelt …"));
    account = field(col, tr("Benutzername"), "account");
    password = field(col, tr("Kennwort"), "password");
    password->setEchoMode(QLineEdit::Password);
    reveal = new QCheckBox(tr("Kennwort anzeigen"));
    reveal->setObjectName("showPassword");
    connect(reveal, &QCheckBox::toggled, this, [this](bool on) {
      password->setEchoMode(on ? QLineEdit::Normal : QLineEdit::Password);
    });
    col->addWidget(reveal);
    // The address row can be hidden, so a shared grid is not an option.
    int width = 0;
    for (auto *label : labels) {
      label->ensurePolished();
      width = qMax(width, label->sizeHint().width());
    }
    for (auto *label : labels)
      label->setFixedWidth(width);
  }

  bool dirty() const {
    return !revision.isEmpty() && !account->isReadOnly() &&
           (account->text() != originalName ||
            password->text() != originalPassword);
  }
  void undoChanges() {
    reveal->setChecked(false);
    account->setText(originalName);
    password->setText(originalPassword);
    password->setCursorPosition(0);
  }
  Obj changes() const {
    return {{"profile_id", context.first()},
            {"expected_revision", revision},
            {"user", account->text()},
            {"password", password->text()}};
  }
  // Invalidate outstanding replies and discard old secrets before switching.
  bool select(const QStringList &next, bool active) {
    if (context == next)
      return false;
    context = next;
    ++generation;
    reveal->setChecked(false);
    originalName.clear();
    originalPassword.clear();
    revision.clear();
    addressBox->setVisible(active);
    for (auto *field : {url, account, password})
      field->clear();
    account->setPlaceholderText(active ? QString()
                                       : tr("Automatisch beim Freigeben"));
    for (auto *field : {account, password}) {
      field->setReadOnly(active);
      field->style()->unpolish(field);
      field->style()->polish(field);
    }
    for (auto *button : findChildren<QPushButton *>())
      button->setText(tr("Kopieren"));
    setEnabled(false);
    return true;
  }
  quint64 request() const { return generation; }
  void set(const Obj &value, const QString &link = {}) {
    revision = value["revision"].toString();
    originalName = value["user"].toString();
    originalPassword = value["password"].toString();
    url->setText(link);
    url->setCursorPosition(0);
    undoChanges();
    setEnabled(!revision.isEmpty() && !originalPassword.isEmpty());
  }
};

void Window::chooseNetwork() {
  const auto ids = sessionIds(activeVolumes());
  if (report["demo"].toBool() || pending || ids.isEmpty())
    return;
  QDialog d(this);
  prepareDialog(&d);
  d.setWindowTitle(tr("Netzwerk für alle Freigaben"));
  auto col = new QVBoxLayout(&d);
  col->setContentsMargins(20, 8, 20, 20);
  col->addWidget(
      note(tr("Alle aktiven Projekte nutzen denselben SMB-Server. Die Auswahl "
              "gilt bis zum nächsten Dienststart oder Netzwechsel.")));
  auto box = new dialog::Choice;
  box->setObjectName("networkChoice");
  box->addItem(tr("Nur dieser Rechner"));
  const auto choice = report["choice"].toObject();
  for (auto v : networks()) {
    const auto item = v.toObject();
    box->addItem(
        tr("%1 · %2/%3")
            .arg(item["interface"].toString(), item["address"].toString())
            .arg(item["prefix"].toInt()),
        item);
    if (item["interface"] == choice["interface"] &&
        item["address"] == choice["address"] &&
        item["prefix"] == choice["prefix"])
      box->setCurrentIndex(box->count() - 1);
  }
  col->addWidget(box);
  QStringList names;
  for (auto key : ids.keys())
    names << volumes.value(key)["name"].toString();
  col->addWidget(note(names.join(" · ")));
  if (box->count() == 1)
    col->addWidget(note(tr("Kein geeignetes privates IPv4-Netz verbunden.")));
  auto buttons =
      new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
  buttons->button(QDialogButtonBox::Ok)->setText(tr("Für alle übernehmen"));
  buttons->button(QDialogButtonBox::Cancel)->setText(tr("Abbrechen"));
  connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
  col->addWidget(buttons);
  d.resize(475, d.sizeHint().height());
  if (d.exec() != QDialog::Accepted || pending)
    return;
  auto value = box->currentIndex() == 0
                   ? QJsonValue(QJsonValue::Null)
                   : QJsonValue(box->currentData().toJsonObject());
  pending = batch = true;
  ++sessionVersion;
  actionProblem.clear();
  render();
  client.call("network.set", {{"sessions", ids}, {"network", value}},
              [this](auto, Obj error) {
                actionProblem = error["message"].toString();
                finishBatch();
              });
}

QString Window::networkProblem() const {
  switch (serverStatus.problem) {
  case SharedServer::LocalPort:
    return tr("TCP-Port 445 ist lokal belegt oder nicht verfügbar. "
              "ScopeFS versucht es automatisch erneut.");
  case SharedServer::NetworkPort:
    return tr("Nur lokal erreichbar. TCP-Port 445 ist auf der Netzwerkadresse "
              "nicht verfügbar. ScopeFS versucht es automatisch erneut.");
  case SharedServer::Forwarding:
    return tr("Die Verbindung zum privaten Testnetz ist unterbrochen.");
  default:
    return {};
  }
}

Obj Window::checkServer(const Array &live) {
  Obj ids, info;
  if (!live.isEmpty() && live.at(0)["samba"].isObject()) {
    ids = sessionIds(live);
    info = report["server"].toObject();
  }
  const auto now = std::chrono::steady_clock::now().time_since_epoch();
  serverStatus.update(
      ids, info,
      std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
  const bool demo = report["demo"].toBool();
  const auto status = report["network"].toObject();
  const auto externalIp = report["external_ip"].toString();
  serverStatus.network(ids, status, demo ? Obj() : report["choice"].toObject(),
                       demo, externalIp);
  return info;
}

bool Window::canLeaveCredentials() {
  if (!accountEditor)
    return true;
  if (accountEditor->saving)
    return false;
  return !accountEditor->dirty() ||
         ask(this, tr("Änderungen verwerfen?"),
             tr("Die Änderungen an den Zugangsdaten sind noch nicht gespeichert."));
}

QWidget *Window::credentialSettings() {
  auto d = new QWidget;
  d->setObjectName("credentialsPage");
  auto col = new QVBoxLayout(d);
  col->setContentsMargins(0, 0, 0, 0);
  col->setSpacing(10);
  auto header = new QHBoxLayout;
  auto title = note(tr("Freigabe"), "settingLabel");
  header->addWidget(title, 1);
  auto status = new QLabel;
  status->setObjectName("credentialStatus");
  header->addWidget(status);
  col->addLayout(header);
  auto scope = new dialog::Choice;
  scope->setObjectName("credentialScope");
  scope->setAccessibleName(title->text());
  title->setBuddy(scope);
  col->addWidget(scope);
  auto description = note({});
  description->setObjectName("credentialDescription");
  description->setMinimumHeight(d->fontMetrics().lineSpacing() * 2);
  col->addWidget(description);
  auto access = new Access;
  accountEditor = access;
  col->addWidget(access);
  auto message = note({});
  message->setObjectName("accessMessage");
  message->setMinimumHeight(d->fontMetrics().lineSpacing() * 2);
  col->addWidget(message);
  auto buttons = new QHBoxLayout;
  auto retry = new QPushButton(tr("Samba neu starten"));
  retry->setObjectName("restartSamba");
  retry->setAutoDefault(false);
  retry->hide();
  buttons->addWidget(retry);
  buttons->addStretch();
  auto cancel = new QPushButton(tr("Abbrechen"));
  cancel->setObjectName("cancelCredentials");
  buttons->addWidget(cancel);
  auto save = new QPushButton(tr("Speichern"));
  save->setObjectName("saveCredentials");
  save->setEnabled(false);
  save->setAutoDefault(false);
  buttons->addWidget(save);
  col->addLayout(buttons);
  col->addStretch();
  connect(retry, &QPushButton::clicked, d, [this, retry, message] {
    checkServer(activeVolumes());
    if (serverStatus.state != SharedServer::Failed)
      return;
    if (QProcess::startDetached(
            "systemctl", {"--user", "restart", "scopefs-platform.service"})) {
      serverStatus = {};
      retry->hide();
      message->setText(tr("Samba wird neu gestartet …"));
    } else {
      message->setText(
          tr("Der Samba-Dienst konnte nicht neu gestartet werden."));
    }
  });

  const auto editHint =
      tr("Beginne den Benutzernamen mit a–z. Danach sind auch Zahlen, "
         "Bindestriche und Unterstriche möglich.");
  const auto updateButtons = [=] {
    const bool dirty = access->dirty();
    scope->setEnabled(!dirty && !access->saving);
    cancel->setVisible(dirty);
    cancel->setEnabled(!access->saving);
    save->setEnabled(dirty && !access->saving && access->isEnabled());
  };
  connect(cancel, &QPushButton::clicked, d, [=] {
    access->undoChanges();
    message->clear();
    updateButtons();
  });
  for (auto field : {access->account, access->password}) {
    connect(field, &QLineEdit::returnPressed, save, &QPushButton::click);
    connect(field, &QLineEdit::textEdited, d, [=] {
      message->clear();
      updateButtons();
    });
  }
  connect(save, &QPushButton::clicked, d, [=, this] {
    if (!access->dirty() || access->saving || !access->isEnabled())
      return;
    access->saving = true;
    access->setEnabled(false);
    updateButtons();
    message->setText(tr("Wird gespeichert …"));
    const auto ticket = access->request();
    QPointer<QWidget> guard(d);
    client.call("share.credentials.save", access->changes(),
                [=](QJsonValue v, Obj error) {
                  if (!guard)
                    return;
                  access->saving = false;
                  if (access->request() == ticket) {
                    if (error.isEmpty()) {
                      access->set(v.toObject());
                      message->setText(tr("Gespeichert. Die Zugangsdaten "
                                          "gelten ab der nächsten Freigabe."));
                    } else {
                      access->setEnabled(true);
                      message->setText(language::message(error["message"].toString()));
                    }
                  }
                  updateButtons();
                });
  });

  // Keep the selected account stable, even if a different volume starts.
  auto keys = volumes.keys();
  std::sort(keys.begin(), keys.end(),
            [this](const QString &a, const QString &b) {
              return QString::localeAwareCompare(
                         volumes.value(a)["name"].toString(),
                         volumes.value(b)["name"].toString()) < 0;
            });
  scope->addItem(glyph("network"), tr("Alle Projekte"), QString());
  for (const auto &key : keys) {
    auto label = volumes.value(key)["name"].toString();
    if (label == tr("Alle Projekte"))
      label = tr("Projekt „%1“").arg(label);
    scope->addItem(glyph("volume"), label, key);
  }
  scope->setCurrentIndex(keys.indexOf(id) + 1);

  const auto refreshAccess = [=, this] {
    if (!online) {
      access->select({}, false);
      status->clear();
      retry->hide();
      save->hide();
      updateButtons();
      scope->setEnabled(false);
      message->setText(tr("Dienst nicht erreichbar"));
      return;
    }
    const auto live = activeVolumes();
    const auto key = scope->currentData().toString();
    const bool owner = key.isEmpty();
    const auto session = sessionFor(key);
    const auto smb = session["samba"].toObject();
    const bool active = owner
                            ? !live.isEmpty() && live.at(0)["samba"].isObject()
                            : session["status"] == "active" && !smb.isEmpty();
    const auto server = active ? checkServer(live) : Obj();
    const auto base = owner ? server["url"].toString()
                            : server["links"].toObject().value(key).toString();
    const auto projects = server["projects"].toObject();
    const auto user =
        owner ? server["owner"].toString() : projects.value(key).toString();
    const auto link = active ? serverStatus.clientAddress(base) : QString();
    const auto problem = active ? networkProblem() : QString();
    QString wait;
    if (active) {
      if (!owner && smb["state"] == "stopped")
        wait = tr("Samba wurde beendet. Die Freigabe deaktivieren und erneut "
                  "starten.");
      else if (serverStatus.problem == SharedServer::LocalPort)
        wait = problem;
      else if (serverStatus.state == SharedServer::Failed)
        wait = tr("Der gemeinsame SMB-Server ist nicht erreichbar. Starte "
                  "Samba erneut.");
      else if (serverStatus.state != SharedServer::Ready || base.isEmpty() ||
               user.isEmpty())
        wait = tr("Der gemeinsame SMB-Server startet …");
    }
    retry->setVisible(active && problem.isEmpty() &&
                      serverStatus.state == SharedServer::Failed &&
                      smb["state"] != "stopped");
    const auto sid = owner && active ? live.at(0)["session_id"].toString()
                                     : session["session_id"].toString();
    const bool changed = access->select(
        {key, sid, active ? "active" : "inactive", link, user, wait, problem},
        active);
    // The other active volumes can change while this account stays selected.
    if (owner)
      description->setText(
          active ? tr("Persönliches Konto für alle Projekte. Zum Ändern "
                      "zuerst alle Freigaben deaktivieren.")
                 : tr("Persönliches Konto für alle Projekte. Gib diese "
                      "Zugangsdaten keinem Agenten."));
    else if (!active)
      description->setText(
          tr("Für ein gemeinsames Konto denselben Benutzernamen und "
             "dasselbe Kennwort bei mehreren Projekten eintragen."));
    else {
      const auto count = std::count(projects.constBegin(), projects.constEnd(),
                                    QJsonValue(user));
      description->setText(
          count > 1 ? tr("Dieses Konto öffnet %1 aktive Projekte. Zum Ändern "
                         "zuerst die Freigabe deaktivieren.")
                          .arg(count)
                    : tr("Zugang für dieses Projekt. Zum Ändern zuerst die "
                         "Freigabe deaktivieren."));
    }
    if (!changed)
      return;
    access->account->setToolTip(active ? QString() : editHint);
    access->account->setAccessibleDescription(access->account->toolTip());
    save->setVisible(!active);
    updateButtons();
    status->setText(active ? tr("Schreibgeschützt") : tr("Bearbeitbar"));
    if (!wait.isEmpty()) {
      message->setText(wait);
      return;
    }
    auto connectionStatus = problem;
    if (active && problem.isEmpty()) {
      if (serverStatus.localOnly)
        connectionStatus = tr("Nur auf diesem Rechner erreichbar.");
      else if (link.isEmpty())
        connectionStatus = tr("Die Netzwerkadresse wird geprüft …");
    }
    message->setText(tr("Zugangsdaten werden geladen …"));
    const auto ticket = access->request();
    QPointer<QWidget> guard(d);
    client.call(
        "share.credentials", {{"profile_id", key}},
        [=](QJsonValue value, Obj error) {
          if (!guard || access->request() != ticket)
            return;
          if (!error.isEmpty()) {
            message->setText(error["code"] == "UNKNOWN_METHOD"
                                 ? tr("Bitte ScopeFS und den Dienst nach der "
                                      "Aktualisierung neu starten.")
                                 : language::message(error["message"].toString()));
            return;
          }
          if (value["locked"].toBool() != active ||
              (active && (value["user"].toString() != user ||
                          (!owner && value["account_number"] !=
                                         smb["account_number"])))) {
            message->setText(
                tr("Freigabe geändert. Bitte die Zugangsdaten erneut öffnen."));
            return;
          }
          access->set(value.toObject(), link);
          message->setText(connectionStatus);
          updateButtons();
        });
  };
  connect(scope, &QComboBox::currentIndexChanged, d, refreshAccess);
  connect(this, &Window::statusUpdated, d, refreshAccess);
  refreshAccess();
  return d;
}
