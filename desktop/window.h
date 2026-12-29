#pragma once
#include "sharedserver.h"
class Access;
class VolumeDelegate;
class FileStats;
class WindowFrame;
class Window : public QMainWindow {
  Q_OBJECT
  Q_CLASSINFO("D-Bus Interface", "org.scopefs.Desktop")
  QSystemTrayIcon *tray = nullptr;
  QMenu *trayMenu = nullptr;
  Obj trayState;
  void updateTray(const Array &live);
  void stopVolumes(const Array &targets);
  void stopShare(const QString &key, const QString &sid);
  void chooseNetwork();
  void startShare(const QString &key);
  void submitShareChange(QString method, Obj params);
  Obj report;
  QTimer *poll = nullptr;
  QPushButton *networkButton, *stopAll, *addFirst;
  QLabel *address, *shareTarget;
  QTimer *copyFeedback;
  Client client;
  Tree model{&client};
  QSplitter *split;
  QStackedWidget *sections;
  QHBoxLayout *folderHeader, *railFooter;
  QComboBox *viewMode;
  QPushButton *configure;
  bool minimal() const { return viewMode->currentData() == "minimal"; }
  static constexpr QSize minimalSize{400, 400};
  WindowFrame *frame;
  struct ViewGeometry {
    QRect bounds;
    bool maximized = false;
    int railWidth = 246;
  } fullGeometry, minimalGeometry, settingsGeometry;
  ViewGeometry *currentView = &fullGeometry;
  QVariantAnimation coverFade{this};
  QTimer nativeResize;
  QSize viewSize() const;
  bool restored = false;
  QPointer<QWidget> fadingPage;
  void finishPageReveal();
  void reveal(QWidget *page);
  void resizeView();
  void updatePageMinimum();
  void updateLayout();
  QLabel *title, *emblem, *name, *source, *notice, *skippedNotice;
  QTimer skippedTimeout;
  FileStats *fileStats;
  QPushButton *settings, *general, *credentials, *copyPath;
  QWidget *settingsPage(QStackedWidget *navigation, QStackedWidget *details);
  QPointer<Access> accountEditor;
  bool canLeaveCredentials();
  QPushButton *add, *stopLocal,
      *cleanup, *service, *permissions, *clearMarks, *more;
  QString colorMode;
  bool systemDark = false;
  void loadAppearance();
  void applyAppearance();
  QWidget *generalSettings();
  void updateGeneralSummary();
  void paletteFor(bool);
  QIcon glyph(QString) const;
  void typography();
  void sizeSettingsButton();
  QTreeView *tree;
  QListWidget *profiles;
  VolumeDelegate *rows;
  QLineEdit *search;
  QTabBar *tabs;
  QStackedWidget *pages;
  QTableWidget *audit;
  QPointer<QFrame> popup;
  Obj draft;
  QString id, state, focusPath;
  int rev = 0;
  quint64 epoch = 0, sessionVersion = 0;
  bool recovered = false;
  bool online = false, connecting = true, loading = false;
  bool selecting = false, pending = false;
  QString mountProblem, actionProblem;
  QSet<QString> expanded;
  QMap<QString, Obj> volumes;
  bool listing = false, batch = false, initialList = true;
  Obj sessionFor(const QString &key) const;
  Array activeVolumes() const;
  void finishBatch();
  QHash<QString, int> restorePages;
  int savedScroll = -1;
  Array defaults, sessions;
  void action(QString method, Obj params, std::function<void(QJsonValue)> done,
              bool exclusive = false);
  void error(Obj);
  void refresh(bool reload = false);
  void sessionPage(bool reload, Array previous);
  void list(int offset = 0);
  void select(QString, std::function<void()> done = {});
  void load(Obj, bool keepTree = false);
  void render();
  void rebuild(bool keepPosition = false);
  void restorePosition();
  bool ask(QWidget *parent, QString title, QString text,
           QDialogButtonBox::StandardButton action = QDialogButtonBox::Yes);
  void slide(QWidget *widget, QPoint end, int offset);
  void prepareDialog(QDialog *dialog);
  bool eventFilter(QObject *watched, QEvent *event) override;
  void rights(QPoint, QModelIndex row = {});
  void editVolume(QString folder = {});
  enum class FolderAction { Ignorefile, Rename, Remove };
  bool canManage(const QString &status, FolderAction action) const;
  void manage(QListWidgetItem *item, FolderAction action);
  void renameSelected();
  void removeSelected();
  SharedServer serverStatus;
  QString networkProblem() const;
  Obj checkServer(const Array &live);
  QWidget *credentialSettings();
  void persist(Obj profile, bool create = false, bool confirmed = false,
               std::function<void()> done = {},
               std::function<void(Obj)> failure = {});
  void log(int offset = 0);
  void history();
  bool preview() const { return tabs->currentIndex() == 1; }

public:
  explicit Window();
  void enableTray();
signals:
  void languageChanged();
  void statusUpdated();
public slots:
  Q_SCRIPTABLE void Show();

protected:
  void closeEvent(QCloseEvent *) override;
};
