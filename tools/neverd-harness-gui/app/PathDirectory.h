//===- PathDirectory.h - Files for the in-window picker --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Local directory listings and local-file URL conversion for PathDialog.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_APP_PATHDIRECTORY_H
#define NEVERD_TOOLS_HARNESS_APP_PATHDIRECTORY_H

#include <QAbstractListModel>
#include <QList>
#include <QUrl>
#include <QVariantList>

namespace neverd::harness {

class PathDirectory : public QAbstractListModel {
  Q_OBJECT
  Q_PROPERTY(QString location READ location NOTIFY locationChanged)
  Q_PROPERTY(QVariantList ancestors READ ancestors NOTIFY locationChanged)
  Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)

public:
  using QAbstractListModel::QAbstractListModel;
  int rowCount(const QModelIndex &parent = {}) const override;
  QVariant data(const QModelIndex &index, int role) const override;
  QHash<int, QByteArray> roleNames() const override;

  QString location() const;
  QVariantList ancestors() const;
  bool loading() const;
  Q_INVOKABLE QVariantList places() const;
  Q_INVOKABLE QString initial(const QUrl &url) const;
  Q_INVOKABLE bool canDropFiles(const QList<QUrl> &urls) const;
  Q_INVOKABLE bool enter(const QString &path, bool foldersOnly, bool hidden);
  Q_INVOKABLE void order(bool size, bool descending);
  Q_INVOKABLE void filter(const QString &query, const QString &pattern);
  Q_INVOKABLE QString nameAt(int row) const;
  Q_INVOKABLE bool folderAt(int row) const;
  Q_INVOKABLE bool createFolder(const QString &name);
  Q_INVOKABLE QVariantMap inspect(const QString &path, const QString &suffix,
                                  const QString &pattern) const;

signals:
  void locationChanged();
  void loadingChanged();

private:
  struct Entry {
    QString Name;
    qint64 Bytes;
    bool Folder;
  };
  QString resolve(const QString &path) const;
  void reset(QList<Entry> entries);
  QString Location;
  QString Query;
  QString Pattern;
  QList<Entry> Entries;
  QList<int> Visible;
  quint64 Request = 0;
  bool Loading = false;
  bool BySize = false;
  bool Descending = false;
};

} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_APP_PATHDIRECTORY_H
