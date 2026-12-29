#include "window.h"
#include "language.h"
#include "dialog.h"
#include "windowframe.h"
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <unistd.h>

#ifdef SCOPEFS_SETUP_SAMBA
static bool prepareShares() {
  for (;;) {
    QProcess setup;
    QEventLoop wait;
    QDialog status;
    status.setWindowTitle("ScopeFS");
    auto layout = new QVBoxLayout(&status);
    layout->setContentsMargins(20, 8, 20, 20);
    layout->addWidget(new QLabel(QObject::tr("Lokale Freigaben werden vorbereitet …")));
    auto progress = new QProgressBar;
    progress->setRange(0, 0);
    layout->addWidget(progress);
    status.setMinimumWidth(360);
    new WindowFrame(&status);
    // Let setup finish safely even if the user dismisses the startup window.
    bool dismissed = false;
    QObject::connect(&status, &QDialog::rejected, &wait, [&] { dismissed = true; });
    QObject::connect(&setup, &QProcess::finished, &wait, &QEventLoop::quit);
    QObject::connect(&setup, &QProcess::errorOccurred, &wait, &QEventLoop::quit);
    QTimer show;
    show.setSingleShot(true);
    QObject::connect(&show, &QTimer::timeout, &status, &QWidget::show);
    show.start(650);
    setup.start("/usr/lib/scopefs/setup");
    if (setup.state() != QProcess::NotRunning)
      wait.exec();
    show.stop();
    status.hide();
    if (dismissed)
      return false;
    if (setup.error() == QProcess::UnknownError &&
        setup.exitStatus() == QProcess::NormalExit && setup.exitCode() == 0)
      return true;
    const auto detail = language::message(QString::fromUtf8(setup.readAllStandardError()).trimmed());
    dialog::Prompt error(nullptr, "ScopeFS",
                         QObject::tr("Die Freigaben konnten nicht eingerichtet werden.") +
                             "\n\n" + detail, QDialogButtonBox::Retry);
    new WindowFrame(&error);
    if (error.exec() != QDialog::Accepted)
      return false;
  }
}
#endif

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  app.setApplicationName("ScopeFS");
  app.setApplicationDisplayName("ScopeFS");
  app.setDesktopFileName("scopefs");
  language::apply(language::preference());
  if (geteuid() == 0) {
    qWarning().noquote() << QObject::tr("ScopeFS nur als normaler Benutzer starten.");
    return 1;
  }
  // Launching the desktop entry again restores the window hidden in the tray.
  auto bus = QDBusConnection::sessionBus();
  const QString service = "org.scopefs.Desktop";
  const bool primary = bus.isConnected() && bus.registerService(service);
  if (!primary && bus.isConnected() &&
      bus.interface()->isServiceRegistered(service).value()) {
    bus.call(QDBusMessage::createMethodCall(service, "/Desktop", service, "Show"),
             QDBus::NoBlock);
    return 0;
  }
#ifdef SCOPEFS_SETUP_SAMBA
  app.setQuitOnLastWindowClosed(false);
  if (!prepareShares())
    return 1;
  app.setQuitOnLastWindowClosed(true);
#endif
  Window window;
  if (primary)
    bus.registerObject("/Desktop", &window, QDBusConnection::ExportScriptableSlots);
  window.enableTray();
  if (app.arguments().contains("--maximized"))
    window.showMaximized();
  else
    window.show();
  return app.exec();
}
