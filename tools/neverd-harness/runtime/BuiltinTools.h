//===- BuiltinTools.h - Local project search and computation ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_BUILTINTOOLS_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_BUILTINTOOLS_H

#include "Config.h"

#include <QJsonObject>
#include <QObject>
#include <functional>

namespace neverd::harness::builtin {
using Done = std::function<void(QJsonObject)>;
using Cancel = std::function<void()>;

Cancel search(QObject *owner, const QString &directory, const QString &glob,
              const QString &query, int offset, int limit, Done done);
Cancel runPython(QObject *owner, const QString &code, const QJsonObject &inputs,
                 const QJsonValue &evidence, Done done,
                 const QJsonObject &sources = {}, int seconds = kScriptSeconds);
} // namespace neverd::harness::builtin
#endif
