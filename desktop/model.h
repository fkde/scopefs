#pragma once
#include <QLocalSocket>
#include <QtWidgets>
#include <functional>
#include <memory>
#include <vector>
using Obj = QJsonObject;
using Array = QJsonArray;
using Done = std::function<void(QJsonValue, Obj)>;
class Client : public QObject {
  Q_OBJECT
public:
  using QObject::QObject;
  void call(QString method, Obj params, Done done);
};
struct Item {
  Item *up = nullptr;
  int row = 0;
  QString path;
  bool dir = false, busy = false;
  int offset = 0;
  Array rights;
  std::vector<std::unique_ptr<Item>> children;
};
class Tree : public QAbstractItemModel {
  Q_OBJECT
  Client *client;
  std::unique_ptr<Item> root;
  quint64 generation = 0;
  int requests = 0;

public:
  Obj draft;
  bool preview = false, locked = true;
  // Sparse selection boundaries. Descendants inherit even before loading.
  QMap<QString, Obj> marks;
  bool selected(const QString &path) const;
  bool excluded(const QModelIndex &i) const;
  void clearSelection();
  Array selection() const;
  Qt::ItemFlags flags(const QModelIndex &) const override;
  bool setData(const QModelIndex &, const QVariant &, int) override;
  explicit Tree(Client *c, QObject *parent = nullptr)
      : QAbstractItemModel(parent), client(c) {}
  void reset(Obj p, bool agent);
  bool loading() const { return requests != 0; }
  Item *item(const QModelIndex &i) const {
    return static_cast<Item *>(i.internalPointer());
  }
  QModelIndex index(int, int, const QModelIndex & = {}) const override;
  QModelIndex parent(const QModelIndex &) const override;
  int rowCount(const QModelIndex & = {}) const override;
  int columnCount(const QModelIndex & = {}) const override { return 1; }
  QVariant data(const QModelIndex &, int) const override;
  bool hasChildren(const QModelIndex &) const override;
  bool canFetchMore(const QModelIndex &) const override;
  void fetchMore(const QModelIndex &) override;
  QString explain(const QModelIndex &, Qt::TextFormat = Qt::PlainText) const;
  QString summary(const QModelIndex &) const;
signals:
  void marked();
  void page(QModelIndex index, int skipped);
  void problem(QString message);
};
class RightsDelegate : public QStyledItemDelegate {
  Q_OBJECT
public:
  using QStyledItemDelegate::QStyledItemDelegate;
  QSize sizeHint(const QStyleOptionViewItem &,
                 const QModelIndex &) const override;
  void paint(QPainter *, const QStyleOptionViewItem &,
             const QModelIndex &) const override;
  bool editorEvent(QEvent *, QAbstractItemModel *, const QStyleOptionViewItem &,
                   const QModelIndex &) override;
signals:
  void choose(QModelIndex, QPoint);
};
