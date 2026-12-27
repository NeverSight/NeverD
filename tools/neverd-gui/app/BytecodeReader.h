//===- BytecodeReader.h - Read-only VM inputs -------------------*- C++ -*-===//
//
//                         NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A stateless recovery request. Opening another archive member reads the
/// same artifact again, so its identity must still match the first report.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_BYTECODEREADER_H
#define NEVERD_GUI_APP_BYTECODEREADER_H

#include "InputFormat.h"

#include <QJsonObject>
#include <functional>

class QueryService;

namespace neverd::gui {

struct BytecodeReader {
  QString path;
  BytecodeKind kind;
  int component = -1;
  QString digest;

  using Completion =
      std::function<void(const QJsonObject &report, const QString &error)>;
  void read(QueryService &service, QObject *owner, Completion done) const;

  static bool selectable(const QJsonObject &member);
  static QString diagnostic(const QJsonObject &object);
};

} // namespace neverd::gui

#endif // NEVERD_GUI_APP_BYTECODEREADER_H
