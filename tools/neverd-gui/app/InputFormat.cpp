//===- InputFormat.cpp - Workbench file recognition -----------------------===//
//
//                         NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The open command, drops and recent files agree on which reader owns a file.
//===----------------------------------------------------------------------===//

#include "InputFormat.h"

#include "ProjectDatabase.h"

#include "neverd/analysis/PythonVersions.h"

#include <QFile>
#include <QFileInfo>
#include <QtEndian>

namespace neverd::gui {
namespace {
constexpr auto Lua = BytecodeKind::Lua;
constexpr auto Java = BytecodeKind::Java;
constexpr auto Python = BytecodeKind::Python;

InputFormat script(BytecodeKind kind) {
  switch (kind) {
  case Lua:
    return {QStringLiteral("LUA"), QStringLiteral("IconNavigation"), kind};
  case Java:
    return {QStringLiteral("JVM"), QStringLiteral("IconSearch"), kind};
  case Python:
    return {QStringLiteral("PY"), QStringLiteral("IconList"), kind};
  case BytecodeKind::None:
    return {};
  }
  Q_UNREACHABLE();
}

// A .pkg can equally be a macOS installer. Only claim the two PyInstaller
// cookie layouts, never a native executable with an embedded archive.
bool pythonPackage(QFile &file) {
  for (const qint64 size : {88, 24})
    if (file.size() >= size && file.seek(file.size() - size) &&
        file.read(8) == "MEI\x0c\x0b\x0a\x0b\x0e")
      return true;
  return false;
}
} // namespace

InputFormat inputFormat(const QString &path) {
#define NEVERD_RECENT_DATABASE(Label, Badge)                                   \
  const InputFormat database{QStringLiteral(Label), QStringLiteral(#Badge)};
#define NEVERD_RECENT_BINARY(Label, Badge)                                     \
  const InputFormat binary{QStringLiteral(Label), QStringLiteral(#Badge)};
#define NEVERD_RECENT_MISSING(Label, Badge)                                    \
  const InputFormat missing{QStringLiteral(Label), QStringLiteral(#Badge)};
#include "RecentFormats.def"
  const QFileInfo info(path);
  if (!info.isFile())
    return missing;
  if (ProjectDatabase::isDatabase(path))
    return database;
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly))
    return binary;
  const QByteArray head = file.read(8);
  if (head.startsWith("\x1bLua") || head.startsWith("\x1bLJ"))
    return script(Lua);
  if (QByteArrayView(head).startsWith(QByteArrayView("PYZ\0", 4)) ||
      (head.size() >= 4 &&
       python::versionFromMagic(qFromLittleEndian<quint32>(head.constData()))))
    return script(Python);
  // A universal Mach-O starts with the same four bytes. The low half of
  // its architecture count is the major version in a Java class (45+).
  if (head.startsWith("\xca\xfe\xba\xbe") && head.size() >= 8 &&
      qFromBigEndian<quint16>(head.constData() + 6) >= 45)
    return script(Java);
#define NEVERD_RECENT_FORMAT(Magic, Label, Badge)                              \
  if (QByteArrayView(head).startsWith(                                         \
          QByteArrayView(Magic, sizeof(Magic) - 1)))                           \
    return {QStringLiteral(Label), QStringLiteral(#Badge)};
#include "RecentFormats.def"

  // Source files and ordinary JARs have no language-specific signature.
  // In particular, a generic ZIP or an Android package is not a JAR.
  const auto suffix = info.suffix().toLower();
  if (suffix == "jar" || suffix == "class" || suffix == "java")
    return script(Java);
  if (suffix == "lua" || suffix == "luac" || suffix == "luau")
    return script(Lua);
  if (suffix == "py" || suffix == "pyc" || suffix == "pyz" ||
      (suffix == "pkg" && pythonPackage(file)))
    return script(Python);
  return binary;
}
} // namespace neverd::gui
