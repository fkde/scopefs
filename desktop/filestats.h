#pragma once
#include "model.h"

// Independent of the lazy tree model: a collapsed folder still counts.
class FileStats final : public QLabel {
  Q_OBJECT
  struct Page {
    QString path;
    int offset = 0;
    bool listed = true;
  };
  QString project;
  int revision = 0;
  Obj draft;
  bool shared = false;
  QTimer delay;
  std::unique_ptr<Client> scan;
  QList<Page> pages;
  qint64 total = 0, visible = 0;
  bool partial = false, unavailable = false;
  void nextPage();
  void resizeEvent(QResizeEvent *event) override;

public:
  FileStats();
  void setProject(const QString &key, int rev, const Obj &profile, bool active);
  void recount();
  void display();
};
