//===- AppPaths.cpp - Portable Agent paths --------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Resolve local data and application paths using Qt's platform facilities.
//===----------------------------------------------------------------------===//

#include "AppPaths.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QStringList>
#include <QUrl>

namespace neverd::agent {
QString localPath(const QString &pathOrUrl) {
  const QUrl url(pathOrUrl);
  return QDir::cleanPath(url.isLocalFile() ? url.toLocalFile() : pathOrUrl);
}

bool isRemotePath(const QString &path) {
  const QString text = path.trimmed();
  // Both separators: Windows reads "\\host", "//host", "\\/host" and
  // "/\\host" alike.
  const auto separator = [&text](int index) {
    return text.size() > index && (text[index] == QLatin1Char('/') ||
                                   text[index] == QLatin1Char('\\'));
  };
  if (separator(0) && separator(1))
    return true;
  const QUrl url(text);
  return url.scheme().compare(QLatin1String("file"), Qt::CaseInsensitive) ==
             0 &&
         !url.host().isEmpty() &&
         url.host().compare(QLatin1String("localhost"), Qt::CaseInsensitive) !=
             0;
}

bool isContainedRelativePath(const QString &relative) {
  QString path = relative.trimmed();
  path.replace(QLatin1Char('\\'), QLatin1Char('/'));
  if (path.isEmpty() || isRemotePath(relative) ||
      path.startsWith(QLatin1Char('/')) || QDir::isAbsolutePath(path) ||
      (path.size() >= 2 && path[1] == QLatin1Char(':')))
    return false;
  for (const auto &step : path.split(QLatin1Char('/')))
    if (step == QLatin1String(".."))
      return false;
  return true;
}

bool isAgentStatePath(const QString &relative) {
  QString path = relative.trimmed();
  path.replace(QLatin1Char('\\'), QLatin1Char('/'));
  for (const auto &step : path.split(QLatin1Char('/'), Qt::SkipEmptyParts))
    if (step != QLatin1String("."))
      return step.compare(QLatin1String(".nd-agent"), Qt::CaseInsensitive) == 0;
  return false;
}

QString agentHome(const QString &overridePath) {
  const auto configured = overridePath.isEmpty()
                              ? qEnvironmentVariable("NEVERD_AGENT_HOME")
                              : overridePath;
  return QFileInfo(configured.isEmpty()
                       ? QDir(QDir::homePath()).filePath(".nd_agent")
                       : localPath(configured))
      .absoluteFilePath();
}

namespace {
QString executableName(const QString &name) {
#ifdef Q_OS_WIN
  return name + ".exe";
#else
  return name;
#endif
}
QString executableFile(const QString &path) {
  const QFileInfo info(path);
  return info.isFile() && info.isExecutable() ? info.absoluteFilePath()
                                              : QString{};
}
QString configuredExecutable(const QString &location, const QString &name) {
  const QString path = localPath(location);
  if (QFileInfo(path).isDir())
    return executableFile(
        QDir(ndProgramDirectory(path))
            .filePath(path.endsWith(".app", Qt::CaseInsensitive)
                          ? name
                          : executableName(name)));
  return executableFile(path);
}
QStringList installationDirectories() {
  const QString app = QCoreApplication::applicationDirPath();
  QStringList directories{app};
#ifdef Q_OS_MACOS
  QDir siblings(app);
  if (app.endsWith(QStringLiteral(".app/Contents/MacOS"))) {
    siblings = QDir(QDir::cleanPath(siblings.filePath("../../..")));
    directories.append(siblings.absolutePath());
    directories.append(siblings.filePath("bin"));
  }
  // Build trees place bundles beside the CLI. Prefix installs place them
  // one level above bin. A portable workbench can also carry its own CLI.
  QStringList roots{siblings.absolutePath()};
  if (siblings.dirName() == QStringLiteral("bin"))
    roots.append(QDir::cleanPath(siblings.filePath("..")));
  for (const auto &root : roots) {
    for (const auto *entry :
         {"neverd-qt.app/Contents/MacOS", "neverd-agent-qt.app/Contents/MacOS",
          "NeverD.app/Contents/MacOS"})
      directories.append(QDir(root).filePath(QLatin1String(entry)));
  }
#endif
  return directories;
}
QString findProgram(const QString &name, QStringList directories) {
  directories.append(installationDirectories());
  directories.removeDuplicates();
  for (const auto &directory : directories) {
    const auto path =
        executableFile(QDir(directory).filePath(executableName(name)));
    if (!path.isEmpty())
      return path;
  }
  return QStandardPaths::findExecutable(executableName(name));
}
} // namespace

QString ndProgramDirectory(const QString &location) {
  const QString path = localPath(location);
  if (path.endsWith(".app", Qt::CaseInsensitive))
    return QDir(path).absoluteFilePath("Contents/MacOS");
  const QFileInfo info(path);
  return info.isDir() ? info.absoluteFilePath() : info.absolutePath();
}

QString findDesktopExecutable(const QString &configuredPath) {
  if (configuredPath.isEmpty())
    return findProgram("neverd-qt", {});

  const QFileInfo saved(localPath(configuredPath));
  if (const auto selected = configuredExecutable(saved.filePath(), "neverd-qt");
      !selected.isEmpty())
    return selected;
  // An explicitly selected older installation can still be used.
  if (saved.isDir())
    return configuredExecutable(saved.filePath(), "neverd-gui");
#ifdef Q_OS_MACOS
  const QString oldEntry = QStringLiteral("/Contents/MacOS/neverd-gui");
  const QString path = saved.filePath();
  const QFileInfo bundle(path.endsWith(oldEntry) ? path.chopped(oldEntry.size())
                                                 : path);
  if (bundle.fileName() == QStringLiteral("neverd-gui.app"))
    return configuredExecutable(bundle.dir().filePath("neverd-qt.app"),
                                "neverd-qt");
#endif
  // A stored path follows the rename only within the selected installation.
  if (saved.fileName() == executableName("neverd-gui"))
    return executableFile(saved.dir().filePath(executableName("neverd-qt")));
  return {};
}

QString findAgentQtExecutable() { return findProgram("neverd-agent-qt", {}); }

QString findAgentCliExecutable() { return findProgram("neverd-agent", {}); }

namespace {
QStringList workbenchDirectories(const QString &configuredPath) {
  const QString executable = findDesktopExecutable(configuredPath);
  const QString &path = executable.isEmpty() ? configuredPath : executable;
  return path.isEmpty() ? QStringList{} : QStringList{ndProgramDirectory(path)};
}
} // namespace

QString findMcpExecutable(const QString &guiPath, const QString &mcpPath) {
  if (!mcpPath.isEmpty())
    return configuredExecutable(mcpPath, "neverd-mcp");
  return findProgram("neverd-mcp", workbenchDirectories(guiPath));
}

QString findWorkerExecutable(const QString &guiPath, const QString &mcpPath) {
  const auto mcp = findMcpExecutable(guiPath, mcpPath);
  // A selected MCP installation owns the matching write worker as well.
  if (!mcp.isEmpty())
    return executableFile(QDir(ndProgramDirectory(mcp))
                              .filePath(executableName("neverd-worker")));
  if (!mcpPath.isEmpty())
    return {};
  return findProgram("neverd-worker", workbenchDirectories(guiPath));
}
} // namespace neverd::agent
