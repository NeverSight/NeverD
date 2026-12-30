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

#include <QFile>
#include <QFileInfo>
#include <cstddef>
#include <cstdint>
#include <string>

namespace neverd::gui {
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
  if (!file.open(QIODevice::ReadOnly | QIODevice::Unbuffered))
    return binary;
  const auto head = file.read(script::kHeadBytes).toStdString();
  const auto suffix = info.suffix().toLower().toStdString();
  const auto input = script::probe(
      head, suffix, file.size(),
      [&file](std::uint64_t offset, char *out, std::size_t length) {
        return file.seek(qint64(offset)) &&
               file.read(out, qint64(length)) == qint64(length);
      });
#define NEVERD_RECENT_READER(Tag, Label, Badge)                                \
  if (input.Reader == BytecodeKind::Tag)                                       \
    return {QStringLiteral(Label), QStringLiteral(#Badge), input.Reader};
#define NEVERD_RECENT_FORMAT(Tag, Label, Badge)                                \
  if (input.Format == script::Binary::Tag)                                     \
    return {QStringLiteral(Label), QStringLiteral(#Badge), input.Reader,       \
            input.Format};
#include "RecentFormats.def"
  return binary;
}
} // namespace neverd::gui
