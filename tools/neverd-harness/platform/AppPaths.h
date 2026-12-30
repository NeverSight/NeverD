//===- AppPaths.h - Portable Harness paths ----------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// User storage and desktop executable discovery without shell commands.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_PLATFORM_APPPATHS_H
#define NEVERD_TOOLS_HARNESS_PLATFORM_APPPATHS_H

#include <QString>

namespace neverd::harness {
QString harnessHome(const QString &overridePath);
QString findDesktopExecutable(const QString &configuredPath);
QString findHarnessGuiExecutable();
QString findHarnessCliExecutable();
QString ndProgramDirectory(const QString &location);
QString findMcpExecutable(const QString &guiPath, const QString &mcpPath);
QString findWorkerExecutable(const QString &guiPath, const QString &mcpPath);
QString localPath(const QString &pathOrUrl);
/// Whether \p path names a file on another machine: a UNC or device path
/// ("\\host\share", "//host/share", "\\?\UNC\...") or a file URL with a
/// host. Windows authenticates to that machine as soon as such a path is
/// resolved, so a path a model supplied is checked before any file call.
bool isRemotePath(const QString &path);
/// Resolve a rendered link to an existing project file. Never contact a
/// remote host, return project state, or follow a link out of the project.
QString projectFileLink(const QString &directory, const QString &link);
/// Whether \p relative stays inside the directory it is resolved against:
/// not empty, not absolute, no drive letter, no ".." step and not remote.
bool isContainedRelativePath(const QString &relative);
/// Whether the project-relative \p relative names the project's private
/// ".nd-harness" state directory or a file in it, in any letter case: Windows
/// and macOS volumes usually ignore case, so ".ND-HARNESS" is the same folder.
bool isHarnessStatePath(const QString &relative);
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_PLATFORM_APPPATHS_H
