#include "window.h"
#include "filestats.h"
#include "language.h"
#include <QLocalServer>
#include <QStyleHints>
#include <QtTest>
class DesktopTest : public QObject {
  Q_OBJECT
  QTemporaryDir preferences;
  static bool switchReady(QListWidget *list, int row, Qt::CheckState state) {
    auto item = list->item(row);
    return item && list->isEnabled() && !item->isHidden() &&
           item->flags().testFlag(Qt::ItemIsUserCheckable) &&
           item->checkState() == state;
  }
  static void clickSwitch(QListWidget *list, int row) {
    auto item = list->item(row);
    QVERIFY(item);
    const auto box = list->visualItemRect(item);
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier,
                      QPoint(box.left() + 25, box.center().y()));
  }
  static bool needsLocalPointer() {
    // Wayland clients cannot warp the system cursor. Qt 6.4's offscreen
    // cursor also mixes native and logical coordinates at fractional scales.
    const auto platform = QGuiApplication::platformName();
    return platform == "offscreen" || platform.startsWith("wayland");
  }
  static void movePointer(QWidget *widget, QPoint pos = {}) {
    if (needsLocalPointer()) {
      auto window = widget->window();
      if (pos.isNull())
        pos = widget->rect().center();
      QTest::mouseMove(window->windowHandle(), widget->mapTo(window, pos));
    } else {
      QTest::mouseMove(widget, pos);
    }
  }
  static void hoverFolder(QListWidget *list, int row, bool editable = true) {
    const auto box = list->visualItemRect(list->item(row));
    QVERIFY(box.isValid());
    // After closing a modal the cursor can already be at the destination.
    // Give the viewport a real mouse move even when revisiting the same row.
    movePointer(list->viewport(), box.center() - QPoint(8, 0));
    movePointer(list->viewport(), box.center());
    // On X11 the motion event arrives asynchronously. Wait for the real
    // hit area before sending a click directly to a child button.
    auto ignore = list->findChild<QPushButton *>("edit");
    auto remove = list->findChild<QPushButton *>("deleteVolume");
    // The compositor may finish resizing the window after the pointer move.
    // Check both buttons against the same current layout in a single frame.
    auto positioned = [=] {
      const auto current = list->visualItemRect(list->item(row));
      return current.isValid() && ignore->isVisible() && ignore->isEnabled() &&
             current.contains(ignore->geometry()) &&
             (editable ? remove->isVisible() && current.contains(remove->geometry())
                       : !remove->isVisible());
    };
    QTRY_VERIFY_WITH_TIMEOUT(positioned(), 1000);
  }
  static void capture(QWidget *widget, const QString &name) {
    auto output = qEnvironmentVariable("SCOPEFS_TEST_SCREENSHOTS");
    if (output.isEmpty() || !qEnvironmentVariableIsSet("SCOPEFS_TEST_VM"))
      return;
    QTest::qWait(350);
    QVERIFY(widget->grab().save(QDir(output).filePath(name + ".png")));
  }
  static void checkTooltip(QWidget *view, QPoint point, const QString &expected,
                           const QString &name) {
    // On the desktop the real hover already starts Qt's tooltip timer.
    // A second, synthetic event can reopen the tooltip after hiding it.
    if (needsLocalPointer()) {
      QHelpEvent hover(QEvent::ToolTip, point, view->mapToGlobal(point));
      QApplication::sendEvent(view, &hover);
    }
    auto hide = qScopeGuard([] { QToolTip::hideText(); });
    QTRY_VERIFY(QToolTip::isVisible());
    QCOMPARE(QToolTip::text(), expected);
    for (auto *widget : QApplication::topLevelWidgets()) {
      if (widget->windowType() == Qt::ToolTip && widget->isVisible()) {
        QVERIFY(widget->width() <= widget->screen()->availableGeometry().width());
        capture(widget, name);
        QCOMPARE(QToolTip::text(), expected);
        return;
      }
    }
    QFAIL("No tooltip");
  }
  static void checkActionTip(QPushButton *button, const QString &action,
                             const QString &project) {
    QCOMPARE(button->accessibleName(), action + " · " + project);
    QTextDocument text;
    text.setHtml(button->toolTip());
    QCOMPARE(text.toPlainText(), action + "\n" + project);
    QVERIFY(text.firstBlock().begin().fragment().charFormat().fontWeight() >=
            QFont::DemiBold);
  }
  static void checkPageFits(Window &w) {
    auto stack = qobject_cast<QStackedWidget *>(w.findChild<QSplitter *>()->widget(1));
    auto scroll = qobject_cast<QScrollArea *>(stack->currentWidget());
    QVERIFY(scroll && scroll->isVisible());
    QTRY_COMPARE(scroll->verticalScrollBar()->maximum(), 0);
    QTRY_COMPARE(scroll->horizontalScrollBar()->maximum(), 0);
  }
  static void checkFrame(QWidget *host) {
    QVERIFY(host->windowFlags().testFlag(Qt::FramelessWindowHint));
    auto bar = host->findChild<QWidget *>("windowFrame");
    QVERIFY(bar && bar->isVisible() && bar->window() == host);
    QCOMPARE(bar->width(), host->width());
    int right = 0;
    for (auto key : {"windowMinimize", "windowMaximize", "windowClose"}) {
      auto button = bar->findChild<QToolButton *>(key);
      QVERIFY(button && button->isVisible() && button->isEnabled());
      QVERIFY(!button->accessibleName().isEmpty());
      QCOMPARE(button->accessibleName(), button->toolTip());
      QVERIFY(button->x() > right && bar->rect().contains(button->geometry()));
      QCOMPARE(button->y(), 5);
      right = button->geometry().right();
    }
    QCOMPARE(host->rect().right() - right, 5);
    // The top-right resize grip must not intercept clicks on Close.
    QCOMPARE(host->childAt(right - 1, 6), bar->findChild<QToolButton *>("windowClose"));
  }
  static void checkMaximize(QWidget *host) {
    auto scale = host->findChild<QToolButton *>("windowMaximize");
    QVERIFY(scale);
    // At fractional scale the first native configure can round the requested
    // height by one logical pixel. Compare with the size actually shown.
    QVERIFY(QTest::qWaitForWindowExposed(host));
    const auto normal = host->size();
    const auto available = host->screen()->availableGeometry().size();
    QTest::mouseClick(scale, Qt::LeftButton);
    QTRY_VERIFY(host->isMaximized());
    QTRY_COMPARE(scale->accessibleName(), "Wiederherstellen");
    QTRY_VERIFY_WITH_TIMEOUT(host->width() >= available.width() - 10 &&
                                 host->height() >= available.height() - 10,
                             3000);
    QTest::mouseClick(scale, Qt::LeftButton);
    QTRY_VERIFY(!host->isMaximized());
    // A native restore can round half a physical pixel in the opposite
    // direction from the initial configure on a fractional-scale screen.
    const auto ratio = host->devicePixelRatioF();
    const int tolerance = ratio == qRound(ratio) ? 0 : 1;
    QTRY_VERIFY(qAbs(host->width() - normal.width()) <= tolerance &&
                qAbs(host->height() - normal.height()) <= tolerance);
  }
  static void chooseTheme(Window &w, const QString &name) {
    auto settings = w.findChild<QPushButton *>("settings");
    bool inSettings = settings->isChecked();
    if (!inSettings)
      settings->click();
    w.findChild<QPushButton *>("general")->click();
    QVERIFY(!QApplication::activeModalWidget());
    auto option = w.findChild<QRadioButton *>(name);
    QVERIFY(option && option->isVisible());
    option->click();
    if (!inSettings)
      w.findChild<QPushButton *>("settingsBack")->click();
  }
private slots:
  void initTestCase() {
    QVERIFY(preferences.isValid());
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                       preferences.path());
    QSettings("ScopeFS", "Desktop").setValue("view/language", "de");
    language::apply("de");
  }
  void catalogs() {
    auto restore = qScopeGuard([] { language::apply("de"); });
    const auto count = [](int n) {
      return QCoreApplication::translate(
          "Window", "%n nicht unterstützte Einträge ausgeblendet", nullptr, n);
    };
    QCOMPARE(count(1), "1 nicht unterstützter Eintrag ausgeblendet");
    QCOMPARE(count(2), "2 nicht unterstützte Einträge ausgeblendet");
    QCOMPARE(language::message("Ungültiger Name"), "Ungültiger Name");
    language::apply("en");
    QCOMPARE(count(1), "1 unsupported item hidden");
    QCOMPARE(count(2), "2 unsupported items hidden");
    QCOMPARE(language::message("Ungültiger Name"), "Invalid name");
    QCOMPARE(language::message("profile_id fehlt"), "profile_id is missing");
    QCOMPARE(language::message("ENOENT"), "ENOENT");
    QCOMPARE(language::message("Der Projektpfad ist über „/mnt/a %1“ und "
                               "„/mnt/b{}“ erreichbar. Bitte die doppelte "
                               "Einbindung prüfen."),
             "The project is accessible via both “/mnt/a %1” and “/mnt/b{}”. "
             "Check the duplicate mount.");
    QCOMPARE(QCoreApplication::translate("Window", "SMB-Verbindung wird geprüft …"),
             "Checking SMB connection …");
    QCOMPARE(QCoreApplication::translate("Tree", "Lesen"), "Read");
    QCOMPARE(QCoreApplication::translate("Client", "Dienst nicht erreichbar. Status unbekannt."),
             "Service unavailable. Status unknown.");
  }
  void sharedServer() {
    SharedServer status;
    const Obj ids{{"project", "session"}};
    const Obj info{{"sessions", ids},
                   {"projects", Obj{{"project", "vol24450"}}},
                   {"links", Obj{{"project", "smb://127.0.0.1/PHP%20Coding"}}},
                   {"url", "smb://127.0.0.1/Volumes"}};
    status.update(ids, {}, 1);
    QCOMPARE(status.state, SharedServer::Starting);
    status.update(ids, {}, 15001);
    QCOMPARE(status.state, SharedServer::Failed);
    status.update(ids, info, 16001);
    QCOMPARE(status.state, SharedServer::Ready);
    status.update({{"project", "next"}}, info, 17001);
    QCOMPARE(status.state, SharedServer::Starting);
    status.update({}, info, 18001);
    QCOMPARE(status.state, SharedServer::Idle);
    QCOMPARE(SharedServer::address("smb://vol24450@127.0.0.1/PHP%20Coding",
                                   "scopefs.local"),
             "smb://scopefs.local/PHP%20Coding");
    QCOMPARE(SharedServer::address("smb://owner@127.0.0.1:445/Volumes"),
             "smb://127.0.0.1/Volumes");
    const auto base = info["links"].toObject()["project"].toString();
    const Obj choice{{"address", "192.168.77.1"},
                     {"interface", "testlan"},
                     {"prefix", 24},
                     {"sessions", ids}};
    Obj network = choice;
    network["state"] = "active";
    network["port"] = 445;
    network["name"] = "ScopeFS";
    status.update(ids, info, 19000);
    status.network(ids, network, choice, false, {});
    QCOMPARE(status.clientAddress(base), "smb://192.168.77.1/PHP%20Coding");
    network["name"] = "";
    status.network(ids, network, choice, false, "192.168.214.2");
    QCOMPARE(status.clientAddress(base), "smb://192.168.77.1/PHP%20Coding");
    auto previous = choice;
    previous["address"] = "192.168.77.9";
    status.network(ids, network, previous, false, {});
    QVERIFY(status.clientAddress(base).isEmpty());
    for (const auto bad : {"", "127.0.0.1", "scopefs.orb.local", "8.8.8.8",
                           "192.168.214.2:445", "192.168.214.2/Alpha"}) {
      status.network(ids, network, {}, true, bad);
      QCOMPARE(status.problem, SharedServer::Forwarding);
      QVERIFY(status.clientAddress(base).isEmpty());
    }
    status.network(ids, network, {}, true, "192.168.214.2");
    QCOMPARE(status.clientAddress(base), "smb://192.168.214.2/PHP%20Coding");
    QVERIFY(status.clientAddress("smb://127.0.0.1:1445/Volumes").isEmpty());
    network["port"] = 1445;
    status.network(ids, network, {}, true, "192.168.214.2");
    QVERIFY(status.clientAddress(base).isEmpty());
    network["port"] = 445;
    network["state"] = "port_unavailable";
    status.network(ids, network, choice, false, {});
    QCOMPARE(status.problem, SharedServer::NetworkPort);
    QVERIFY(status.localOnly);
    QCOMPARE(status.clientAddress(base), base);
    network["address"] = "127.0.0.1";
    status.network(ids, network, choice, false, {});
    QCOMPARE(status.problem, SharedServer::LocalPort);
    QVERIFY(status.clientAddress(base).isEmpty());
    status.network({{"project", "next"}}, network, choice, false, {});
    QCOMPARE(status.problem, SharedServer::None);
    status.network(ids, {{"state", "local"}}, {}, false, {});
    QCOMPARE(status.clientAddress(base), base);
    status.network(ids, {{"state", "waiting"}}, choice, false, {});
    QVERIFY(status.clientAddress(base).isEmpty());
  }
  void projectButtons() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const auto saved = qgetenv("XDG_RUNTIME_DIR");
    auto restore = qScopeGuard([&] {
      if (saved.isNull())
        qunsetenv("XDG_RUNTIME_DIR");
      else
        qputenv("XDG_RUNTIME_DIR", saved);
    });
    qputenv("XDG_RUNTIME_DIR", tmp.path().toUtf8());
    QVERIFY(QDir(tmp.path()).mkdir("scopefs"));
    QLocalServer server;
    QVERIFY(server.listen(tmp.filePath("scopefs/control.sock")));
    auto profile = [](QString key) {
      return Obj{{"id", key}, {"name", key}, {"revision", 1},
                 {"configured", true}, {"mode", "read_only"},
                 {"profile", Obj{{"name", key}, {"source", "/demo/" + key},
                                 {"mode", "read_only"}}}};
    };
    auto reply = [](QLocalSocket *s, QJsonValue value) {
      s->write(QJsonDocument(Obj{{"v", 1}, {"id", "qt"}, {"result", value}})
                   .toJson(QJsonDocument::Compact) + '\n');
    };
    QPointer<QLocalSocket> second, start;
    Obj savedParams, deletedParams, stopParams;
    Array starts, sessions;
    Array projects{profile("A"), profile("B"), profile("C")};
    for (int i = 1; i <= 30; ++i)
      projects.append(profile(QStringLiteral("Archiv %1").arg(i)));
    connect(&server, &QLocalServer::newConnection, &server, [&] {
      auto s = server.nextPendingConnection();
      connect(s, &QLocalSocket::readyRead, s, [&, s] {
        if (!s->canReadLine())
          return;
        const auto msg = QJsonDocument::fromJson(s->readLine()).object();
        const auto method = msg["method"].toString();
        if (method == "system.doctor")
          reply(s, Obj{{"fuse", true}, {"openat2", true}});
        else if (method == "profile.list")
          reply(s, projects);
        else if (method == "profile.get") {
          const auto key = msg["params"]["profile_id"].toString();
          if (key == "B")
            second = s; // Hold the response across several event loop turns.
          else
            reply(s, profile(key));
        } else if (method == "profile.save") {
          savedParams = msg["params"].toObject();
          auto updated = profile(savedParams["profile_id"].toString());
          updated["profile"] = savedParams["profile"];
          updated["name"] = updated["profile"].toObject()["name"];
          updated["revision"] = 2;
          projects[2] = updated;
          reply(s, updated);
        } else if (method == "profile.delete") {
          deletedParams = msg["params"].toObject();
          projects.removeLast();
          reply(s, Obj{});
        } else if (method == "share.start") {
          starts.append(msg["params"]);
          start = s;
        } else if (method == "share.status") {
          reply(s, Obj{{"sessions", sessions}});
        } else if (method == "share.stop") {
          stopParams = msg["params"].toObject();
          sessions = {};
          reply(s, Array{});
        } else
          reply(s, Obj{});
      });
    });
    Window w;
    w.show();
    auto list = w.findChild<QListWidget *>("profiles");
    auto add = w.findChild<QPushButton *>("new");
    auto stopAll = w.findChild<QPushButton *>("stopAll");
    auto settings = w.findChild<QPushButton *>("settings");
    auto ignore = list->findChild<QPushButton *>("edit");
    auto rename = w.findChild<QPushButton *>("renameVolume");
    auto remove = w.findChild<QPushButton *>("deleteVolume");
    auto title = w.findChild<QLabel *>("name");
    QTRY_COMPARE(title->text(), "A");
    QTRY_VERIFY(add->isEnabled());
    QVERIFY(!w.findChild<QPushButton *>("groupStart"));
    QVERIFY(!stopAll->isVisible());
    const auto gear = settings->geometry();
    const auto folders = list->geometry();
    // Enter the list before leaving, even if the previous offscreen window
    // happened to leave the system cursor over the first row.
    hoverFolder(list, 0);
    movePointer(add);
    QTRY_VERIFY(!ignore->isVisible() && !rename->isVisible() && !remove->isVisible());
    const auto box = list->visualItemRect(list->item(1));
    hoverFolder(list, 1);
    QTRY_VERIFY(rename->isVisible() && remove->isVisible());
    QCOMPARE(list->currentRow(), 0);
    QCOMPARE(title->text(), "A");
    QCOMPARE(list->visualItemRect(list->item(1)), box);
    checkActionTip(ignore, "Ignorefile bearbeiten", "B");
    checkActionTip(rename, "Umbenennen", "B");
    checkActionTip(remove, "Aus ScopeFS entfernen", "B");
    QVERIFY(box.contains(rename->geometry()) && box.contains(remove->geometry()));
    QVERIFY(ignore->geometry().right() < rename->geometry().left());
    QVERIFY(rename->geometry().right() < remove->geometry().left());
    for (auto button : {ignore, rename, remove}) {
      movePointer(button);
      QVERIFY(button->isVisible() && button->isEnabled());
      QVERIFY(!button->icon().isNull() && button->text().isEmpty());
      QVERIFY(button->width() - button->iconSize().width() >= 12);
    }
    // Supersede a click before the requested profile arrives.
    int dialogs = 0;
    bool confirmRemoval = false;
    QString renameText, removeText;
    QTimer answer;
    connect(&answer, &QTimer::timeout, &w, [&] {
      auto dialog = QApplication::activeModalWidget();
      if (auto d = qobject_cast<QInputDialog *>(dialog)) {
        ++dialogs;
        if (dialogs == 2) {
          checkFrame(d);
          capture(d, "rename-frame");
          checkMaximize(d);
        }
        renameText = d->textValue();
        d->setTextValue("Neuer Name");
        d->accept();
      } else if (dialog && dialog->objectName() == "prompt") {
        auto d = dialog->findChild<QDialogButtonBox *>();
        ++dialogs;
        if (dialogs == 1) {
          checkFrame(dialog);
          capture(dialog, "confirm-frame");
          checkMaximize(dialog);
          QVERIFY(d->button(QDialogButtonBox::Cancel)->isDefault());
        }
        removeText = dialog->findChild<QLabel *>("promptText")->text();
        if (confirmRemoval) {
          for (auto button : d->buttons())
            if (d->buttonRole(button) == QDialogButtonBox::DestructiveRole)
              return button->click();
        }
        d->button(QDialogButtonBox::Cancel)->click();
      }
    });
    answer.start(10);
    struct Changes : QObject {
      int count = 0;
      bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() == QEvent::EnabledChange || e->type() == QEvent::Hide)
          ++count;
        return false;
      }
    } changes;
    add->installEventFilter(&changes);
    QTest::mouseClick(remove, Qt::LeftButton);
    QTRY_VERIFY(second);
    QCOMPARE(list->currentRow(), 1);
    QCOMPARE(changes.count, 0);
    // The row controls stay steady while just the details are loading.
    QVERIFY(rename->isVisible() && rename->isEnabled());
    QVERIFY(list->isEnabled());
    // The label in the same container selects the folder. Neither it nor
    // the space between the ribbons should flip a switch.
    const auto third = list->visualItemRect(list->item(2));
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier,
                      QPoint(third.left() + 66, third.center().y()));
    QTRY_COMPARE(title->text(), "C");
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier,
                      QPoint(third.left() + 25, third.top()));
    QVERIFY(switchReady(list, 2, Qt::Unchecked));
    QVERIFY(starts.isEmpty());
    reply(second, profile("B"));
    QTRY_VERIFY(!second || second->state() == QLocalSocket::UnconnectedState);
    QCOMPARE(title->text(), "C");
    QCOMPARE(dialogs, 0);
    QCOMPARE(changes.count, 0);
    hoverFolder(list, 2);
    QVERIFY(rename->isEnabled());

    // Superseding a delayed ignore file request must not open another editor.
    second.clear();
    hoverFolder(list, 1);
    QTest::mouseClick(ignore, Qt::LeftButton);
    QTRY_VERIFY(second);
    QVERIFY(!QApplication::activeModalWidget());
    list->setCurrentRow(2);
    reply(second, profile("B"));
    QTRY_VERIFY(!second || second->state() == QLocalSocket::UnconnectedState);
    QCOMPARE(title->text(), "C");
    QVERIFY(!QApplication::activeModalWidget());
    hoverFolder(list, 2);

    // A failed read must not leave the sidebar pointing at a different
    // project from the one whose actions are enabled.
    second.clear();
    list->setCurrentRow(1);
    QTRY_VERIFY(second);
    second->write("{\"v\":1,\"id\":\"qt\",\"error\":{\"code\":\"NOT_FOUND\","
                  "\"message\":\"Missing project\"}}\n");
    QTRY_COMPARE(list->currentRow(), 2);
    QCOMPARE(title->text(), "C");
    QVERIFY(rename->isEnabled());
    QCOMPARE(changes.count, 0);

    // Starting a share is exclusive even if the read finishes first.
    second.clear();
    list->setCurrentRow(1);
    QTRY_VERIFY(second);
    QCOMPARE(changes.count, 0);
    clickSwitch(list, 1);
    QTRY_VERIFY(start);
    QVERIFY(!add->isEnabled() && !list->isEnabled());
    QVERIFY(!ignore->isVisible() && !rename->isVisible() && !remove->isVisible());
    reply(second, profile("B"));
    QTRY_COMPARE(title->text(), "B");
    QVERIFY(!add->isEnabled() && !list->isEnabled());

    // Each switch submits just its own profile, even while the SMB server
    // is still starting. Stopping all shares still targets both sessions.
    auto acceptStart = [&](QString key) {
      const Obj target{{"profile_id", key}, {"expected_revision", 1},
                       {"confirm_direct", false}};
      const Obj params{{"projects", Array{target}}};
      QCOMPARE(starts.last().toObject(), params);
      sessions.append(Obj{{"profile_id", key}, {"session_id", "sid-" + key},
                          {"status", "active"}, {"samba", Obj{{"state", "mounted"}}}});
      reply(start, Array{});
      start.clear();
    };
    acceptStart("B");
    QTRY_VERIFY(switchReady(list, 1, Qt::Checked));
    QTRY_VERIFY(stopAll->isVisible() && stopAll->isEnabled());
    QCOMPARE(settings->geometry(), gear);
    QCOMPARE(list->geometry(), folders);
    QVERIFY(stopAll->geometry().left() > gear.right());
    QVERIFY(qAbs(stopAll->geometry().center().y() - gear.center().y()) <= 1);
    QVERIFY(stopAll->width() >= stopAll->minimumSizeHint().width());
    QCOMPARE(list->visualItemRect(list->item(1)), box);
    QVERIFY(!w.findChild<QPushButton *>("copyPath")->isVisible());
    clickSwitch(list, 2);
    QTRY_VERIFY(start);
    acceptStart("C");
    QTRY_VERIFY(switchReady(list, 2, Qt::Checked));
    QVERIFY(switchReady(list, 1, Qt::Checked));
    QCOMPARE(starts.size(), 2);
    QVERIFY(stopAll->isVisible() && stopAll->isEnabled());
    stopAll->click();
    QTRY_VERIFY(switchReady(list, 1, Qt::Unchecked));
    QVERIFY(switchReady(list, 2, Qt::Unchecked));
    const Array targets{Obj{{"profile_id", "B"}, {"session_id", "sid-B"}},
                        Obj{{"profile_id", "C"}, {"session_id", "sid-C"}}};
    QCOMPARE(stopParams["projects"].toArray(), targets);
    QVERIFY(add->isEnabled() && !stopAll->isVisible());
    QCOMPARE(settings->geometry(), gear);
    QCOMPARE(list->geometry(), folders);

    // Both actions must use the hovered row, even with B still selected.
    hoverFolder(list, 0);
    QTest::mouseClick(remove, Qt::LeftButton);
    QTRY_COMPARE(dialogs, 1);
    QVERIFY(removeText.contains("„A“"));
    QVERIFY(deletedParams.isEmpty());
    QCOMPARE(title->text(), "A");
    QTRY_VERIFY(!w.findChild<QWidget *>("scrim"));
    hoverFolder(list, 2);
    QTest::mouseClick(rename, Qt::LeftButton);
    QTRY_COMPARE(dialogs, 2);
    QCOMPARE(renameText, "C");
    QTRY_COMPARE(savedParams["profile_id"].toString(), "C");
    const auto renamed = savedParams["profile"].toObject();
    QCOMPARE(renamed["source"].toString(), "/demo/C");
    QCOMPARE(renamed["name"].toString(), "Neuer Name");
    QCOMPARE(savedParams["expected_revision"].toInt(), 1);
    QTRY_COMPARE(title->text(), "Neuer Name");
    QTRY_VERIFY(!w.findChild<QWidget *>("scrim"));
    hoverFolder(list, 0);
    QTRY_VERIFY(remove->isVisible());
    movePointer(add);
    QTRY_VERIFY(!rename->isVisible() && !remove->isVisible());
    w.activateWindow();
    list->setFocus();
    QTRY_VERIFY(list->hasFocus());
    QTest::keyClick(list, Qt::Key_Delete);
    QCOMPARE(dialogs, 3);
    QVERIFY(removeText.contains("„Neuer Name“"));
    QVERIFY(deletedParams.isEmpty());
    QTRY_VERIFY(!w.findChild<QWidget *>("scrim"));
    w.activateWindow();
    list->setFocus();
    QTRY_VERIFY(list->hasFocus());
    QTest::keyClick(list, Qt::Key_F2);
    QCOMPARE(dialogs, 4);
    QCOMPARE(renameText, "Neuer Name");
    QTRY_VERIFY(!w.findChild<QWidget *>("scrim"));

    // Keep the pointer still while the viewport changes underneath it.
    auto bar = list->verticalScrollBar();
    QVERIFY(bar->maximum() > 0);
    hoverFolder(list, 0);
    QTRY_VERIFY(remove->isVisible());
    QTest::mousePress(remove, Qt::LeftButton);
    bar->setValue(bar->maximum());
    QVERIFY(!remove->isDown());
    QTest::mouseRelease(remove, Qt::LeftButton);
    QCOMPARE(dialogs, 4);
    auto search = w.findChild<QLineEdit *>();
    search->setText("Archiv 30");
    QTRY_VERIFY(!list->item(32)->isHidden() && list->item(2)->isHidden());
    QTRY_VERIFY_WITH_TIMEOUT(
        remove->isVisible() &&
            list->visualItemRect(list->item(32)).contains(remove->geometry()),
        1000);
    confirmRemoval = true;
    QTest::mouseClick(remove, Qt::LeftButton);
    QTRY_COMPARE(deletedParams["profile_id"].toString(), "Archiv 30");
    QCOMPARE(deletedParams["expected_revision"].toInt(), 1);
    QTRY_COMPARE(list->count(), 32);
  }
  void windowControls() {
    Window w;
    w.resize(720, 540);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    checkFrame(&w);
    const auto normal = w.size();
    auto scale = w.findChild<QToolButton *>("windowMaximize");
    QCOMPARE(scale->accessibleName(), "Maximieren");
    QTest::mouseClick(scale, Qt::LeftButton);
    QTRY_VERIFY(w.isMaximized());
    QTRY_COMPARE(scale->accessibleName(), "Wiederherstellen");
    QTest::mouseDClick(w.findChild<QWidget *>("windowFrame"), Qt::LeftButton);
    QTRY_VERIFY(!w.isMaximized());
    QTRY_COMPARE(w.size(), normal);
    w.findChild<QToolButton *>("windowMinimize")->click();
    QTRY_VERIFY(w.isMinimized());
    w.Show();
    QTRY_VERIFY(!w.isMinimized());
    w.findChild<QToolButton *>("windowClose")->click();
    QTRY_VERIFY(!w.isVisible());
  }
  void viewModes() {
    const auto checkCompactGear = [](Window &w) {
      auto gear = w.findChild<QPushButton *>("settings");
      auto add = w.findChild<QPushButton *>("new");
      QTRY_VERIFY(gear->isVisible() && add->isVisible());
      QCOMPARE(gear->parentWidget(), add->parentWidget());
      QTRY_VERIFY(add->x() > gear->geometry().right());
      QCOMPARE(gear->size(), add->size());
      QCOMPARE(gear->y(), add->y());
      QTRY_COMPARE(add->geometry().right(),
                   add->parentWidget()->contentsRect().right());
    };
    const auto chooseView = [](Window &w, const QString &value) {
      auto cover = w.findChild<QWidget *>("viewCover");
      QVERIFY(cover);
      w.findChild<QPushButton *>("settings")->click();
      auto mode = w.findChild<QComboBox *>("viewMode");
      QTRY_VERIFY(mode->isVisible());
      QTRY_VERIFY(!cover->isVisible());
      QCOMPARE(w.findChild<QLabel *>("settingsTitle")->text(), "Darstellung");
      mode->setCurrentIndex(mode->findData(value));
      QCOMPARE(mode->currentData().toString(), value);
      w.findChild<QPushButton *>("settingsBack")->click();
      QTRY_VERIFY(!cover->isVisible());
    };
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const auto runtime = qgetenv("XDG_RUNTIME_DIR");
    QSettings prefs("ScopeFS", "Desktop");
    auto restore = qScopeGuard([&] {
      if (runtime.isNull())
        qunsetenv("XDG_RUNTIME_DIR");
      else
        qputenv("XDG_RUNTIME_DIR", runtime);
      prefs.remove("view/mode");
      prefs.setValue("view/language", "de");
      language::apply("de");
    });
    qputenv("XDG_RUNTIME_DIR", tmp.path().toUtf8());
    QVERIFY(QDir(tmp.path()).mkdir("scopefs"));
    QLocalServer server;
    QVERIFY(server.listen(tmp.filePath("scopefs/control.sock")));
    const auto profile = [](QString key, bool configured) {
      return Obj{{"id", key}, {"name", key}, {"revision", 1},
                 {"configured", configured}, {"mode", "read_only"},
                 {"profile", Obj{{"name", key}, {"source", "/demo/" + key},
                                 {"mode", "read_only"}, {"exclude", Array{".env"}}}}};
    };
    auto project = profile("Website", true);
    auto other = profile("Dokumentation", false);
    auto otherProfile = other["profile"].toObject();
    otherProfile["exclude"] = Array{"private/"};
    other["profile"] = otherProfile;
    Array sessions;
    Obj saved;
    int trees = 0;
    bool empty = false;
    connect(&server, &QLocalServer::newConnection, &server, [&] {
      auto s = server.nextPendingConnection();
      connect(s, &QLocalSocket::readyRead, s, [&, s] {
        if (!s->canReadLine())
          return;
        const auto msg = QJsonDocument::fromJson(s->readLine()).object();
        const auto method = msg["method"].toString();
        const auto params = msg["params"].toObject();
        QJsonValue reply = Obj{};
        if (method == "system.doctor")
          reply = Obj{{"fuse", true}, {"openat2", true}};
        else if (method == "profile.list")
          reply = empty ? Array{} : Array{project, other, profile("Mobile App", true),
                                          profile("Design", true)};
        else if (method == "profile.get")
          reply = params["profile_id"] == project["id"] ? project : other;
        else if (method == "profile.save") {
          saved = params;
          project["profile"] = params["profile"];
          project["revision"] = 2;
          reply = project;
        } else if (method == "share.status") {
          const Obj endpoint{{"sessions", Obj{{"Website", "sid"}}},
                             {"links", Obj{{"Website", "smb://127.0.0.1/Website"}}},
                             {"projects", Obj{{"Website", "vol24482"}}},
                             {"url", "smb://127.0.0.1/Volumes"}};
          reply = Obj{{"sessions", sessions}, {"server", endpoint},
                      {"network", Obj{{"state", "local"}}}};
        } else if (method == "share.start") {
          const auto target = params["projects"].toArray().first().toObject();
          QCOMPARE(target["expected_revision"], project["revision"]);
          sessions = Array{Obj{{"profile_id", target["profile_id"]},
                               {"session_id", "sid"}, {"status", "active"},
                               {"samba", Obj{{"state", "mounted"}}}}};
        } else if (method == "share.stop")
          sessions = {};
        else if (method == "tree.list") {
          ++trees;
          reply = Obj{{"entries", Array{}}, {"rights", Array{}}};
        }
        s->write(QJsonDocument(Obj{{"v", 1}, {"id", "qt"}, {"result", reply}})
                     .toJson(QJsonDocument::Compact) + '\n');
      });
    });
    {
      Window w;
      // The full view starts as small as its content permits.
      QCOMPARE(w.size(), w.minimumSizeHint().boundedTo(
                             w.screen()->availableGeometry().size()));
      // The offscreen display is only 533 × 533 at 150% scaling.
      const auto available = w.screen()->availableGeometry().size() - QSize(40, 60);
      w.resize(QSize(760, 650).boundedTo(available));
      w.show();
      QVERIFY(QTest::qWaitForWindowExposed(&w));
      auto mode = w.findChild<QComboBox *>("viewMode");
      QVERIFY(!w.findChild<QPushButton *>("switchView"));
      auto list = w.findChild<QListWidget *>("profiles");
      auto tree = w.findChild<QTreeView *>("tree");
      auto tabs = w.findChild<QTabBar *>("views");
      auto edit = w.findChild<QPushButton *>("edit");
      auto split = w.findChild<QSplitter *>();
      auto model = qobject_cast<Tree *>(tree->model());
      QTRY_VERIFY(trees && tree->isVisible() && !model->loading());
      QCOMPARE(mode->currentData().toString(), "full");
      QCOMPARE(edit->parentWidget(), list->viewport());
      QVERIFY(edit->text().isEmpty() && !edit->icon().isNull());
      QVERIFY(!mode->isVisible());
      const auto full = w.size();
      QCOMPARE(full, full.boundedTo(w.screen()->availableGeometry().size()));
      const auto widths = split->sizes();
      auto gear = w.findChild<QPushButton *>("settings");
      const auto fullGear = gear->geometry();
      hoverFolder(list, 1);
      capture(&w, "full-actions");
      const auto initialRequests = trees;
      chooseView(w, "minimal");
      QTRY_VERIFY(list->isVisible());
      checkCompactGear(w);
      auto stopAll = w.findChild<QPushButton *>("stopAll");
      QVERIFY(!stopAll->sizePolicy().retainSizeWhenHidden());
      QVERIFY(!tree->isVisible() && !tabs->isVisible());
      QCOMPARE(tree->model()->rowCount(), 0);
      QVERIFY(w.findChild<QLabel *>("fileStats")->text().isEmpty());
      QCOMPARE(prefs.value("view/mode").toString(), "minimal");
      QCOMPARE(list->currentRow(), 0);
      hoverFolder(list, 1);
      QCOMPARE(list->currentRow(), 0);
      QCOMPARE(edit->accessibleName(), "Ignorefile bearbeiten · Dokumentation");
      capture(&w, "minimal");
      checkActionTip(edit, "Ignorefile bearbeiten", "Dokumentation");
      movePointer(edit);
      QTRY_VERIFY(edit->underMouse());
      checkTooltip(edit, edit->rect().center(), edit->toolTip(), "volume-ignorefile");
      QTRY_VERIFY(!QToolTip::isVisible());
      QTest::mouseClick(edit, Qt::LeftButton);
      QTRY_VERIFY(QApplication::activeModalWidget());
      auto dialog = QApplication::activeModalWidget();
      QCOMPARE(dialog->windowTitle(), "Ignorefile · Dokumentation");
      QCOMPARE(dialog->findChild<QPlainTextEdit *>("patterns")->toPlainText(),
               "private/");
      dialog->close();
      QTRY_VERIFY(!QApplication::activeModalWidget());
      hoverFolder(list, 0);
      QCOMPARE(list->currentRow(), 1);
      checkActionTip(edit, "Ignorefile bearbeiten", "Website");
      QTest::mouseClick(edit, Qt::LeftButton);
      QTRY_VERIFY(QApplication::activeModalWidget());
      dialog = QApplication::activeModalWidget();
      checkFrame(dialog);
      QCOMPARE(dialog->windowTitle(), "Ignorefile · Website");
      auto patterns = dialog->findChild<QPlainTextEdit *>("patterns");
      QVERIFY(patterns && !patterns->isReadOnly());
      QCOMPARE(patterns->accessibleName(), "Ignorefile");
      QCOMPARE(patterns->toPlainText(), ".env");
      capture(dialog, "minimal-editor");
      checkMaximize(dialog);
      dialog->findChild<QToolButton *>("windowMinimize")->click();
      QTRY_VERIFY(w.isMinimized());
      w.Show();
      QTRY_VERIFY(!w.isMinimized() && dialog->isVisible());
      patterns->appendPlainText("*.log");
      dialog->findChild<QPushButton *>("acceptVolume")->click();
      QTRY_VERIFY(!QApplication::activeModalWidget());
      QCOMPARE(saved["profile_id"].toString(), "Website");
      QCOMPARE(saved.value("profile")["exclude"].toArray(), Array({".env", "*.log"}));
      clickSwitch(list, 0);
      QTRY_VERIFY(switchReady(list, 0, Qt::Checked));
      QVERIFY(list->item(0)->toolTip().contains("Freigabe beenden"));
      QVERIFY(stopAll->isVisible());
      checkCompactGear(w);
      hoverFolder(list, 0, false);
      checkActionTip(edit, "Ignorefile ansehen", "Website");
      QVERIFY(!list->findChild<QPushButton *>("renameVolume")->isVisible());
      capture(&w, "ignorefile-active");
      QTest::mouseClick(edit, Qt::LeftButton);
      dialog = QApplication::activeModalWidget();
      QVERIFY(dialog);
      patterns = dialog->findChild<QPlainTextEdit *>("patterns");
      QVERIFY(patterns && patterns->isReadOnly());
      QCOMPARE(patterns->toPlainText(), ".env\n*.log");
      dialog->findChild<QToolButton *>("windowClose")->click();
      QTRY_VERIFY(!QApplication::activeModalWidget());
      QCOMPARE(trees, initialRequests);
      chooseView(w, "full");
      QTRY_VERIFY(tree->isVisible() && !model->loading());
      QVERIFY(trees > initialRequests);
      QTRY_COMPARE(w.size(), full);
      QTRY_COMPARE(split->sizes(), widths);
      QTRY_COMPARE(gear->geometry(), fullGear);
      QVERIFY(stopAll->geometry().left() > gear->geometry().right());
      QVERIFY(stopAll->sizePolicy().retainSizeWhenHidden());
      QVERIFY(switchReady(list, 0, Qt::Checked));
      w.findChild<QPushButton *>("settings")->click();
      QVERIFY(mode->isVisible());
      mode->setCurrentIndex(mode->findData("minimal"));
      auto language = w.findChild<QComboBox *>("language");
      language->setCurrentIndex(language->findData("en"));
      QCOMPARE(mode->accessibleName(), "View");
      QTRY_COMPARE(w.findChild<QToolButton *>("windowMaximize")->toolTip(),
                   "Maximize");
      QCOMPARE(edit->toolTip(), "View ignore file");
      QCOMPARE(mode->itemText(mode->findData("full")), "Full");
      QCOMPARE(w.findChild<QLabel *>("settingsTitle")->text(), "Appearance");
      language->setCurrentIndex(language->findData("de"));
      w.findChild<QPushButton *>("settingsBack")->click();
      QTRY_VERIFY(list->isVisible() && !tree->isVisible());
      QCOMPARE(w.findChild<QLabel *>("volumeSection")->text(), "FREIGABEN");
      capture(&w, "minimal-active");
    }
    // A compact launch must not request the tree, including the delayed
    // recursive file count. Settings temporarily expand just the window.
    trees = 0;
    Window w;
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    auto list = w.findChild<QListWidget *>("profiles");
    auto tree = w.findChild<QTreeView *>("tree");
    auto edit = w.findChild<QPushButton *>("edit");
    QTRY_VERIFY(switchReady(list, 0, Qt::Checked));
    QVERIFY(!tree->isVisible());
    hoverFolder(list, 1);
    list->setFocus();
    QTest::keyClick(list, Qt::Key_I, Qt::ControlModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    QCOMPARE(QApplication::activeModalWidget()->windowTitle(), "Ignorefile · Website");
    QVERIFY(QApplication::activeModalWidget()->findChild<QPlainTextEdit *>("patterns")->isReadOnly());
    QApplication::activeModalWidget()->close();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    const auto small = w.size();
    QVERIFY(small.width() < 600);
    checkCompactGear(w);
    auto gear = w.findChild<QPushButton *>("settings");
    auto add = w.findChild<QPushButton *>("new");
    auto back = w.findChild<QPushButton *>("settingsBack");
    auto menu = w.findChild<QWidget *>("settingsMenu");
    auto sections = w.findChild<QSplitter *>()->widget(1);
    auto motion = w.findChild<QCheckBox *>("reduceMotion");
    QVERIFY(back && menu && motion);
    checkFrame(&w);
    gear->setFocus();
    QTest::keyClick(gear, Qt::Key_Tab);
    QCOMPARE(w.focusWidget(), add);

    auto cover = w.findChild<QWidget *>("viewCover");
    auto fade = w.findChild<QVariantAnimation *>("coverFade");
    QVERIFY(cover && fade && cover->isHidden());
    QTest::mouseClick(gear, Qt::LeftButton);
    QCOMPARE(w.size(), small);
    QVERIFY(list->isVisible() && !menu->isVisible());
    QVERIFY(cover->isVisible() && !w.centralWidget()->graphicsEffect());
    fade->setCurrentTime(fade->duration() / 2);
    const auto interrupted = fade->currentValue();
    back->click();
    QCOMPARE(fade->startValue(), interrupted);
    QTRY_VERIFY(cover->isHidden());
    QVERIFY(list->isVisible() && !gear->isChecked());
    QCOMPARE(w.size(), small);
    // Keep checking for intermediate window sizes and an actual fade-in.
    struct CoverPaints : QObject {
      QVariantAnimation *fade;
      QList<QSize> sizes;
      bool revealing = false;
      bool eventFilter(QObject *obj, QEvent *event) override {
        if (event->type() == QEvent::Paint) {
          const auto size = static_cast<QWidget *>(obj)->size();
          if (sizes.isEmpty() || sizes.last() != size)
            sizes.append(size);
          const auto opacity = fade->currentValue().toReal();
          if (fade->endValue().toReal() == 0. && opacity > 0. && opacity < 1.)
            revealing = true;
        }
        return false;
      }
    } painted;
    painted.fade = fade;
    cover->installEventFilter(&painted);
    // Sample the whole rendered window just before changing the layout and
    // before revealing it. A zero-opacity splitter can leave its viewport
    // visible even though the animation reports the expected opacity.
    QList<QSize> covered;
    auto inspect = connect(fade, &QVariantAnimation::stateChanged, &painted,
                           [&](QAbstractAnimation::State state) {
      const bool hiding = fade->endValue().toReal() == 1.;
      if (state != (hiding ? QAbstractAnimation::Stopped : QAbstractAnimation::Running))
        return;
      QCOMPARE(cover->geometry(), w.rect());
      const auto image = w.grab().toImage().convertToFormat(QImage::Format_RGB32);
      QVERIFY(!image.isNull());
      const auto pixel = w.palette().base().color().rgb();
      const auto begin = reinterpret_cast<const QRgb *>(image.constBits());
      QVERIFY(std::all_of(begin, begin + image.width() * image.height(),
                          [pixel](QRgb p) { return p == pixel; }));
      covered.append(w.size());
    });
    gear->click();
    QTRY_VERIFY(menu->isVisible() && cover->isHidden());
    const auto large = w.size();
    QVERIFY(!w.isMaximized() && !w.isFullScreen());
    QCOMPARE(large, large.boundedTo(w.screen()->availableGeometry().size()));
    QTRY_COMPARE(w.size(), w.minimumSize());
    if (large.width() < w.screen()->availableGeometry().width() &&
        large.height() < w.screen()->availableGeometry().height())
      checkPageFits(w);
    QVERIFY(large.width() > small.width() && !list->isVisible());
    QVERIFY(sections->isVisible());
    QCOMPARE(covered, QList<QSize>({small, large}));
    QCOMPARE(painted.sizes, covered);
    QVERIFY(painted.revealing);
    covered.clear();
    painted.sizes.clear();
    painted.revealing = false;
    back->click();
    QCOMPARE(w.size(), large);
    QTRY_VERIFY(list->isVisible() && cover->isHidden());
    QCOMPARE(w.size(), small);
    cover->removeEventFilter(&painted);
    disconnect(inspect);
    QCOMPARE(covered, QList<QSize>({large, small}));
    QCOMPARE(painted.sizes, covered);
    QVERIFY(painted.revealing);
    QVERIFY(!sections->isVisible());
    QCOMPARE(w.focusWidget(), gear);
    QTest::mouseClick(gear, Qt::LeftButton);
    QTRY_VERIFY(menu->isVisible());
    QTRY_COMPARE(w.size(), large);
    motion->click();
    QVERIFY(cover->isHidden());
    QTRY_VERIFY(gear->isVisible() && gear->y() > w.height() / 2);
    checkFrame(&w);
    capture(&w, "expanded-settings");
    back->click();
    QTRY_COMPARE(w.size(), small);
    QVERIFY(cover->isHidden());
    QVERIFY(!w.findChild<QGraphicsOpacityEffect *>());
    gear->click();
    QTRY_COMPARE(w.size(), large);
    QVERIFY(cover->isHidden());
    motion->click();
    back->click();
    QTRY_VERIFY(cover->isHidden());
    QTRY_COMPARE(w.size(), small);
    // The splitter drops its one-pixel handle on the next layout pass.
    QTRY_COMPARE(w.findChild<QWidget *>("rail")->width(), small.width());
    checkCompactGear(w);
    QCOMPARE(w.focusWidget(), gear);
    w.findChild<QPushButton *>("stopAll")->click();
    QTRY_VERIFY(switchReady(list, 0, Qt::Unchecked));
    QVERIFY(list->item(0)->toolTip().contains("Freigabe starten"));
    // Let the window manager apply the new minimum before we save this size.
    QGuiApplication::sync();
    QCOMPARE(w.size(), small);
    // Resizing compact settings must not resize either project view.
    gear->click();
    QTRY_VERIFY(menu->isVisible() && cover->isHidden());
    const auto available = w.screen()->availableGeometry().size();
    w.resize((large + QSize(32, 36)).boundedTo(available));
    QTest::qWait(100);
    const auto custom = w.size();
    back->click();
    QTRY_VERIFY(list->isVisible() && cover->isHidden());
    QCOMPARE(w.size(), small);
    gear->click();
    QTRY_VERIFY(menu->isVisible() && cover->isHidden());
    QCOMPARE(w.size(), custom);
    QVERIFY(!w.isMaximized());
    back->click();
    QTRY_VERIFY(list->isVisible() && cover->isHidden());
    QCOMPARE(w.size(), small);
    list->setCurrentRow(1);
    auto configure = w.findChild<QPushButton *>("configure");
    QTRY_VERIFY(configure->isVisible() && configure->isEnabled());
    hoverFolder(list, 1);
    QCOMPARE(edit->accessibleName(), "Ignorefile bearbeiten · Dokumentation");
    QVERIFY(!list->item(1)->flags().testFlag(Qt::ItemIsUserCheckable));
    capture(&w, "minimal-new");
    QTest::qWait(250);
    QCOMPARE(trees, 0);
    configure->click();
    QTRY_VERIFY(trees && tree->isVisible());
    QCOMPARE(list->currentRow(), 1);
    QCOMPARE(prefs.value("view/mode").toString(), "full");
    QVERIFY(sessions.isEmpty());
    // The first full view takes just the space it needs, and none of its
    // pages may enlarge the window behind the user's back.
    QTRY_VERIFY(cover->isHidden());
    QTRY_COMPARE(w.size(), w.minimumSize());
    const auto compact = w.size();
    const auto checkCompact = [&](const char *page) {
      QTest::qWait(60);
      QVERIFY2(w.size() == compact, page);
      if (compact.width() < available.width() && compact.height() < available.height())
        checkPageFits(w);
    };
    checkCompact("files");
    auto views = w.findChild<QTabBar *>("views");
    views->setCurrentIndex(2);
    checkCompact("history");
    views->setCurrentIndex(0);
    gear->click();
    QTRY_VERIFY(menu->isVisible());
    checkCompact("general");
    w.findChild<QPushButton *>("connect")->click();
    auto access = w.findChild<QComboBox *>("credentialScope");
    QTRY_VERIFY(access && access->isVisible());
    for (int row = 0; row < access->count(); ++row) {
      access->setCurrentIndex(row);
      checkCompact("credentials");
    }
    capture(&w, "full-compact-credentials");
    back->click();
    QTRY_VERIFY(tree->isVisible());
    checkCompact("files again");
    auto counts = w.findChild<QLabel *>("fileStats");
    QTRY_VERIFY(counts->text().contains("Unvollständig"));
    QVERIFY(counts->sizeHint().width() <= counts->width());
    capture(&w, "full-compact");

    empty = true;
    prefs.setValue("view/mode", "minimal");
    Window first;
    first.show();
    auto addFirst = first.findChild<QPushButton *>("addFirst");
    QTRY_VERIFY(addFirst->isVisible() && addFirst->isEnabled());
    QVERIFY(!first.findChild<QPushButton *>("edit")->isVisible());
    checkCompactGear(first);
    capture(&first, "minimal-empty");
    chooseView(first, "full");
    QTRY_VERIFY(addFirst->isVisible() &&
                first.findChild<QWidget *>("canvas")->isVisible());
    QTRY_VERIFY(!first.findChild<QGraphicsOpacityEffect *>());
    QVERIFY(!first.isMaximized());
    first.resize(QSize(740, 610).boundedTo(
        first.screen()->availableGeometry().size() - QSize(40, 60)));
    const auto normal = first.size();
    first.showMaximized();
    chooseView(first, "minimal");
    QTRY_VERIFY(!first.isMaximized() && first.width() < 600);
    first.findChild<QPushButton *>("settings")->click();
    QTRY_VERIFY(first.findChild<QWidget *>("generalPage")->isVisible());
    QTRY_VERIFY(first.findChild<QWidget *>("viewCover")->isHidden());
    QVERIFY(!first.isMaximized());
    auto mode = first.findChild<QComboBox *>("viewMode");
    mode->setCurrentIndex(mode->findData("full"));
    first.findChild<QPushButton *>("settingsBack")->click();
    QTRY_VERIFY(first.isMaximized());
    first.showNormal();
    QTRY_COMPARE(first.size(), normal);
  }
  void fileCounts() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const auto saved = qgetenv("XDG_RUNTIME_DIR");
    auto restore = qScopeGuard([&] {
      if (saved.isNull())
        qunsetenv("XDG_RUNTIME_DIR");
      else
        qputenv("XDG_RUNTIME_DIR", saved);
    });
    qputenv("XDG_RUNTIME_DIR", tmp.path().toUtf8());
    QVERIFY(QDir(tmp.path()).mkdir("scopefs"));
    QLocalServer server;
    QVERIFY(server.listen(tmp.filePath("scopefs/control.sock")));
    const Array allow{Obj{{"allowed", true}}, Obj{{"allowed", true}}};
    QPointer<QLocalSocket> held;
    connect(&server, &QLocalServer::newConnection, &server, [&] {
      auto s = server.nextPendingConnection();
      connect(s, &QLocalSocket::readyRead, s, [&, s] {
        if (!s->canReadLine())
          return;
        const auto msg = QJsonDocument::fromJson(s->readLine()).object();
        const auto params = msg["params"].toObject();
        const auto name = params["draft"]["name"].toString();
        if (name == "Slow") {
          held = s;
          return;
        }
        Obj answer{{"v", 1}, {"id", "qt"}};
        if (name == "Missing" || params["path"] == "/locked") {
          answer["error"] = Obj{{"code", "SOURCE"}, {"message", "unavailable"}};
        } else {
          const bool enabled = name == "Allowed";
          const Array deny{Obj{{"allowed", false}}, Obj{{"allowed", false}}};
          Array entries{Obj{{"name", "a.txt"}, {"dir", false},
                            {"rights", enabled ? allow : deny}}};
          if (name == "Partial")
            entries.append(Obj{{"name", "locked"}, {"dir", true}, {"rights", allow}});
          answer["result"] = Obj{{"rights", allow}, {"entries", entries}};
        }
        s->write(QJsonDocument(answer).toJson(QJsonDocument::Compact) + '\n');
      });
    });
    FileStats counts;
    counts.setProject("A", 1, {{"name", "Slow"}}, false);
    QTRY_VERIFY(held);
    counts.setProject("B", 1, {{"name", "Allowed"}}, false);
    QTRY_COMPARE(counts.accessibleName(), "Dateien gesamt 1, In der Agentenansicht 1");
    QTRY_VERIFY(!held || held->state() == QLocalSocket::UnconnectedState);
    counts.setProject("B", 2, {{"name", "Denied"}}, false);
    QTRY_COMPARE(counts.accessibleName(), "Dateien gesamt 1, In der Agentenansicht 0");
    counts.setProject("B", 3, {{"name", "Partial"}}, false);
    QTRY_VERIFY(counts.accessibleName().contains("Unvollständig"));
    counts.setProject("C", 1, {{"name", "Missing"}}, false);
    QTRY_COMPARE(counts.accessibleName(), "Dateizahl nicht verfügbar");
    counts.setProject({}, 0, {}, false);
    QVERIFY(counts.text().isEmpty() && counts.toolTip().isEmpty());
  }
  // Read only the active sample and use Qt's private offscreen clipboard.
  void finderAddress() {
    const bool live = qEnvironmentVariableIsSet("SCOPEFS_TEST_MAC_DEMO");
    if (QGuiApplication::platformName() != "offscreen")
      QSKIP("Needs the private offscreen clipboard");
    const auto host = live ? qEnvironmentVariable("SCOPEFS_TEST_CLIENT_IP")
                           : QString("192.168.214.2");
    const auto saved = qgetenv("XDG_RUNTIME_DIR");
    auto restore = qScopeGuard([&] {
      if (saved.isNull())
        qunsetenv("XDG_RUNTIME_DIR");
      else
        qputenv("XDG_RUNTIME_DIR", saved);
    });
    QTemporaryDir tmp;
    QLocalServer server;
    bool started = false, published = false, forwarded = false, ipReady = false;
    bool extraFile = false;
    const QString longUrl =
        "smb://127.0.0.1/Projekt%20mit%20einem%20langen%20Namen%20und%20Extras";
    if (live) {
      QVERIFY(QFileInfo::exists("/etc/scopefs/mac-demo"));
    } else {
      // Exercise the real credential dialog with synthetic forwarding status.
      QVERIFY(tmp.isValid());
      qputenv("XDG_RUNTIME_DIR", tmp.path().toUtf8());
      QVERIFY(QDir(tmp.path()).mkdir("scopefs"));
      QVERIFY(server.listen(tmp.filePath("scopefs/control.sock")));
      connect(&server, &QLocalServer::newConnection, &server, [&] {
        auto socket = server.nextPendingConnection();
        connect(socket, &QLocalSocket::readyRead, socket, [&, socket] {
          if (!socket->canReadLine())
            return;
          const auto request =
              QJsonDocument::fromJson(socket->readLine()).object();
          const auto method = request["method"].toString();
          const Obj ids{{"a", "sid"}};
          const Obj project{
              {"name", "Example"}, {"source", "/demo"}, {"mode", "read_only"}};
          const Obj profile{{"profile", project},
                            {"id", "a"},
                            {"configured", true},
                            {"name", "Example"},
                            {"revision", 1}};
          const Obj other{{"id", "b"}, {"name", "Privat"}, {"configured", true},
                          {"revision", 1},
                          {"profile", Obj{{"name", "Privat"}, {"source", "/privat"},
                                          {"mode", "read_only"}}}};
          const auto key = request["params"]["profile_id"].toString();
          QJsonValue reply;
          if (method == "share.start") {
            started = true;
            reply = Array{};
          } else if (method == "share.status") {
            const Obj session{{"profile_id", "a"},
                              {"session_id", "sid"},
                              {"status", "active"},
                              {"samba", Obj{{"state", "mounted"},
                                            {"account_number", 24482}}}};
            const auto link = forwarded ? QString("smb://127.0.0.1/Example")
                                        : longUrl;
            const Obj endpoint{{"sessions", ids},
                               {"links", Obj{{"a", link}}},
                               {"projects", Obj{{"a", "vol24482"}}},
                               {"owner", "owner"},
                               {"url", "smb://127.0.0.1/Volumes"}};
            reply = Obj{{"demo", forwarded},
                        {"external_ip", host},
                        {"server", published ? endpoint : Obj{}},
                        {"sessions", started ? Array{session} : Array{}},
                        {"network", Obj{{"state", !forwarded ? "local"
                                                  : ipReady ? "active" : "waiting"},
                                        {"sessions", ids},
                                        {"address", "10.0.2.15"},
                                        {"port", 445}}}};
          } else if (method == "system.doctor")
            reply = Obj{{"fuse", true}, {"openat2", true}};
          else if (method == "profile.list")
            reply = Array{profile, other};
          else if (method == "profile.get")
            reply = key == "b" ? other : profile;
          else if (method == "tree.list") {
            const auto params = request["params"].toObject();
            const auto path = params["path"].toString();
            auto rights = [](bool visible, bool read, QString reason = {}) {
              return Array{Obj{{"allowed", visible}, {"reason", reason}},
                           Obj{{"allowed", read}}, Obj{}, Obj{}, Obj{}};
            };
            const auto allow = rights(true, true);
            auto excluded = rights(false, false, "EXCLUDED");
            excluded[0] = Obj{{"reason", "EXCLUDED"}, {"rule_path", "*.env<&>"}};
            const auto named = rights(true, false);
            Array entries;
            auto add = [&](QString name, bool dir, Array access) {
              entries.append(Obj{{"name", name}, {"dir", dir},
                                 {"rights", access}});
            };
            int next = -1;
            if (params["draft"]["name"] == "Example") {
              if (path == "/") {
                add(".env", false, excluded);
                add(".git", true, excluded);
                auto access = [](const QString &path) {
                  const Obj locked{{"reason", "READ_ONLY"}};
                  return Array{
                      Obj{{"allowed", true}, {"reason", "EXPLICIT_ALLOW"},
                          {"scope", "subtree"}, {"rule_path", "/src"}},
                      Obj{{"allowed", true}, {"reason", "EXPLICIT_ALLOW"},
                          {"scope", "self"}, {"rule_path", path}},
                      locked, locked, locked};
                };
                add("README.md", false, access("/src/README.md"));
                add("composer.json", false,
                    access("/src/<a>&/" + QString(120, 'x') + "/composer.json"));
                add("config.php", false, named);
                add("src", true, allow);
                add("vendor", true, named);
              } else if (path == "/src" && params["offset"] == 0) {
                add("App.php", false, allow);
                add("Config.php", false, allow);
                next = 2;
              } else if (path == "/src") {
                add("Kernel.php", false, allow);
                if (extraFile)
                  add("New.php", false, allow);
              } else if (path == "/.git") {
                add("HEAD", false, excluded);
              } else if (path == "/vendor") {
                // This child cannot be listed through the unreadable folder.
                add("example.php", false, allow);
              }
            }
            reply = Obj{{"entries", entries}, {"next", next},
                        {"rights", path == "/vendor" ? named :
                                   path == "/.git" ? excluded : allow}};
          } else if (method == "share.credentials")
            reply =
                Obj{{"locked", key != "b"},
                    {"revision", "test"},
                    {"password", "sample"},
                    {"user", key == "a" ? "vol24482" : "owner"},
                    {"account_number", 24482}};
          else
            reply = Obj{};
          socket->write(
              QJsonDocument(Obj{{"v", 1}, {"id", "qt"}, {"result", reply}})
                  .toJson(QJsonDocument::Compact) +
              '\n');
        });
      });
    }
    Window w;
    w.resize(1024, 720);
    w.show();
    auto list = w.findChild<QListWidget *>("profiles");
    QTRY_VERIFY_WITH_TIMEOUT(list->count() > 0, 15000);
    for (int i = 0; i < list->count(); ++i)
      if (list->item(i)->data(Qt::UserRole + 1) == "Example")
        list->setCurrentRow(i);
    auto credentials = w.findChild<QPushButton *>("connect");
    QTRY_VERIFY(credentials->isEnabled());
    if (!live) {
      auto status = w.findChild<QLabel *>("smbAddress");
      auto target = w.findChild<QLabel *>("shareTarget");
      auto icon = w.findChild<QPushButton *>("copyPath");
      auto tree = w.findChild<QTreeView *>("tree");
      auto tabs = w.findChild<QTabBar *>("views");
      auto section = w.findChild<QLabel *>("volumeSection");
      auto title = w.findChild<QLabel *>("name");
      auto skipped = w.findChild<QLabel *>("skippedNotice");
      auto counts = w.findChild<QLabel *>("fileStats");
      auto settings = w.findChild<QPushButton *>("settings");
      auto network = w.findChild<QPushButton *>("network");
      QVERIFY(status && target && icon && tabs && tree);
      QCOMPARE(section->text(), "ORDNER");
      QTRY_VERIFY(switchReady(list, 0, Qt::Unchecked));
      QTRY_COMPARE(title->text(), "Example");
      QVERIFY(counts && counts->isVisible());
      // Include collapsed branches and later pages. The visible count
      // includes config.php even though its contents cannot be read.
      QTRY_COMPARE(counts->accessibleName(),
                   "Dateien gesamt 9, In der Agentenansicht 6");
      QVERIFY(counts->alignment().testFlag(Qt::AlignRight));
      QCOMPARE(counts->geometry().right(), tree->geometry().right());
      QVERIFY(!tree->isExpanded(tree->model()->index(
          5, 0, tree->model()->index(0, 0))));
      QVERIFY(skipped->text().isEmpty());
      QVERIFY(!list->item(0)->toolTip().contains('\n'));
      QVERIFY(!status->isVisible() && !icon->isVisible());
      capture(&w, "header-off");
      auto file = [tree](int row) {
        const auto model = tree->model();
        return model->index(row, 0, model->index(0, 0));
      };
      auto fileInfo = [&](int row, int role = Qt::ToolTipRole) {
        return file(row).data(role).toString();
      };
      auto checkFileTip = [&](int row, const QString &name) {
        checkTooltip(tree->viewport(), tree->visualRect(file(row)).center(),
                     fileInfo(row), name);
      };
      QCOMPARE(fileInfo(2).count("<tr>"), 6);
      QVERIFY(fileInfo(2).contains("Recht"));
      QVERIFY(fileInfo(2).contains("Schreibschutz"));
      QVERIFY(fileInfo(3).contains("&lt;a&gt;&amp;"));
      QVERIFY(fileInfo(3).contains("composer.json"));
      QVERIFY(fileInfo(3).contains("…"));
      const auto plain = fileInfo(3, Qt::AccessibleDescriptionRole);
      QVERIFY(plain.contains("/src/<a>&/"));
      QVERIFY(plain.contains(QString(120, 'x')));
      QCOMPARE(plain.count('\n'), 4);
      QVERIFY(!plain.contains("<table"));
      QVERIFY(fileInfo(0).contains("*.env&lt;&amp;&gt;"));
      QVERIFY(!fileInfo(0).contains("<table"));
      checkFileTip(2, "rights-dark");
      checkFileTip(3, "rights-long");
      checkFileTip(0, "rights-excluded");
      checkTooltip(counts, counts->rect().center(), counts->toolTip(), "rights-counts");
      const auto treeTop = tree->mapTo(&w, QPoint());
      const auto tabTop = tabs->mapTo(&w, QPoint());
      auto rename = w.findChild<QPushButton *>("renameVolume");
      auto add = w.findChild<QPushButton *>("new");
      const auto plusTop = add->mapTo(&w, QPoint());
      const auto gearTop = settings->mapTo(&w, QPoint());
      extraFile = true;
      w.activateWindow();
      tree->setFocus();
      QTRY_VERIFY(tree->hasFocus());
      QTest::keyClick(tree, Qt::Key_F5);
      QTRY_COMPARE(counts->accessibleName(),
                   "Dateien gesamt 10, In der Agentenansicht 7");
      clickSwitch(list, 0);
      QTRY_VERIFY(status->isVisible() && status->text().contains("geprüft"));
      QVERIFY(!icon->isVisible() && !icon->isEnabled());
      QCOMPARE(tree->mapTo(&w, QPoint()), treeTop);
      QCOMPARE(tabs->mapTo(&w, QPoint()), tabTop);
      QCOMPARE(add->mapTo(&w, QPoint()), plusTop);
      QCOMPARE(settings->mapTo(&w, QPoint()), gearTop);
      capture(&w, "header-start");
      QVERIFY(!target->isVisible());
      auto source = w.findChild<QWidget *>("canvas")->findChild<QLabel *>("caption");
      const auto heading = title->geometry().united(source->geometry());
      QVERIFY(qAbs(status->geometry().center().y() - heading.center().y()) <= 1);
      auto checkInactive = [&] {
        list->setCurrentRow(1);
        QVERIFY(!icon->isVisible() && !target->isVisible());
        QTRY_COMPARE(title->text(), "Privat");
        QTRY_COMPARE(counts->accessibleName(),
                     "Dateien gesamt 0, In der Agentenansicht 0");
        QVERIFY(!status->isVisible() && status->text().isEmpty());
        QVERIFY(status->toolTip().isEmpty() && target->toolTip().isEmpty());
        QVERIFY(!target->isVisible() && target->text().isEmpty());
        QVERIFY(!icon->isVisible() && !icon->isEnabled());
        QVERIFY(!network->isVisible());
        QVERIFY(w.findChild<QPushButton *>("stopAll")->isVisible());
        QCOMPARE(list->item(0)->checkState(), Qt::Checked);
        QCOMPARE(list->item(1)->checkState(), Qt::Unchecked);
        QVERIFY(skipped->text().isEmpty());
        QCOMPARE(tree->mapTo(&w, QPoint()), treeTop);
      };
      checkInactive();
      list->setCurrentRow(0);
      QTRY_VERIFY(status->isVisible() && status->text().contains("geprüft"));
      QVERIFY(!icon->isVisible());
      published = true;
      QTRY_VERIFY(icon->isVisible() && icon->isEnabled());
      QCOMPARE(status->text(), "Nur dieser Rechner");
      QVERIFY(w.findChild<QPushButton *>("network")->isVisible());
      QCOMPARE(target->toolTip(), longUrl);
      QVERIFY(target->fontMetrics().horizontalAdvance(longUrl) > target->width());
      capture(&w, "header-local");
      icon->click();
      QCOMPARE(QApplication::clipboard()->text(), longUrl);
      checkInactive();
      capture(&w, "inactive-with-share");
      settings->click();
      auto general = w.findChild<QPushButton *>("general");
      QVERIFY(general->isChecked() && !list->isVisible());
      QVERIFY(!w.findChild<QLineEdit *>("password"));
      credentials->click();
      QVERIFY(!QApplication::activeModalWidget());
      QPointer<QWidget> access = w.findChild<QWidget *>("credentialsPage");
      QVERIFY(access && access->isVisible() && credentials->isChecked());
      auto save = access->findChild<QPushButton *>("saveCredentials");
      auto cancel = access->findChild<QPushButton *>("cancelCredentials");
      auto user = access->findChild<QLineEdit *>("account");
      auto message = access->findChild<QLabel *>("accessMessage");
      QTRY_VERIFY(user->isEnabled() && !user->isReadOnly());
      checkPageFits(w);
      QVERIFY(user->toolTip().contains("a–z"));
      QVERIFY(message->text().isEmpty());
      QVERIFY(save->isVisible() && !cancel->isVisible());
      capture(&w, "credentials-editable");
      auto original = user->text();
      QTest::keyClicks(user, "x");
      QVERIFY(message->text().isEmpty());
      QVERIFY(cancel->isVisible() && save->isEnabled());
      QVERIFY(cancel->geometry().right() < save->geometry().left());
      auto answer = [&w](QDialogButtonBox::StandardButton response) {
        QTimer::singleShot(0, &w, [response] {
          auto box = QApplication::activeModalWidget()->findChild<QDialogButtonBox *>();
          QVERIFY(box);
          box->button(response)->click();
        });
      };
      answer(QDialogButtonBox::Cancel);
      general->click();
      QVERIFY(access && credentials->isChecked() && save->isEnabled());
      QVERIFY(user->text() != original);
      cancel->click();
      QCOMPARE(user->text(), original);
      QVERIFY(!save->isEnabled() && !cancel->isVisible());
      QTest::keyClicks(user, "y");
      answer(QDialogButtonBox::Yes);
      settings->click();
      QVERIFY(!settings->isChecked() && access.isNull());
      QVERIFY(list->isVisible() && list->currentRow() == 1);
      list->setCurrentRow(0);
      QTRY_VERIFY(icon->isVisible() && icon->isEnabled());
      QCOMPARE(target->text(), longUrl);
      forwarded = true;
      // The server is ready but the forwarded IP has not been confirmed.
      QTRY_VERIFY_WITH_TIMEOUT(!target->isVisible(), 10000);
      QVERIFY(!icon->isVisible() && !icon->isEnabled());
      QVERIFY(status->text().contains("geprüft"));
      QVERIFY(target->text().isEmpty() && target->toolTip().isEmpty());
      capture(&w, "header-awaiting-ip");
      ipReady = true;
      const auto url = "smb://" + host + "/Example";
      QTRY_COMPARE(target->text(), url);
      QTRY_COMPARE(counts->accessibleName(), "Dateien gesamt 10, Freigegeben 7");
      QVERIFY(icon->isVisible() && icon->isEnabled());
      QVERIFY(icon->text().isEmpty() && !icon->icon().isNull());
      QCOMPARE(icon->accessibleName(), "Adresse kopieren");
      QCOMPARE(icon->toolTip(), icon->accessibleName());
      QCOMPARE(tree->mapTo(&w, QPoint()), treeTop);
      QCOMPARE(tabs->mapTo(&w, QPoint()), tabTop);
      QCOMPARE(add->mapTo(&w, QPoint()), plusTop);
      QCOMPARE(settings->mapTo(&w, QPoint()), gearTop);
      hoverFolder(list, 0, false);
      QVERIFY(!rename->isVisible());
      capture(&w, "header-ready");
      hoverFolder(list, 1);
      QTRY_VERIFY(rename->isVisible());
      QCOMPARE(list->currentRow(), 0);
      QCOMPARE(target->text(), url);
      capture(&w, "folder-hover");
      QVERIFY(skipped->text().isEmpty());
      checkInactive();
      QVERIFY(!list->item(1)->toolTip().contains('\n'));
      list->setCurrentRow(0);
      QTRY_COMPARE(target->text(), url);
      for (int width : {840, 1300}) {
        w.resize(width, 720);
        QCoreApplication::processEvents();
        QCOMPARE(target->text(), url);
        QCOMPARE(counts->geometry().right(), tree->geometry().right());
        QVERIFY(counts->width() >= counts->sizeHint().width());
        QVERIFY(status->alignment().testFlag(Qt::AlignRight));
        QVERIFY(target->geometry().right() < icon->geometry().left());
        QVERIFY(icon->geometry().bottom() < tabs->geometry().top());
        icon->click();
        QCOMPARE(QApplication::clipboard()->text(), url);
        capture(&w, "header-copied-" + QString::number(width));
      }
      w.resize(1024, 720);
      settings->click();
      auto page = w.findChild<QWidget *>("settingsPage");
      auto panel = page->findChild<QWidget *>("generalPage");
      QVERIFY(panel && panel->isVisible() && general->isChecked());
      QVERIFY(!QApplication::activeModalWidget());
      auto settingsTitle = page->findChild<QLabel *>("settingsTitle");
      auto languageBox = panel->findChild<QComboBox *>("language");
      QVERIFY(languageBox && languageBox->isVisible());
      QCOMPARE(settingsTitle->text(), "Darstellung");
      QCOMPARE(general->accessibleName(), "Darstellung");
      QCOMPARE(languageBox->currentData().toString(), "de");
      languageBox->setCurrentIndex(languageBox->findData("en"));
      QCOMPARE(language::preference(), "en");
      QCOMPARE(settings->accessibleName(), "Settings");
      QCOMPARE(settings->toolTip(), "Settings");
      QCOMPARE(add->toolTip(), "Add folder");
      QCOMPARE(rename->toolTip(), "Rename");
      QCOMPARE(w.findChild<QPushButton *>("deleteVolume")->toolTip(),
               "Remove from ScopeFS");
      QCOMPARE(section->text(), "FOLDERS");
      QTRY_COMPARE(counts->accessibleName(), "Total files 10, Shared 7");
      QCOMPARE(credentials->accessibleName(), "Credentials");
      QCOMPARE(languageBox->accessibleName(), "Language");
      QCOMPARE(languageBox->itemText(0), "System default");
      QCOMPARE(general->accessibleName(), "Appearance");
      QCOMPARE(settingsTitle->text(), "Appearance");
      QCOMPARE(panel->findChild<QRadioButton *>("light")->text(), "Light");
      QCOMPARE(page->findChild<QPushButton *>("settingsBack")->text(), "Back");
      QCOMPARE(panel->findChild<QCheckBox *>("reduceMotion")->text(),
               "Reduce motion");
      QVERIFY(general->accessibleDescription().startsWith("English · "));
      capture(&w, "settings-en");
      settings->click();
      QCOMPARE(status->text(), "Shared on the network");
      QCOMPARE(tabs->tabText(0), "Files");
      QVERIFY(fileInfo(2).contains("Permission"));
      QVERIFY(fileInfo(2).contains("read-only mode"));
      QCOMPARE(icon->accessibleName(), "Copy address");
      QCOMPARE(target->text(), url);
      QCOMPARE(list->currentItem()->checkState(), Qt::Checked);
      icon->click();
      QCOMPARE(QApplication::clipboard()->text(), url);
      capture(&w, "header-en");
      settings->click();
      credentials->click();
      QVERIFY(!QApplication::activeModalWidget());
      QPointer<QWidget> english = w.findChild<QWidget *>("credentialsPage");
      QVERIFY(english && english->isVisible());
      QCOMPARE(settingsTitle->text(), "Credentials");
      QCOMPARE(english->findChild<QLineEdit *>("account")->accessibleName(),
               "Username");
      QCOMPARE(english->findChild<QPushButton *>("copy_address")->text(),
               "Copy");
      QVERIFY(!english->findChild<QPushButton *>("saveCredentials")->isVisible());
      auto password = english->findChild<QLineEdit *>("password");
      QTRY_VERIFY(password->isEnabled() && password->isReadOnly());
      checkPageFits(w);
      english->findChild<QCheckBox *>("showPassword")->click();
      QCOMPARE(password->echoMode(), QLineEdit::Normal);
      general->click();
      QVERIFY(english.isNull() && panel->isVisible());
      QVERIFY(!w.findChild<QLineEdit *>("password"));
      QCOMPARE(languageBox->currentData().toString(), "en");
      languageBox->setCurrentIndex(languageBox->findData("de"));
      QCOMPARE(settingsTitle->text(), "Darstellung");
      QCOMPARE(panel->findChild<QRadioButton *>("light")->text(), "Hell");
      QCOMPARE(language::preference(), "de");
      QCOMPARE(settings->accessibleName(), "Einstellungen");
      QCOMPARE(rename->toolTip(), "Umbenennen");
      QCOMPARE(status->text(), "Im Netzwerk freigegeben");
      QCOMPARE(icon->toolTip(), "Adresse kopieren");
      QCOMPARE(target->text(), url);
      movePointer(settings);
      settings->click();
      chooseTheme(w, "light");
      QTRY_VERIFY(!rename->isVisible());
      hoverFolder(list, 1);
      capture(&w, "folder-hover-light");
      movePointer(rename);
      QTRY_VERIFY(rename->underMouse());
      checkActionTip(rename, "Umbenennen", "Privat");
      checkTooltip(rename, rename->rect().center(), rename->toolTip(), "volume-rename");
      QTRY_VERIFY(!QToolTip::isVisible());
      checkFileTip(2, "rights-light");
      chooseTheme(w, "dark");
    }
    w.findChild<QPushButton *>("settings")->click();
    credentials->click();
    QVERIFY(!QApplication::activeModalWidget());
    auto panel = w.findChild<QWidget *>("credentialsPage");
    QVERIFY(panel && panel->isVisible());
    QCOMPARE(panel->findChild<QLineEdit *>("password")->echoMode(),
             QLineEdit::Password);
    auto address = panel->findChild<QLineEdit *>("address");
    auto copy = panel->findChild<QPushButton *>("copy_address");
    auto scope = panel->findChild<QComboBox *>("credentialScope");
    QVERIFY(address && copy && scope);
    QVERIFY(SharedServer::privateIp(host));
    for (QString name : {"Example", "Volumes", "Example"}) {
      scope->setCurrentIndex(name == "Volumes" ? 0 : scope->findText(name));
      const auto expected = "smb://" + host + "/" + name;
      QTRY_VERIFY_WITH_TIMEOUT(address->isVisible() && copy->isEnabled(),
                               15000);
      QCOMPARE(address->text(), expected);
      copy->click();
      QCOMPARE(QApplication::clipboard()->text(), expected);
      QTRY_VERIFY(address->height() >= address->sizeHint().height());
      QTRY_VERIFY(copy->height() >= copy->sizeHint().height());
      QVERIFY(!panel->findChild<QLineEdit *>("lanAddress"));
      QVERIFY(panel->findChild<QLabel *>("accessMessage")->text().isEmpty());
    }
    capture(&w, "settings-credentials");
    w.findChild<QPushButton *>("settingsBack")->click();
    QVERIFY(!w.findChild<QWidget *>("credentialsPage"));
  }
  void defaults() {
    Client client;
    Tree t(&client);
    QCOMPARE(t.rowCount(), 0);
    QCOMPARE(t.columnCount(), 1);
    QVERIFY(t.selection().isEmpty());
    t.marks["/src"] = {{"checked", true}};
    t.marks["/src/off"] = {{"checked", false}};
    QVERIFY(t.selected("/src/new/a.php"));
    QVERIFY(!t.selected("/src/off"));
    QVERIFY(!t.selected("/src/off/a"));
    QVERIFY(!t.selected("/src-old"));
    t.clearSelection();
    QVERIFY(!t.selected("/src"));
  }
  void settingsSidebar() {
    Window w;
    w.resize(1024, 720);
    w.show();
    auto settings = w.findChild<QPushButton *>("settings");
    auto login = w.findChild<QPushButton *>("connect");
    auto general = w.findChild<QPushButton *>("general");
    auto folders = w.findChild<QListWidget *>("profiles");
    auto language = w.findChild<QComboBox *>("language");
    auto split = w.findChild<QSplitter *>();
    QVERIFY(settings && login && general && split && language);
    QTRY_VERIFY(folders->isVisible());
    auto sizes = split->sizes();
    settings->click();
    QVERIFY(!folders->isVisible() && !w.findChild<QPushButton *>("new")->isVisible());
    QVERIFY(general->isChecked() && login->isVisible());
    QVERIFY(!QApplication::activeModalWidget());
    QCOMPARE(split->sizes(), sizes);
    QVERIFY(general->geometry().bottom() < login->y());
    QCOMPARE(general->x(), login->x());
    QCOMPARE(general->width(), login->width());
    QVERIFY(!general->icon().isNull() && !login->icon().isNull());
    w.activateWindow();
    general->setFocus();
    // The Escape shortcut only applies once the compositor grants focus.
    QTRY_VERIFY(w.isActiveWindow());
    for (int width : {840, 1024, 1440}) {
      w.resize(width, 720);
      QCoreApplication::processEvents();
      checkPageFits(w);
      QCOMPARE(w.focusWidget(), general);
      for (auto *widget : QList<QWidget *>{general, login, language,
               w.findChild<QRadioButton *>("system"),
               w.findChild<QCheckBox *>("reduceMotion")}) {
        QVERIFY(widget->isVisible());
        QVERIFY(w.rect().contains(QRect(widget->mapTo(&w, QPoint()), widget->size())));
      }
      QVERIFY(login->mapTo(&w, login->rect().topRight()).x() <
              language->mapTo(&w, QPoint()).x());
      capture(&w, "settings-" + QString::number(width));
    }
    const auto available = w.screen()->availableGeometry().size();
    if (w.minimumWidth() < available.width() &&
        w.minimumHeight() < available.height()) {
      w.resize(1, 1);
      QTRY_COMPARE(w.size(), w.minimumSize());
      checkPageFits(w);
      split->setSizes({w.width(), 1});
      checkPageFits(w);
      language->setCurrentIndex(language->findData("en"));
      checkPageFits(w);
      language->setCurrentIndex(language->findData("de"));
      checkPageFits(w);
    }
    QTest::keyClick(general, Qt::Key_Space);
    QVERIFY(general->isChecked() && language->isVisible());
    QTest::keyClick(general, Qt::Key_Escape);
    QTRY_VERIFY(folders->isVisible() && !general->isVisible());
    QCOMPARE(w.focusWidget(), settings);
  }
  void design() {
    Window w;
    w.show();
    QCoreApplication::processEvents();
    auto tree = w.findChild<QTreeView *>("tree");
    auto dark = [&] {
      return tree->palette().base().color().lightness() < 128;
    };
    QVERIFY(tree->isHeaderHidden());
    QVERIFY(!w.findChild<QPushButton *>("save"));
    QVERIFY(!w.findChild<QPushButton *>("zoom"));
    QVERIFY(dark());
    auto general = w.findChild<QPushButton *>("general");
    QVERIFY(!general->isVisible());
    auto wordmark = w.findChild<QLabel *>("wordmark");
    auto settings = w.findChild<QPushButton *>("settings");
    QVERIFY(wordmark && settings);
    QCOMPARE(wordmark->accessibleName(), "ScopeFS");
    QCOMPARE(wordmark->fontInfo().family(), "ScopeFS Space Grotesk");
    QCOMPARE(tree->fontInfo().family(), "ScopeFS Manrope");
    QCOMPARE(settings->fontInfo().family(), "ScopeFS Manrope");
    QVERIFY(!settings->icon().isNull());
    auto emblem = w.findChild<QLabel *>("emblem");
    QVERIFY(emblem && emblem->height() == emblem->width());
    QVERIFY(wordmark->font().pointSizeF() > tree->font().pointSizeF());
    for (auto size : {16, 24, 32, 48, 64}) {
      QVERIFY(w.windowIcon().availableSizes().contains(QSize(size, size)));
      QVERIFY(settings->icon().availableSizes().contains(QSize(size, size)));
    }
    QCOMPARE(w.windowIcon().pixmap(QSize(32, 32), 2.).width(), 64);
    const auto settingsRect = settings->geometry();
    auto add = w.findChild<QPushButton *>("new");
    for (auto button : {add, settings}) {
      QVERIFY(!button->icon().isNull() && button->text().isEmpty());
      QCOMPARE(button->width(), button->height());
      QVERIFY(button->width() - button->iconSize().width() >= 14);
      QVERIFY(!button->accessibleName().isEmpty());
      QCOMPARE(button->toolTip(), button->accessibleName());
    }
    QVERIFY(settings->x() < add->x() && settings->y() > add->y());
    const auto addSize = add->sizeHint();
    add->setEnabled(!add->isEnabled());
    QCOMPARE(add->sizeHint(), addSize);
    add->setEnabled(!add->isEnabled());
    settings->setFocus();
    QTest::keyClick(settings, Qt::Key_Space);
    QVERIFY(settings->isChecked() && general->isVisible());
    QCOMPARE(settings->geometry(), settingsRect);
    QCOMPARE(general->accessibleName(), "Darstellung");
    QCOMPARE(general->accessibleDescription(), "Deutsch · Dunkel");
    QTest::mouseClick(general, Qt::LeftButton);
    QVERIFY(!QApplication::activeModalWidget());
    auto d = w.findChild<QWidget *>("generalPage");
    QVERIFY(d && d->isVisible());
    QVERIFY(!d->findChild<QLineEdit *>());
    auto motion = d->findChild<QCheckBox *>("reduceMotion");
    QVERIFY(motion && !motion->isChecked());
    auto choice = d->findChild<QComboBox *>("language");
    QVERIFY(choice && choice->isVisible());
    QCOMPARE(choice->currentData().toString(), "de");
    QCOMPARE(d->findChildren<QRadioButton *>().size(), 3);
    auto light = d->findChild<QRadioButton *>("light");
    auto night = d->findChild<QRadioButton *>("dark");
    auto system = d->findChild<QRadioButton *>("system");
    QVERIFY(light && night && system);
    QVERIFY(night->isChecked());
    // Sample the area beside the caption, outside the mini preview.
    auto darkFrame = [light] {
      auto image = light->grab().toImage();
      return image.pixelColor(qRound(16 * image.devicePixelRatio()),
                              image.height() - qRound(14 * image.devicePixelRatio()))
                 .lightness() < 128;
    };
    QVERIFY(darkFrame());
    // A screen narrower than the page first needs to place its scroll bars.
    QCoreApplication::processEvents();
    auto box = d->geometry();
    capture(&w, "general-dark");
    light->setFocus();
    QTest::keyClick(light, Qt::Key_Space);
    QVERIFY(light->isChecked() && !night->isChecked() && !dark());
    QVERIFY(!darkFrame());
    QCOMPARE(general->accessibleDescription(), "Deutsch · Hell");
    QCOMPARE(settings->geometry(), settingsRect);
    QCOMPARE(add->sizeHint(), addSize);
    QCOMPARE(wordmark->fontInfo().family(), "ScopeFS Space Grotesk");
    QCOMPARE(light->fontInfo().family(), "ScopeFS Manrope");
    capture(&w, "general-light");
    QCOMPARE(d->geometry(), box);
    QTest::mouseClick(system, Qt::LeftButton);
    QVERIFY(system->isChecked() && !light->isChecked());
    auto saved = [] {
      return QSettings("ScopeFS", "Desktop").value("view/theme").toString();
    };
    QCOMPARE(saved(), "system");
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    // Simulate the desktop notification without changing the host's preference.
    auto changeScheme = [](Qt::ColorScheme scheme) {
      return QMetaObject::invokeMethod(
          QGuiApplication::styleHints(), "colorSchemeChanged",
          Qt::DirectConnection, Q_ARG(Qt::ColorScheme, scheme));
    };
    QVERIFY(changeScheme(Qt::ColorScheme::Dark));
    QTRY_VERIFY(dark());
    QTRY_COMPARE(general->accessibleDescription(), "Deutsch · Systemeinstellung · Dunkel");
    QVERIFY(changeScheme(Qt::ColorScheme::Light));
    QTRY_VERIFY(!dark());
    QCOMPARE(general->accessibleDescription(), "Deutsch · Systemeinstellung · Hell");
    QCOMPARE(saved(), "system");
#endif
    capture(&w, "general-system");
    QCOMPARE(d->geometry(), box);
    motion->click();
    QCOMPARE(w.style()->styleHint(QStyle::SH_Widget_Animation_Duration), 0);
    QVERIFY(!settings->style()->styleHint(QStyle::SH_Widget_Animate));
    w.activateWindow();
    motion->setFocus();
    QTRY_VERIFY(motion->hasFocus());
    QTest::keyClick(motion, Qt::Key_Escape);
    QTRY_VERIFY(!general->isVisible() && !settings->isChecked());
    {
      Window next;
      QCOMPARE(next.style()->styleHint(QStyle::SH_Widget_Animation_Duration), 0);
      QVERIFY(next.findChild<QPushButton *>("general")
                  ->accessibleDescription()
                  .startsWith("Deutsch · Systemeinstellung"));
    }
    settings->click();
    QVERIFY(d->isVisible() && general->isChecked());
    QVERIFY(!d->findChild<QPropertyAnimation *>("enter"));
    motion = d->findChild<QCheckBox *>("reduceMotion");
    QVERIFY(motion->isChecked());
    motion->click();
    QVERIFY(d->findChild<QRadioButton *>("system")->isChecked());
    QTest::mouseClick(d->findChild<QRadioButton *>("dark"), Qt::LeftButton);
    QVERIFY(dark());
    QCOMPARE(saved(), "dark");
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    QVERIFY(changeScheme(Qt::ColorScheme::Light));
    QCoreApplication::processEvents();
    QVERIFY(dark());
#endif
    w.findChild<QPushButton *>("settingsBack")->click();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    w.resize(1024, 720);
    QVERIFY(w.rect().contains(
        w.findChild<QPushButton *>("new")->mapTo(&w, QPoint(1, 1))));
  }
  void legacyAppearance() {
    QSettings prefs("ScopeFS", "Desktop");
    prefs.remove("view/theme");
    for (bool dark : {false, true}) {
      prefs.setValue("view/dark", dark);
      Window w;
      QCOMPARE(w.palette().base().color().lightness() < 128, dark);
      QCOMPARE(
          w.findChild<QPushButton *>("general")->accessibleDescription(),
          dark ? "Deutsch · Dunkel" : "Deutsch · Hell");
    }
    prefs.setValue("view/theme", "light");
    Window w;
    QVERIFY(w.palette().base().color().lightness() > 127);
    prefs.setValue("view/theme", "dark");
  }
  void diagnosis() {
    // Hold each doctor response so the intermediate UI is observable.
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const auto oldRuntime = qgetenv("XDG_RUNTIME_DIR");
    auto restore = qScopeGuard([&] {
      if (oldRuntime.isNull())
        qunsetenv("XDG_RUNTIME_DIR");
      else
        qputenv("XDG_RUNTIME_DIR", oldRuntime);
    });
    qputenv("XDG_RUNTIME_DIR", tmp.path().toUtf8());
    QVERIFY(QDir(tmp.path()).mkdir("scopefs"));
    QLocalServer server;
    QVERIFY(server.listen(tmp.filePath("scopefs/control.sock")));
    QPointer<QLocalSocket> doctor;
    auto reply = [](QLocalSocket *s, QJsonValue value) {
      s->write(QJsonDocument(Obj{{"v", 1}, {"id", "qt"}, {"result", value}})
                   .toJson(QJsonDocument::Compact) +
               '\n');
    };
    connect(&server, &QLocalServer::newConnection, &server, [&] {
      auto *s = server.nextPendingConnection();
      connect(s, &QLocalSocket::readyRead, s, [&, s] {
        if (!s->canReadLine())
          return;
        auto msg = QJsonDocument::fromJson(s->readLine()).object();
        if (msg["method"] == "system.doctor")
          doctor = s;
        else
          reply(s, Array{});
      });
    });
    Window w;
    w.show();
    auto banner = w.findChild<QLabel *>("notice");
    auto add = w.findChild<QPushButton *>("new");
    QTRY_VERIFY(doctor);
    QVERIFY(!banner->isVisible());
    QVERIFY(!add->isEnabled());
    reply(doctor, Obj{{"fuse", false}, {"openat2", true}});
    doctor.clear();
    QTRY_VERIFY(banner->text().contains("/dev/fuse"));
    QVERIFY(!add->isEnabled());
    QTRY_VERIFY(doctor);
    reply(doctor, Obj{{"fuse", true}, {"openat2", true}});
    QTRY_VERIFY(add->isEnabled());
    QVERIFY(!banner->isVisible());
    QVERIFY(banner->text().isEmpty());
  }
  // Uses a private test daemon and synthetic profiles. No Samba or FUSE
  // needed for writing credentials before the first activation.
  void inactiveCredentials() {
    if (!qEnvironmentVariableIsSet("SCOPEFS_CREDENTIAL_TEST"))
      QSKIP("Needs isolated credential test daemon");
    Window w;
    w.show();
    auto b = [&](QString key) { return w.findChild<QPushButton *>(key); };
    auto volumes = w.findChild<QListWidget *>("profiles");
    QTRY_COMPARE_WITH_TIMEOUT(volumes->count(), 2, 15000);
    QTRY_VERIFY(b("connect")->isEnabled());
    b("settings")->click();
    b("connect")->click();
    QVERIFY(!QApplication::activeModalWidget());
    auto d = w.findChild<QWidget *>("credentialsPage");
    QVERIFY(d && d->isVisible());
    auto scope = d->findChild<QComboBox *>("credentialScope");
    auto user = d->findChild<QLineEdit *>("account");
    auto password = d->findChild<QLineEdit *>("password");
    auto message = d->findChild<QLabel *>("accessMessage");
    auto save = b("saveCredentials");
    QVERIFY(scope && user && password && save && message);
    QCOMPARE(scope->count(), 3);
    scope->setCurrentIndex(1);
    QTRY_VERIFY(user->isEnabled());
    QVERIFY(save->isVisible() && !save->isEnabled());
    QVERIFY(!user->isReadOnly() && !password->isReadOnly());
    QVERIFY(!d->findChild<QLineEdit *>("address")->isVisible());
    QCOMPARE(password->echoMode(), QLineEdit::Password);
    QVERIFY(!password->text().isEmpty());
    auto enter = [](QLineEdit *field, QString text) {
      QTest::mouseClick(field, Qt::LeftButton);
      field->selectAll();
      QTest::keyClicks(field, text);
    };
    enter(user, "root");
    QVERIFY(save->isEnabled() && !scope->isEnabled());
    QCOMPARE(user->text(), "root");
    save->click();
    QTRY_VERIFY(user->isEnabled());
    QVERIFY2(message->text().contains("reserviert"),
             qPrintable(message->text()));
    enter(user, "test");
    QTest::mouseClick(password, Qt::LeftButton);
    password->selectAll();
    QTest::keyClick(password, Qt::Key_Backspace);
    QVERIFY(password->text().isEmpty());
    save->click();
    QTRY_VERIFY(user->isEnabled());
    QVERIFY2(message->text().contains("Kennwort eingeben"),
             qPrintable(message->text()));
    enter(password, "test");
    QTest::qWait(950);
    QVERIFY(save->isEnabled());
    save->click();
    QTRY_VERIFY(user->isEnabled());
    QVERIFY2(message->text().contains("Gespeichert"),
             qPrintable(message->text()));
    QVERIFY(scope->isEnabled() && !save->isEnabled());
    capture(d, "inactive");
    scope->setCurrentIndex(2);
    QTRY_VERIFY(user->isEnabled());
    QVERIFY(d->findChild<QLabel *>("credentialDescription")
                ->text()
                .contains("gemeinsames Konto"));
    enter(user, "test");
    enter(password, "different");
    save->click();
    QTRY_VERIFY(user->isEnabled());
    QVERIFY2(message->text().contains("dasselbe Kennwort"),
             qPrintable(message->text()));
    QVERIFY(!scope->isEnabled());
    enter(password, "test");
    save->click();
    QTRY_VERIFY(user->isEnabled());
    QVERIFY2(message->text().contains("Gespeichert"),
             qPrintable(message->text()));
    QVERIFY(scope->isEnabled());
    scope->setCurrentIndex(0);
    QTRY_COMPARE(user->text(), "owner");
    enter(user, "test");
    enter(password, "test");
    save->click();
    QTRY_VERIFY(user->isEnabled());
    QVERIFY2(message->text().contains("Alle Projekte"),
             qPrintable(message->text()));
    enter(user, "dev_all");
    enter(password, "ScopeFS-test only!43");
    save->click();
    QTRY_VERIFY(user->isEnabled());
    QVERIFY2(message->text().contains("Gespeichert"),
             qPrintable(message->text()));
    scope->setCurrentIndex(1);
    QTRY_COMPARE(user->text(), "test");
    QVERIFY(password->text() == "test");
    enter(user, "cancelled");
    QVERIFY(b("cancelCredentials")->isVisible());
    b("cancelCredentials")->click();
    QCOMPARE(user->text(), "test");
    b("general")->click();
    QVERIFY(!w.findChild<QWidget *>("credentialsPage"));
    b("connect")->click();
    d = w.findChild<QWidget *>("credentialsPage");
    QVERIFY(d && d->isVisible());
    d->findChild<QComboBox *>("credentialScope")->setCurrentIndex(1);
    QTRY_COMPARE(d->findChild<QLineEdit *>("account")->text(), "test");
    b("settingsBack")->click();
  }
  void workflow() {
    if (!qEnvironmentVariableIsSet("SCOPEFS_TEST_VM"))
      QSKIP("Needs disposable VM and live service");
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    auto project = tmp.filePath("GUI Demo");
    QDir().mkpath(project + "/src");
    for (QString path :
         {"/.env", "/composer.json", "/src/a", "/src/b", "/src/test.log"}) {
      QFile f(project + path);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("probe");
    }
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    {
      Window w;
      w.show();
      auto b = [&](QString key) { return w.findChild<QPushButton *>(key); };
      auto tree = w.findChild<QTreeView *>("tree");
      auto t = qobject_cast<Tree *>(tree->model());
      QTRY_VERIFY_WITH_TIMEOUT(b("new")->isEnabled(), 15000);
      QVERIFY(!w.findChild<QLabel *>("notice")->isVisible());
      QVERIFY(!b("mount"));
      QVERIFY(!b("revoke"));
      // The service can be online before the first project list arrives.
      QTRY_VERIFY_WITH_TIMEOUT(b("addFirst")->isVisible(), 15000);
      QVERIFY(b("settings")->isVisible());
      QVERIFY(!b("network")->isVisible());
      QVERIFY(!b("connect")->isVisible());
      b("settings")->click();
      QVERIFY(!b("network")->isVisible());
      QVERIFY(b("connect")->isVisible() && !b("connect")->isEnabled());
      QVERIFY(!QApplication::activeModalWidget());
      b("settingsBack")->click();
      QVERIFY(b("addFirst")->isVisible());
      QTimer::singleShot(450, &w, [project] {
        auto dialog =
            qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
        if (dialog) {
          dialog->setDirectory(project);
          QTimer::singleShot(300, dialog, SLOT(accept()));
        }
      });
      b("new")->click();
      QTRY_VERIFY(w.findChild<QPlainTextEdit *>("patterns"));
      w.findChild<QPlainTextEdit *>("patterns")->appendPlainText("*.log");
      b("acceptVolume")->click();
      auto root = [&] { return t->index(0, 0); };
      auto src = [&] { return t->index(2, 0, root()); };
      QTRY_COMPARE_WITH_TIMEOUT(t->rowCount(root()), 3, 15000);
      auto volumes = w.findChild<QListWidget *>("profiles");
      QTRY_COMPARE(volumes->count(), 1);
      QCOMPARE(volumes->item(0)->checkState(), Qt::Unchecked);
      QVERIFY(!volumes->item(0)->flags().testFlag(Qt::ItemIsUserCheckable));
      clickSwitch(volumes, 0);
      QCOMPARE(volumes->item(0)->checkState(), Qt::Unchecked);
      QVERIFY(!b("connect")->isVisible());
      QVERIFY(b("permissions")->isVisible());
      QVERIFY(!b("permissions")->isEnabled());
      hoverFolder(volumes, 0);
      QTRY_VERIFY(b("renameVolume")->isVisible());
      QVERIFY(b("deleteVolume")->isVisible());
      QVERIFY(!b("stopLocal")->isVisible());
      auto positions = [&] {
        QList<QRect> result;
        for (auto *widget : QList<QWidget *>{tree, b("permissions"), volumes})
          result.append(QRect(widget->mapTo(&w, QPoint()), widget->size()));
        return result;
      };
      auto split = w.findChild<QSplitter *>();
      split->setSizes({290, w.width() - 291});
      QTest::qWait(100);
      auto unmarked = positions();
      auto left = split->sizes().first();
      chooseTheme(w, "light");
      QTest::qWait(100);
      QCOMPARE(split->sizes().first(), left);
      QCOMPARE(positions(), unmarked);
      chooseTheme(w, "dark");
      QVERIFY(
          !t->setData(t->index(0, 0, root()), Qt::Checked, Qt::CheckStateRole));
      tree->setCurrentIndex(src());
      const auto area = tree->visualRect(src());
      QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier,
                        QPoint(area.right() - 22, area.center().y()));
      QTRY_VERIFY(w.findChild<QPushButton *>("viewPreset"));
      QVERIFY(t->selection().isEmpty());
      QApplication::activePopupWidget()->close();
      QTRY_VERIFY(!w.findChild<QPushButton *>("viewPreset"));
      QTest::keyClick(tree, Qt::Key_Space);
      QCOMPARE(src().data(Qt::CheckStateRole).toInt(), int(Qt::Checked));
      QTest::qWait(100);
      QCOMPARE(positions(), unmarked);
      tree->expand(src());
      QTRY_COMPARE_WITH_TIMEOUT(t->rowCount(src()), 3, 10000);
      auto child = [&](int i) { return t->index(i, 0, src()); };
      QCOMPARE(child(0).data(Qt::CheckStateRole).toInt(), int(Qt::Checked));
      QVERIFY(t->setData(child(1), Qt::Unchecked, Qt::CheckStateRole));
      QCOMPARE(src().data(Qt::CheckStateRole).toInt(),
               int(Qt::PartiallyChecked));
      QVERIFY(t->excluded(child(2)));
      QVERIFY(
          t->setData(t->index(1, 0, root()), Qt::Checked, Qt::CheckStateRole));
      tree->setMaximumHeight(190);
      QTRY_VERIFY(tree->verticalScrollBar()->maximum() > 0);
      tree->verticalScrollBar()->setValue(17);
      auto scroll = tree->verticalScrollBar()->value();
      b("permissions")->click();
      QTRY_VERIFY_WITH_TIMEOUT(
          w.findChild<QCheckBox *>("read") &&
              w.findChild<QCheckBox *>("read")->isEnabled(),
          10000);
      w.findChild<QCheckBox *>("read")->click();
      QTRY_VERIFY_WITH_TIMEOUT(src().isValid() &&
                                   t->summary(src()) == QString("Lesen") &&
                                   switchReady(volumes, 0, Qt::Unchecked),
                               20000);
      if (auto popup = QApplication::activePopupWidget())
        popup->close();
      QTRY_VERIFY(tree->updatesEnabled() && tree->isExpanded(src()));
      QTRY_COMPARE(tree->verticalScrollBar()->value(), scroll);
      hoverFolder(volumes, 0);
      b("edit")->click();
      QTRY_VERIFY(QApplication::activeModalWidget());
      auto dialog = QApplication::activeModalWidget();
      QCOMPARE(tree->verticalScrollBar()->value(), scroll);
      dialog->findChild<QPlainTextEdit *>("patterns")->appendPlainText("src/b");
      // Simulate an overloaded desktop while the dialog closes. The old
      // 600 ms fallback restored the offset against an empty viewport.
      connect(
          t, &Tree::modelReset, &w, [] { QTest::qSleep(750); },
          Qt::SingleShotConnection);
      dialog->findChild<QPushButton *>("acceptVolume")->click();
      QTRY_VERIFY_WITH_TIMEOUT(!QApplication::activeModalWidget() &&
                                   tree->updatesEnabled() && src().isValid() &&
                                   t->rowCount(src()) == 3 &&
                                   t->excluded(child(1)),
                               20000);
      QVERIFY(tree->isExpanded(src()));
      QVERIFY(t->selection().isEmpty());
      QCOMPARE(tree->verticalScrollBar()->value(), scroll);
      QTRY_VERIFY_WITH_TIMEOUT(switchReady(volumes, 0, Qt::Unchecked), 15000);
      QCOMPARE(tree->verticalScrollBar()->value(), scroll);
      tree->setMaximumHeight(QWIDGETSIZE_MAX);
      capture(&w, "edit");
      w.findChild<QTabBar *>("views")->setCurrentIndex(1);
      QTRY_COMPARE_WITH_TIMEOUT(t->rowCount(root()), 2, 8000);
      QTRY_COMPARE(volumes->mapTo(&w, QPoint()), unmarked.at(2).topLeft());
      QVERIFY(switchReady(volumes, 0, Qt::Unchecked));
      clickSwitch(volumes, 0);
      QTRY_VERIFY_WITH_TIMEOUT(switchReady(volumes, 0, Qt::Checked), 30000);
      w.close();
    }
    {
      Window w;
      w.show();
      auto button = w.findChild<QPushButton *>("connect");
      auto volumes = w.findChild<QListWidget *>("profiles");
      QTRY_VERIFY_WITH_TIMEOUT(switchReady(volumes, 0, Qt::Checked), 12000);
      QVERIFY(!w.findChild<QPushButton *>("stopLocal")->isVisible());
      QVERIFY(!button->isVisible());
      QTRY_COMPARE_WITH_TIMEOUT(w.findChild<QLabel *>("name")->text(),
                                "GUI Demo", 12000);
      QProcess cli;
      cli.start("scopefsctl", {"status", "--json"});
      QVERIFY(cli.waitForFinished());
      QString path;
      for (QJsonValue value : QJsonDocument::fromJson(cli.readAll()).array())
        if (value["status"] == "active")
          path = value["path"].toString();
      QVERIFY(!path.isEmpty());
      QCOMPARE(QDir(path).entryList(QDir::AllEntries | QDir::NoDotAndDotDot |
                                    QDir::Hidden),
               QStringList({"composer.json", "src"}));
      QCOMPARE(QDir(path + "/src")
                   .entryList(QDir::AllEntries | QDir::NoDotAndDotDot |
                              QDir::Hidden),
               QStringList({"a"}));
      auto b = [&](QString key) { return w.findChild<QPushButton *>(key); };
      auto tree = w.findChild<QTreeView *>("tree");
      auto t = qobject_cast<Tree *>(tree->model());
      QTRY_VERIFY(t->rowCount(t->index(0, 0)) > 0);
      QVERIFY(!tree->isEnabled());
      for (auto k : {"permissions", "renameVolume", "deleteVolume"})
        QVERIFY(!b(k)->isEnabled());
      QVERIFY(!t->setData(t->index(0, 0), Qt::Checked, Qt::CheckStateRole));
      QVERIFY(volumes->item(0)->flags().testFlag(Qt::ItemIsUserCheckable));
      hoverFolder(volumes, 0, false);
      b("edit")->click();
      QTRY_VERIFY(QApplication::activeModalWidget());
      auto viewer = QApplication::activeModalWidget();
      QVERIFY(viewer->findChild<QPlainTextEdit *>("patterns")->isReadOnly());
      QVERIFY(!viewer->findChild<QPushButton *>("acceptVolume")->isEnabled());
      viewer->close();
      QTRY_VERIFY(!QApplication::activeModalWidget());
      w.findChild<QTabBar *>("views")->setCurrentIndex(1);
      QTRY_VERIFY(tree->isEnabled());
      w.findChild<QTabBar *>("views")->setCurrentIndex(0);
      QVERIFY(!tree->isEnabled());
      w.findChild<QTabBar *>("views")->setCurrentIndex(2);
      auto counts = w.findChild<QCheckBox *>("countAccess");
      QTRY_VERIFY(counts->isEnabled());
      QVERIFY(!counts->isChecked());
      counts->click();
      QTRY_VERIFY(counts->isEnabled() && counts->isChecked());
      counts->click();
      QTRY_VERIFY(counts->isEnabled() && !counts->isChecked());
      w.findChild<QTabBar *>("views")->setCurrentIndex(0);
      if (QProcess::execute("podman", {"image", "exists",
                                       "localhost/scopefs-samba:1"}) == 0) {
        b("settings")->click();
        QVERIFY(!tree->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(button->isVisible() && button->isEnabled(),
                                 30000);
        QCOMPARE(button->accessibleName(), "Zugangsdaten");
        for (int attempt = 0; attempt < 3; ++attempt) {
          button->click();
          QVERIFY(!QApplication::activeModalWidget());
          auto share = w.findChild<QWidget *>("credentialsPage");
          QVERIFY(share && share->isVisible());
          QVERIFY(!share->findChild<QPushButton *>("revoke"));
          b("general")->click();
          QVERIFY(!w.findChild<QWidget *>("credentialsPage"));
        }
        QVERIFY(!volumes->isVisible());
        b("settingsBack")->click();
        QVERIFY(volumes->isVisible());
        QTRY_VERIFY(!b("settings")->isChecked());
        QVERIFY(!button->isVisible());
      }
      QVERIFY(switchReady(volumes, 0, Qt::Checked));
      clickSwitch(volumes, 0);
      QTRY_VERIFY_WITH_TIMEOUT(switchReady(volumes, 0, Qt::Unchecked), 45000);
      QTRY_VERIFY(tree->isEnabled());
      hoverFolder(volumes, 0);
      b("edit")->click();
      QTRY_VERIFY(QApplication::activeModalWidget());
      auto ignore = QApplication::activeModalWidget();
      QVERIFY(ignore->property("sheet").toBool());
      QTRY_VERIFY(!ignore->findChild<QPropertyAnimation *>("enter"));
      auto center = w.mapToGlobal(w.rect().center());
      const auto area = w.screen()->availableGeometry();
      QRect expected(QPoint(), ignore->size());
      expected.moveCenter(center);
      if (expected.right() > area.right())
        expected.moveRight(area.right());
      if (expected.bottom() > area.bottom())
        expected.moveBottom(area.bottom());
      if (expected.left() < area.left())
        expected.moveLeft(area.left());
      if (expected.top() < area.top())
        expected.moveTop(area.top());
      QVERIFY2(
          (ignore->geometry().center() - expected.center()).manhattanLength() <=
              2,
          qPrintable(QString("Dialog %1,%2 expected %3,%4")
                         .arg(ignore->x())
                         .arg(ignore->y())
                         .arg(expected.x())
                         .arg(expected.y())));
      QVERIFY(ignore->findChild<QPlainTextEdit *>("patterns"));
      QVERIFY(!ignore->findChild<QLineEdit *>("volumeName"));
      QVERIFY(!ignore->findChild<QPushButton *>("deleteVolume"));
      ignore->close();
      QTRY_VERIFY(!QApplication::activeModalWidget());
      QTRY_VERIFY(!w.findChild<QWidget *>("scrim"));
      hoverFolder(volumes, 0);
      QTimer::singleShot(0, &w, [] {
        auto d =
            qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
        if (d) {
          d->setTextValue("Umbenannt");
          d->accept();
        }
      });
      QTest::mouseClick(b("renameVolume"), Qt::LeftButton);
      QTRY_COMPARE_WITH_TIMEOUT(w.findChild<QLabel *>("name")->text(),
                                "Umbenannt", 15000);
      QTRY_VERIFY_WITH_TIMEOUT(switchReady(volumes, 0, Qt::Unchecked), 10000);
      volumes->setFocus();
      QTest::keyClick(volumes, Qt::Key_Space);
      QTRY_VERIFY2_WITH_TIMEOUT(
          switchReady(volumes, 0, Qt::Checked),
          qPrintable(w.findChild<QLabel *>("notice")->text()), 15000);
      auto confirm = [&w](QDialogButtonBox::ButtonRole role) {
        QTimer::singleShot(0, &w, [role] {
          auto d =
              QApplication::activeModalWidget()->findChild<QDialogButtonBox *>();
          if (d)
            for (auto action : d->buttons())
              if (d->buttonRole(action) == role) {
                action->click();
                return;
              }
        });
      };
      QVERIFY(!b("deleteVolume")->isEnabled());
      QTest::keyClick(volumes, Qt::Key_Space);
      QTRY_VERIFY_WITH_TIMEOUT(switchReady(volumes, 0, Qt::Unchecked), 45000);
      // A CLI mount has no SMB switch to turn off. Keep its own stop action.
      QCOMPARE(QProcess::execute("scopefsctl", {"mount", "Umbenannt"}), 0);
      QTRY_VERIFY_WITH_TIMEOUT(b("stopLocal")->isVisible(), 15000);
      QVERIFY(b("copyPath")->isVisible());
      QVERIFY(!b("stopAll")->isVisible());
      QVERIFY(!volumes->item(0)->flags().testFlag(Qt::ItemIsUserCheckable));
      QCOMPARE(volumes->item(0)->checkState(), Qt::Unchecked);
      b("stopLocal")->click();
      QTRY_VERIFY_WITH_TIMEOUT(switchReady(volumes, 0, Qt::Unchecked), 15000);
      QVERIFY(!b("stopLocal")->isVisible());
      hoverFolder(volumes, 0);
      confirm(QDialogButtonBox::RejectRole);
      QTest::mouseClick(b("deleteVolume"), Qt::LeftButton);
      QVERIFY(switchReady(volumes, 0, Qt::Unchecked));
      hoverFolder(volumes, 0);
      confirm(QDialogButtonBox::DestructiveRole);
      QTest::mouseClick(b("deleteVolume"), Qt::LeftButton);
      QTRY_COMPARE_WITH_TIMEOUT(w.findChild<QListWidget *>("profiles")->count(),
                                0, 30000);
      QVERIFY(QFile::exists(project + "/composer.json"));
    }
  }
  void switching() {
    if (!qEnvironmentVariableIsSet("SCOPEFS_TEST_VM"))
      QSKIP("Needs disposable VM and live service");
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QDir().mkpath(tmp.filePath("a"));
    QDir().mkpath(tmp.filePath("b"));
    for (int i = 0; i < 10000; i++) {
      QFile f(tmp.filePath("a/" + QString::number(i)));
      QVERIFY(f.open(QIODevice::WriteOnly));
    }
    for (QString name : {"a", "b"}) {
      QFile f(tmp.filePath("profile"));
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write(QJsonDocument(Obj{{"schema", 1},
                                {"name", name},
                                {"source", tmp.filePath(name)}})
                  .toJson());
      f.close();
      QCOMPARE(
          QProcess::execute("scopefsctl", {"profile", "import", f.fileName()}),
          0);
    }
    QElapsedTimer elapsed;
    elapsed.start();
    Window w;
    w.show();
    auto profiles = w.findChild<QListWidget *>("profiles");
    auto tree = w.findChild<QTreeView *>("tree");
    auto model = tree->model();
    QTRY_COMPARE_WITH_TIMEOUT(profiles->count(), 2, 12000);
    QTRY_VERIFY_WITH_TIMEOUT(model->rowCount(model->index(0, 0)) >= 200, 12000);
    qInfo() << "G02: first 200 of 10000 entries in" << elapsed.elapsed()
            << "ms";
    auto root = model->index(0, 0);
    if (model->canFetchMore(root))
      model->fetchMore(root);
    profiles->setCurrentRow(1);
    QTRY_COMPARE_WITH_TIMEOUT(w.findChild<QLabel *>("name")->text(), "b", 8000);
    QTest::qWait(500);
    QCOMPARE(model->rowCount(model->index(0, 0)), 0);
    QCOMPARE(QProcess::execute("systemctl", {"--user", "stop", "scopefsd"}), 0);
    QTRY_VERIFY_WITH_TIMEOUT(w.findChild<QPushButton *>("service")->isVisible(),
                             6000);
    w.findChild<QPushButton *>("service")->click();
    QTRY_VERIFY_WITH_TIMEOUT(
        !w.findChild<QPushButton *>("service")->isVisible(), 10000);
    for (QString name : {"a", "b"})
      QCOMPARE(QProcess::execute("scopefsctl", {"profile", "delete", name}), 0);
  }
  void multiple() {
    if (!qEnvironmentVariableIsSet("SCOPEFS_TEST_VM"))
      QSKIP("Needs disposable VM and live service");
    QTemporaryDir tmp;
    Client client;
    bool complete = false;
    Obj error;
    QJsonValue result;
    auto request = [&](QString method, Obj params) {
      complete = false;
      client.call(method, params, [&](QJsonValue v, Obj e) {
        result = v;
        error = e;
        complete = true;
      });
      QTRY_VERIFY_WITH_TIMEOUT(complete, 30000);
      QVERIFY2(error.isEmpty(), qPrintable(error["message"].toString()));
    };
    QStringList ids;
    for (QString name : {"Alpha", "Beta", "Gamma"}) {
      auto source = tmp.filePath(name);
      QVERIFY(QDir().mkpath(source));
      QFile f(source + "/test.txt");
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("probe");
      f.close();
      Obj rule{{"path", "/test.txt"},
               {"scope", "self"},
               {"visible", "allow"},
               {"read", "allow"}};
      Obj root{{"path", "/"},
               {"scope", "self"},
               {"visible", "allow"},
               {"read", "allow"}};
      Obj profile{{"schema", 1},
                  {"name", name},
                  {"source", source},
                  {"mode", "read_only"},
                  {"rules", Array{root, rule}}};
      request("profile.save", {{"profile", profile}, {"with_access", true}});
      QVERIFY(result["configured"].toBool());
      ids << result["id"].toString();
    }
    Window w;
    w.enableTray();
    w.show();
    auto b = [&](QString key) { return w.findChild<QPushButton *>(key); };
    auto volumes = w.findChild<QListWidget *>("profiles");
    QTRY_COMPARE_WITH_TIMEOUT(volumes->count(), 3, 15000);
    auto tray = w.findChild<QSystemTrayIcon *>("shareTray");
    QVERIFY(tray && tray->contextMenu());
    auto menu = tray->contextMenu();
    QCOMPARE(menu->actions().first()->text(), "Keine aktive Freigabe");
    if (QSystemTrayIcon::isSystemTrayAvailable()) {
      QTRY_VERIFY(switchReady(volumes, 0, Qt::Unchecked));
      QVERIFY(!w.close());
      QVERIFY(!w.isVisible());
      w.Show();
      QVERIFY(w.isVisible());
    }
    QTRY_VERIFY(switchReady(volumes, 0, Qt::Unchecked));
    hoverFolder(volumes, 0);
    auto chooseLAN = [&] {
      QTimer::singleShot(0, &w, [] {
        auto d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!d)
          return;
        auto choices = d->findChild<QComboBox *>("networkChoice");
        auto idx = choices->findText("192.168.77.1", Qt::MatchContains);
        if (idx < 1) {
          d->reject();
          return;
        }
        choices->setCurrentIndex(idx);
        d->accept();
      });
      b("network")->click();
    };
    volumes->setCurrentRow(1);
    QTRY_VERIFY(switchReady(volumes, 1, Qt::Unchecked));
    capture(&w, "selection");
    for (int row : {0, 2}) {
      QVERIFY(switchReady(volumes, row, Qt::Unchecked));
      clickSwitch(volumes, row);
      QTRY_VERIFY_WITH_TIMEOUT(switchReady(volumes, row, Qt::Checked), 45000);
    }
    QTRY_VERIFY_WITH_TIMEOUT(
        b("stopAll")->isVisible() && b("stopAll")->isEnabled(), 45000);
    QVERIFY(switchReady(volumes, 0, Qt::Checked));
    QVERIFY(switchReady(volumes, 1, Qt::Unchecked));
    QVERIFY(switchReady(volumes, 2, Qt::Checked));
    QVERIFY(!QFileInfo::exists(qEnvironmentVariable("XDG_RUNTIME_DIR") +
                               "/scopefs/lan.json"));
    QTRY_COMPARE(w.findChild<QLabel *>("name")->text(), "Beta");
    QVERIFY(!w.findChild<QLabel *>("smbAddress")->isVisible());
    QVERIFY(!b("copyPath")->isVisible() && !b("network")->isVisible());
    if (qEnvironmentVariableIsSet("SCOPEFS_TEST_LAN")) {
      volumes->setCurrentRow(0);
      QTRY_VERIFY(b("network")->isVisible() && b("network")->isEnabled());
      chooseLAN();
      QTRY_VERIFY(b("network")->isEnabled());
      QTRY_VERIFY_WITH_TIMEOUT(
          w.findChild<QLabel *>("smbAddress")->text().contains("Im Netzwerk"),
          90000);
      volumes->setCurrentRow(1);
      QTRY_COMPARE(w.findChild<QLabel *>("name")->text(), "Beta");
      QVERIFY(!w.findChild<QLabel *>("smbAddress")->isVisible());
      QVERIFY(!b("copyPath")->isVisible() && !b("network")->isVisible());
    }
    request("session.list", {});
    QCOMPARE(result.toArray().size(), 2);
    for (QJsonValue row : result.toArray()) {
      QVERIFY(row["profile_id"] != ids[1]);
      QCOMPARE(row["status"].toString(), "active");
    }
    // Beta is omitted. Only Beta can still be edited.
    QVERIFY(!b("connect")->isVisible());
    b("settings")->click();
    QVERIFY(b("connect")->isVisible() && b("connect")->isEnabled());
    QVERIFY(!b("network")->isVisible());
    QVERIFY(!b("stopLocal")->isVisible());
    QVERIFY(!b("deleteVolume")->isVisible());
    QVERIFY(b("connect")->accessibleDescription().contains("2 Freigaben"));
    QTest::mouseClick(b("connect"), Qt::LeftButton);
    QVERIFY(!QApplication::activeModalWidget());
    auto local = w.findChild<QWidget *>("credentialsPage");
    QVERIFY(local && local->isVisible());
    auto scope = local->findChild<QComboBox *>("credentialScope");
    auto address = local->findChild<QLineEdit *>("address");
    auto account = local->findChild<QLineEdit *>("account");
    auto password = local->findChild<QLineEdit *>("password");
    auto reveal = local->findChild<QCheckBox *>("showPassword");
    QVERIFY(scope && address && account && password && reveal);
    QCOMPARE(scope->count(), 4);
    QCOMPARE(scope->currentText(), "Beta");
    QCOMPARE(scope->itemText(1), "Alpha");
    QCOMPARE(scope->itemText(3), "Gamma");
    QTRY_VERIFY(account->isEnabled() && !account->isReadOnly());
    QVERIFY(b("saveCredentials")->isVisible());
    scope->setCurrentIndex(0);
    QVERIFY(!b("saveCredentials")->isVisible());
    QVERIFY(account->isReadOnly() && password->isReadOnly());
    QVERIFY(!local->findChild<QTabBar *>("credentialTarget"));
    QTRY_VERIFY_WITH_TIMEOUT(!address->text().isEmpty(), 180000);
    const auto origin = QString("smb://") + QUrl(address->text()).host();
    if (qEnvironmentVariableIsSet("SCOPEFS_TEST_LAN"))
      QCOMPARE(origin, "smb://192.168.77.1");
    else if (!QFileInfo::exists("/etc/scopefs/mac-demo"))
      QCOMPARE(origin, "smb://127.0.0.1");
    QCOMPARE(address->text(), origin + "/Volumes");
    QCOMPARE(account->text(), "owner");
    QVERIFY(!password->text().isEmpty());
    QCOMPARE(password->echoMode(), QLineEdit::Password);
    auto personal = password->text();
    reveal->click();
    QCOMPARE(password->echoMode(), QLineEdit::Normal);
    scope->setCurrentIndex(1);
    QCOMPARE(password->echoMode(), QLineEdit::Password);
    QVERIFY(password->text().isEmpty());
    // Change the selection while the previous credentials are in flight.
    scope->setCurrentIndex(3);
    request("share.credentials", {{"profile_id", ids[2]}});
    QVERIFY(result["port"].isNull());
    const auto gammaUser =
        "vol" + QString::number(result["account_number"].toInt());
    const auto gammaUrl = origin + "/Gamma";
    QTRY_COMPARE_WITH_TIMEOUT(address->text(), gammaUrl, 15000);
    QCOMPARE(account->text(), gammaUser);
    QVERIFY(password->text() == result["password"].toString());
    QVERIFY(password->text() != personal);
    reveal->click();
    scope->setCurrentIndex(0);
    QCOMPARE(password->echoMode(), QLineEdit::Password);
    QTRY_VERIFY(password->text() == personal);
    b("settingsBack")->click();
    QVERIFY(!w.findChild<QWidget *>("credentialsPage"));
    volumes->setCurrentRow(0);
    QTRY_VERIFY(!b("settings")->isChecked());
    QTRY_VERIFY(b("connect")->isEnabled());
    hoverFolder(volumes, 0, false);
    QTRY_VERIFY(b("copyPath")->isVisible() && b("copyPath")->isEnabled());
    b("copyPath")->click();
    QCOMPARE(QApplication::clipboard()->text(), origin + "/Alpha");
    if (qEnvironmentVariableIsSet("SCOPEFS_TEST_LAN")) {
      capture(&w, "active");
      b("settings")->click();
      capture(&w, "settings");
      const auto originalSize = w.size();
      w.resize(1024, 720);
      chooseTheme(w, "light");
      capture(&w, "settings-compact");
      QVERIFY(b("general")->isChecked() && b("connect")->isVisible());
      chooseTheme(w, "dark");
      w.resize(originalSize);
      b("connect")->click();
      QVERIFY(!QApplication::activeModalWidget());
      auto share = w.findChild<QWidget *>("credentialsPage");
      QVERIFY(share && share->isVisible());
      scope = share->findChild<QComboBox *>("credentialScope");
      QVERIFY(!share->findChild<QLineEdit *>("lanAddress"));
      address = share->findChild<QLineEdit *>("address");
      account = share->findChild<QLineEdit *>("account");
      password = share->findChild<QLineEdit *>("password");
      QVERIFY(scope && address && account && password);
      QCOMPARE(scope->currentText(), "Alpha");
      QTRY_VERIFY_WITH_TIMEOUT(
          address->isVisible() && !password->text().isEmpty(), 60000);
      QVERIFY(account->text().startsWith("vol"));
      QCOMPARE(address->text(), origin + "/Alpha");
      QVERIFY(share->findChild<QLabel *>("accessMessage")->text().isEmpty());
      QVERIFY(password->text() != personal);
      capture(share, "project");
      scope->setCurrentIndex(0);
      QTRY_COMPARE(address->text(), origin + "/Volumes");
      QCOMPARE(account->text(), "owner");
      QTRY_VERIFY(password->text() == personal);
      QCOMPARE(password->echoMode(), QLineEdit::Password);
      capture(share, "overview");
      scope->setCurrentIndex(3);
      QTRY_COMPARE_WITH_TIMEOUT(address->text(), gammaUrl, 15000);
      QVERIFY(password->text() == result["password"].toString());
      QCOMPARE(account->text(), gammaUser);
      b("settingsBack")->click();
      QVERIFY(!w.findChild<QWidget *>("credentialsPage"));
    }
    // Keep Alpha and Gamma live while enabling the omitted Beta.
    QVERIFY(volumes->item(0)->flags().testFlag(Qt::ItemIsUserCheckable));
    QVERIFY(volumes->item(1)->flags().testFlag(Qt::ItemIsUserCheckable));
    request("session.list", {});
    QMap<QString, QString> originals;
    for (QJsonValue row : result.toArray())
      originals.insert(row["profile_id"].toString(),
                       row["session_id"].toString());
    QCOMPARE(originals.size(), 2);
    volumes->setCurrentRow(1);
    QTRY_VERIFY(switchReady(volumes, 1, Qt::Unchecked));
    if (qEnvironmentVariableIsSet("SCOPEFS_TEST_LAN"))
      QTimer::singleShot(0, &w, [] {
        if (auto d =
                QApplication::activeModalWidget()->findChild<QDialogButtonBox *>())
          d->button(QDialogButtonBox::Yes)->click();
      });
    clickSwitch(volumes, 1);
    QTRY_VERIFY_WITH_TIMEOUT(switchReady(volumes, 1, Qt::Checked), 45000);
    request("session.list", {});
    QCOMPARE(result.toArray().size(), 3);
    for (QJsonValue row : result.toArray()) {
      auto key = row["profile_id"].toString();
      if (originals.contains(key))
        QCOMPARE(row["session_id"].toString(), originals.value(key));
      QCOMPARE(row["status"].toString(), "active");
    }
    QTRY_VERIFY_WITH_TIMEOUT(
        b("connect")->accessibleDescription().contains("3 Freigaben"), 60000);
    QVERIFY(switchReady(volumes, 1, Qt::Checked));
    QTRY_VERIFY_WITH_TIMEOUT(tray->toolTip().contains("3 Freigaben aktiv"),
                             60000);
    const auto published = tray->icon().pixmap(QSize(48, 48), 1.).toImage();
    QCOMPARE(menu->actions().at(1)->text(), "Alpha");
    QCOMPARE(menu->actions().at(2)->text(), "Beta");
    QCOMPARE(menu->actions().at(3)->text(), "Gamma");
    auto stopBeta =
        menu->actions().at(2)->menu()->findChild<QAction *>("stopShare");
    QVERIFY(stopBeta && stopBeta->isEnabled());
    stopBeta->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(tray->toolTip().contains("2 Freigaben aktiv"),
                             90000);
    request("session.list", {});
    QCOMPARE(result.toArray().size(), 2);
    for (QJsonValue row : result.toArray()) {
      auto key = row["profile_id"].toString();
      QCOMPARE(row["session_id"].toString(), originals.value(key));
    }
    if (qEnvironmentVariableIsSet("SCOPEFS_TEST_LAN")) {
      QFile lan(qEnvironmentVariable("XDG_RUNTIME_DIR") + "/scopefs/lan.json");
      QVERIFY(lan.open(QFile::ReadOnly));
      const auto remaining = QJsonDocument::fromJson(lan.readAll()).object();
      QCOMPARE(remaining["sessions"].toObject().size(), 2);
      QVERIFY(!remaining["sessions"].toObject().contains(ids[1]));
      QCOMPARE(remaining["address"], "192.168.77.1");
    }
    w.activateWindow();
    // The test X server may run without a window manager.
    if (!QApplication::activeWindow())
      QApplication::setActiveWindow(&w);
    QTRY_VERIFY(w.isActiveWindow());
    QTest::keyClick(&w, Qt::Key_D, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_COMPARE_WITH_TIMEOUT(menu->actions().first()->text(),
                              "Keine aktive Freigabe", 60000);
    const auto idle = tray->icon().pixmap(QSize(48, 48), 1.).toImage();
    QCOMPARE(idle.size(), published.size());
    QVERIFY(idle != published);
    for (int y = 0; y < idle.height(); ++y)
      for (int x = 0; x < idle.width(); ++x)
        QCOMPARE(qAlpha(idle.pixel(x, y)), qAlpha(published.pixel(x, y)));
    QVERIFY(!menu->findChild<QAction *>("stopShares"));
    QTRY_VERIFY_WITH_TIMEOUT(switchReady(volumes, 1, Qt::Unchecked), 60000);
    request("session.list", {});
    QCOMPARE(result.toArray().size(), 0);
    const auto lanFile =
        qEnvironmentVariable("XDG_RUNTIME_DIR") + "/scopefs/lan.json";
    QVERIFY(!QFileInfo::exists(lanFile));
    QCOMPARE(volumes->item(0)->checkState(), Qt::Unchecked);
    QCOMPARE(volumes->item(1)->checkState(), Qt::Unchecked);
    if (!qEnvironmentVariableIsSet("SCOPEFS_TEST_LAN")) {
      // Switch again as soon as the UI accepts input, before waiting for SMB.
      const QStringList names{"Alpha", "Beta", "Gamma"};
      for (int i = 0; i < names.size(); ++i) {
        QTRY_VERIFY(switchReady(volumes, i, Qt::Unchecked));
        clickSwitch(volumes, i);
        QTRY_VERIFY_WITH_TIMEOUT(switchReady(volumes, i, Qt::Checked), 45000);
      }
      for (int i = 0; i < names.size(); ++i) {
        volumes->setCurrentRow(i);
        QTRY_VERIFY_WITH_TIMEOUT(b("copyPath")->isVisible() &&
                                     b("copyPath")->isEnabled(),
                                 180000);
        b("copyPath")->click();
        QCOMPARE(QApplication::clipboard()->text(), origin + "/" + names[i]);
      }
      b("stopAll")->click();
      QTRY_VERIFY_WITH_TIMEOUT(switchReady(volumes, 0, Qt::Unchecked), 60000);
      request("session.list", {});
      QCOMPARE(result.toArray().size(), 0);
    }
    // A missing second folder must leave the first switch on.
    QVERIFY(QDir(tmp.path()).rename("Gamma", "Offline"));
    clickSwitch(volumes, 0);
    QTRY_VERIFY_WITH_TIMEOUT(switchReady(volumes, 0, Qt::Checked), 45000);
    clickSwitch(volumes, 2);
    QTRY_VERIFY_WITH_TIMEOUT(w.findChild<QLabel *>("notice")->isVisible(),
                             45000);
    QTRY_VERIFY_WITH_TIMEOUT(switchReady(volumes, 2, Qt::Unchecked), 60000);
    QVERIFY(switchReady(volumes, 0, Qt::Checked));
    request("session.list", {});
    QCOMPARE(result.toArray().size(), 1);
    QCOMPARE(result.toArray().at(0)["profile_id"].toString(), ids[0]);
    clickSwitch(volumes, 0);
    QTRY_VERIFY_WITH_TIMEOUT(switchReady(volumes, 0, Qt::Unchecked), 60000);
    request("session.list", {});
    QCOMPARE(result.toArray().size(), 0);
    QVERIFY(!QFileInfo::exists(lanFile));
    for (auto key : ids)
      request("profile.delete",
              {{"profile_id", key}, {"expected_revision", 1}});
  }
};
QTEST_MAIN(DesktopTest)
#include "tests.moc"
