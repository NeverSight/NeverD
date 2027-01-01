//===- PathDirectory.cpp - Files for the in-window picker -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "PathDirectory.h"

#include "platform/AppPaths.h"

#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QLocale>
#include <QStandardPaths>
#include <QtConcurrentRun>
#include <algorithm>

namespace neverd::harness {
namespace {

enum Role { Name = Qt::UserRole + 1, Size, Folder };

QStringList globs(const QString &pattern) {
  const auto open = pattern.lastIndexOf('(');
  const auto close = pattern.lastIndexOf(')');
  if (open < 0 || close <= open)
    return {};
  return pattern.mid(open + 1, close - open - 1).split(' ', Qt::SkipEmptyParts);
}

} // namespace

int PathDirectory::rowCount(const QModelIndex &parent) const {
  return parent.isValid() ? 0 : Visible.size();
}

QVariant PathDirectory::data(const QModelIndex &index, int role) const {
  if (!index.isValid() || index.row() < 0 || index.row() >= Visible.size())
    return {};
  const auto &entry = Entries[Visible[index.row()]];
  switch (role) {
  case Name:
    return entry.Name;
  case Size:
    if (entry.Folder)
      return QString{};
    return entry.Bytes < 1024 ? QString::number(entry.Bytes) + " B"
                              : QLocale().formattedDataSize(entry.Bytes);
  case Folder:
    return entry.Folder;
  default:
    return {};
  }
}

QHash<int, QByteArray> PathDirectory::roleNames() const {
  return {{Name, "entryName"}, {Size, "entrySize"}, {Folder, "isFolder"}};
}

QString PathDirectory::location() const {
  return QDir::toNativeSeparators(Location);
}

QVariantList PathDirectory::ancestors() const {
  // Keep native roots intact. A path component is a label, not a URL;
  // never decode names, resolve symlinks or enumerate a parent to show it.
  QVariantList trail;
  auto path = Location;
  while (!path.isEmpty()) {
    const QFileInfo info(path);
    auto parent = info.absolutePath();
#ifdef Q_OS_WIN
    if (path.startsWith("//") && path.count('/') <= 3)
      parent = path; // UNC share
#endif
    const auto native = QDir::toNativeSeparators(path);
    trail.prepend(
        QVariantMap{{"path", native},
                    {"title", path == parent ? native : info.fileName()}});
    if (path == parent)
      break;
    path = parent;
  }
  return trail;
}

bool PathDirectory::loading() const { return Loading; }

QVariantList PathDirectory::places() const {
  QVariantList result;
  QStringList seen;
  const auto add = [&](const QString &path, const QString &name,
                       const QString &glyph) {
    if (path.isEmpty() || seen.contains(path) || !QFileInfo(path).isDir())
      return;
    seen.append(path);
    result.append(QVariantMap{{"path", QDir::toNativeSeparators(path)},
                              {"title", name},
                              {"glyph", glyph}});
  };
  add(QStandardPaths::writableLocation(QStandardPaths::HomeLocation),
      tr("Home"), "home");
  add(QStandardPaths::writableLocation(QStandardPaths::DesktopLocation),
      tr("Desktop"), "desktop");
  add(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation),
      tr("Documents"), "documents");
  add(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation),
      tr("Downloads"), "downloads");
  for (const auto &drive : QDir::drives())
    add(drive.filePath(), QDir::toNativeSeparators(drive.filePath()), "volume");
#ifdef Q_OS_MACOS
  add("/Volumes", "Volumes", "volume");
#endif
  return result;
}

QString PathDirectory::initial(const QUrl &url) const {
  return url.isLocalFile() ? url.toLocalFile() : QDir::homePath();
}

bool PathDirectory::canDropFiles(const QList<QUrl> &urls) const {
  // Check the entire offer before importing any file. In particular, do not
  // stat a network path or resolve a relative URL against the current folder.
  for (const auto &url : urls) {
    if (!url.isLocalFile() || !url.authority().isEmpty() || url.hasQuery() ||
        url.hasFragment())
      return false;
    const auto path = url.toLocalFile();
    if (path.contains(QChar::Null) || isRemotePath(path) ||
        !QDir::isAbsolutePath(path))
      return false;
    const QFileInfo file(path);
    if (!file.isNativePath() || !file.isFile() || !file.isReadable())
      return false;
  }
  return !urls.isEmpty();
}

QString PathDirectory::resolve(const QString &path) const {
  QString local = QDir::fromNativeSeparators(path);
  if (local == "~" || local.startsWith("~/"))
    local = QDir::homePath() + local.mid(1);
  return QDir::cleanPath(QDir(Location).absoluteFilePath(local));
}

bool PathDirectory::enter(const QString &path, bool foldersOnly, bool hidden) {
  const auto dir = resolve(path);
  const QFileInfo info(dir);
  if (!info.isDir() || !info.isReadable())
    return false;
  Location = info.absoluteFilePath();
  emit locationChanged();
  Loading = true;
  emit loadingChanged();
  reset({});
  // A slow previous folder may finish after the user has moved on, closed
  // the dialog or opened it again. The worker never holds any UI objects.
  const auto request = ++Request;
  auto *watcher = new QFutureWatcher<QList<Entry>>(this);
  connect(watcher, &QFutureWatcherBase::finished, this,
          [this, watcher, request] {
            watcher->deleteLater();
            if (request != Request)
              return;
            reset(watcher->result());
            Loading = false;
            emit loadingChanged();
          });
  watcher->setFuture(QtConcurrent::run([dir, foldersOnly, hidden] {
    QDir::Filters flags = QDir::NoDotAndDotDot | QDir::Dirs;
    if (!foldersOnly)
      flags |= QDir::Files;
    if (hidden)
      flags |= QDir::Hidden;
    const auto files = QDir(dir).entryInfoList(
        flags, QDir::DirsFirst | QDir::Name | QDir::IgnoreCase);
    QList<Entry> entries;
    entries.reserve(files.size());
    for (const auto &file : files) {
      if (!hidden && file.fileName().startsWith('.'))
        continue;
      const bool folder = file.isDir();
      entries.append(Entry{file.fileName(), folder ? 0 : file.size(), folder});
    }
    return entries;
  }));
  return true;
}

void PathDirectory::order(bool size, bool descending) {
  BySize = size;
  Descending = descending;
  reset(Entries);
}

void PathDirectory::filter(const QString &query, const QString &pattern) {
  Query = query;
  Pattern = pattern;
  reset(Entries);
}

void PathDirectory::reset(QList<Entry> entries) {
  const auto extensions = globs(Pattern);
  beginResetModel();
  Entries = std::move(entries);
  Visible.clear();
  for (int i = 0; i < Entries.size(); ++i) {
    const auto &entry = Entries[i];
    if (entry.Name.contains(Query, Qt::CaseInsensitive) &&
        (entry.Folder || extensions.isEmpty() ||
         QDir::match(extensions, entry.Name)))
      Visible.append(i);
  }
  // The listing is already ordered by name, folders first. Keep this
  // base order intact when filtering or reversing a sort with equal sizes.
  if (BySize || Descending) {
    std::stable_sort(Visible.begin(), Visible.end(), [&](int a, int b) {
      const auto &left = Entries[a];
      const auto &right = Entries[b];
      if (left.Folder != right.Folder)
        return left.Folder;
      if (!BySize)
        return a > b;
      return Descending ? left.Bytes > right.Bytes : left.Bytes < right.Bytes;
    });
  }
  endResetModel();
}

QString PathDirectory::nameAt(int row) const {
  return data(index(row, 0), Name).toString();
}

bool PathDirectory::folderAt(int row) const {
  return data(index(row, 0), Folder).toBool();
}

bool PathDirectory::createFolder(const QString &name) {
  if (name.isEmpty() || name == "." || name == ".." ||
      QFileInfo(name).fileName() != name || QDir::isAbsolutePath(name))
    return false;
  return QDir(Location).mkdir(name);
}

QVariantMap PathDirectory::inspect(const QString &path, const QString &suffix,
                                   const QString &pattern) const {
  if (path.isEmpty() || path.contains(QChar::Null))
    return {};
  QFileInfo info(resolve(path));
  if (!info.isDir()) {
    if (!suffix.isEmpty() && info.suffix().isEmpty() &&
        !info.fileName().endsWith('.'))
      info.setFile(info.filePath() + "." + suffix);
    const auto extensions = globs(pattern);
    if ((!extensions.isEmpty() && !QDir::match(extensions, info.fileName())) ||
        !info.dir().exists() || (info.exists() && !info.isFile()) ||
        (!info.exists() && info.isSymLink()))
      return {};
  }
  return {{"url", QUrl::fromLocalFile(info.absoluteFilePath())},
          {"path", QDir::toNativeSeparators(info.absoluteFilePath())},
          {"parentPath", QDir::toNativeSeparators(info.absolutePath())},
          {"name", info.fileName()},
          {"folder", info.isDir()},
          {"exists", info.exists()}};
}

} // namespace neverd::harness
