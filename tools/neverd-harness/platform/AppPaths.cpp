//===- AppPaths.cpp - Portable Harness paths ------------------------------===//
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
#ifdef Q_OS_MACOS
#include <QSettings>
#endif
#include <QStandardPaths>
#include <QStringList>
#include <QUrl>

namespace neverd::harness {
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

bool isHarnessStatePath(const QString &relative) {
  QString path = relative.trimmed();
  path.replace(QLatin1Char('\\'), QLatin1Char('/'));
  for (const auto &step : path.split(QLatin1Char('/'), Qt::SkipEmptyParts))
    if (step != QLatin1String("."))
      return step.compare(QLatin1String(".nd-harness"), Qt::CaseInsensitive) ==
                 0 ||
             step.compare(QLatin1String(".nd-agent"), Qt::CaseInsensitive) == 0;
  return false;
}

QString projectFileLink(const QString &directory, const QString &link) {
  if (directory.isEmpty() || link.isEmpty() || isRemotePath(link))
    return {};
  const QUrl url(link);
  QString path;
  if (url.isLocalFile())
    path = url.toLocalFile();
  else if (url.isRelative())
    path = url.path(QUrl::FullyDecoded);
#ifdef Q_OS_WIN
  else if (link.size() > 2 && link[1] == ':' && link[0].isLetter())
    path = link.left(2) + url.path(QUrl::FullyDecoded);
#endif
  // File URLs use '/', but Markdown may also contain a Windows drive path.
  path = QDir::fromNativeSeparators(path);
  if (path.isEmpty() || path.contains(QChar::Null) || isRemotePath(path))
    return {};
  // Keep both the lexical path and the final symlink target in the project.
  const auto root = QFileInfo(directory).canonicalFilePath();
  if (root.isEmpty())
    return {};
  const auto local = [](const QDir &project, const QString &name) {
    const auto relative = project.relativeFilePath(name);
    return isContainedRelativePath(relative) && !isHarnessStatePath(relative);
  };
  // A project opened through a symlink can have two legitimate spellings.
  const QDir project(directory);
  const QDir canonical(root);
  const auto absolute = QDir::cleanPath(project.absoluteFilePath(path));
  if (!local(project, absolute) && !local(canonical, absolute))
    return {};
  const auto target = QFileInfo(absolute).canonicalFilePath();
  if (target.isEmpty() || !local(canonical, target) ||
      !QFileInfo(target).isFile())
    return {};
  return target;
}

QString harnessHome(const QString &overridePath) {
  QString configured = overridePath;
  if (configured.isEmpty())
    configured = qEnvironmentVariable("NEVERD_HARNESS_HOME");
  if (configured.isEmpty())
    configured = qEnvironmentVariable("NEVERD_AGENT_HOME");
  if (!configured.isEmpty())
    return QFileInfo(localPath(configured)).absoluteFilePath();
  const QDir home(QDir::homePath());
  const auto current = home.filePath(".nd_harness");
  const auto legacy = home.filePath(".nd_agent");
  // Continue using an existing store in place, including its credentials.
  return !QFileInfo::exists(current) && QFileInfo(legacy).isDir() ? legacy
                                                                  : current;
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
QString programInDirectory(const QString &directory, const QString &command) {
  const QDir dir(directory);
#ifdef Q_OS_MACOS
  if (directory.endsWith(QStringLiteral(".app/Contents/MacOS")) &&
      (command == "neverd-gui" || command == "neverd-harness-gui")) {
    // Only the bundle declares a product-named GUI entry. In a flat bin
    // directory a case-insensitive lookup for "NeverD" would launch the CLI.
    const QString product = command == "neverd-gui"
                                ? QStringLiteral("NeverD")
                                : QStringLiteral("NeverD Harness");
    const QString candidate = executableFile(dir.filePath(product));
    if (!candidate.isEmpty()) {
      const QSettings info(QDir::cleanPath(dir.filePath("../Info.plist")),
                           QSettings::NativeFormat);
      if (info.value("CFBundleExecutable").toString() == product)
        return candidate;
    }
  }
#endif
  return executableFile(dir.filePath(executableName(command)));
}
QString configuredExecutable(const QString &location, const QString &name) {
  const QString path = localPath(location);
  if (!QFileInfo(path).isDir())
    return executableFile(path);
  const QString directory = ndProgramDirectory(path);
#ifdef Q_OS_WIN
  if (path.endsWith(".app", Qt::CaseInsensitive))
    return executableFile(QDir(directory).filePath(name));
#endif
  return programInDirectory(directory, name);
}
QStringList installationDirectories(const QString &app) {
  QStringList directories{app};
#ifdef Q_OS_MACOS
  QDir peers(app);
  if (app.endsWith(QStringLiteral(".app/Contents/MacOS")))
    peers.setPath(QDir::cleanPath(peers.filePath("../../..")));
  directories.append(peers.absolutePath());

  // Current builds keep the Qt bundles beside the CLI. Prior builds used
  // Applications[/config]. Installed product bundles live at the prefix root.
  const auto layoutDirectory = [](const QDir &dir) {
    return dir.dirName() == "bin" || dir.dirName() == "Applications";
  };
  QDir group(peers);
  const QDir parent(QDir::cleanPath(peers.filePath("..")));
  QString config;
  if (!layoutDirectory(peers) && layoutDirectory(parent)) {
    config = "/" + peers.dirName();
    group = parent;
  }
  const QDir prefix(layoutDirectory(group)
                        ? QDir::cleanPath(group.filePath(".."))
                        : group.absolutePath());
  directories.append(prefix.filePath("bin" + config));
  for (const QString &root :
       {peers.absolutePath(), prefix.filePath("bin" + config),
        prefix.absolutePath(), prefix.filePath("Applications" + config)}) {
    for (const auto *entry :
         {"neverd-gui.app/Contents/MacOS",
          "neverd-harness-gui.app/Contents/MacOS", "NeverD.app/Contents/MacOS",
          "NeverD Harness.app/Contents/MacOS"})
      directories.append(QDir(root).filePath(QLatin1String(entry)));
  }
#endif
  directories.removeDuplicates();
  return directories;
}
QString installedProgram(const QString &name, const QStringList &directories) {
  for (const auto &directory : directories) {
    if (const auto path = programInDirectory(directory, name); !path.isEmpty())
      return path;
  }
  return {};
}
QString findProgram(const QString &name, QStringList directories) {
  directories.append(
      installationDirectories(QCoreApplication::applicationDirPath()));
  const QString path = installedProgram(name, directories);
  return path.isEmpty() ? QStandardPaths::findExecutable(executableName(name))
                        : path;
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
    return findProgram("neverd-gui", {});

  const QFileInfo saved(localPath(configuredPath));
  if (const auto selected =
          configuredExecutable(saved.filePath(), "neverd-gui");
      !selected.isEmpty())
    return selected;
  // Honor explicitly selected older installations.
  if (saved.isDir()) {
    const auto legacy = configuredExecutable(saved.filePath(), "neverd-qt");
#ifdef Q_OS_MACOS
    // An upgrade can leave an empty development bundle next to its
    // replacement. Never redirect an arbitrary user-selected bundle.
    if (saved.fileName() == QStringLiteral("neverd-qt.app") && legacy.isEmpty())
      return installedProgram("neverd-gui",
                              installationDirectories(saved.absolutePath()));
    if (!saved.fileName().endsWith(".app", Qt::CaseInsensitive)) {
      const auto dirs = installationDirectories(saved.absoluteFilePath());
      if (const auto current = installedProgram("neverd-gui", dirs);
          !current.isEmpty())
        return current;
      if (legacy.isEmpty())
        return executableFile(
            QDir(saved.absoluteFilePath())
                .filePath("neverd-qt.app/Contents/MacOS/neverd-qt"));
    }
#endif
    return legacy;
  }
#ifdef Q_OS_MACOS
  const QString path = saved.filePath();
  // The previous build layout stored the product bundle in
  // Applications[/config].
  const QString productEntry = QStringLiteral("/Contents/MacOS/NeverD");
  const QFileInfo productBundle(
      path.endsWith(productEntry) ? path.chopped(productEntry.size()) : path);
  if (productBundle.fileName() == QStringLiteral("NeverD.app")) {
    const QDir group = productBundle.dir();
    if (group.dirName() == QStringLiteral("Applications") ||
        QFileInfo(group.absolutePath()).dir().dirName() ==
            QStringLiteral("Applications"))
      return installedProgram("neverd-gui",
                              installationDirectories(group.absolutePath()));
  }
  for (const auto *oldName : {"neverd-qt", "neverd-gui"}) {
    const QString oldEntry =
        QStringLiteral("/Contents/MacOS/") + QLatin1String(oldName);
    const QFileInfo bundle(
        path.endsWith(oldEntry) ? path.chopped(oldEntry.size()) : path);
    if (bundle.fileName() == QLatin1String(oldName) + ".app" ||
        saved.fileName() == oldName)
      return installedProgram("neverd-gui",
                              installationDirectories(bundle.absolutePath()));
  }
#endif
  // A stored path follows the rename only within the selected installation.
  if (saved.fileName() == executableName("neverd-qt"))
    return executableFile(saved.dir().filePath(executableName("neverd-gui")));
  return {};
}

QString findHarnessGuiExecutable() {
  return findProgram("neverd-harness-gui", {});
}

QString findHarnessCliExecutable() { return findProgram("neverd-harness", {}); }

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
  // A selected MCP installation owns the matching write worker as well.
  if (!mcpPath.isEmpty()) {
    const auto mcp = findMcpExecutable(guiPath, mcpPath);
    if (mcp.isEmpty())
      return {};
    return executableFile(QDir(ndProgramDirectory(mcp))
                              .filePath(executableName("neverd-worker")));
  }
  return findProgram("neverd-worker", workbenchDirectories(guiPath));
}
} // namespace neverd::harness
