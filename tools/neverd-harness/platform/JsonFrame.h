//===- JsonFrame.h - Bounded JSON lines ------------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Encode one line of JSON without depending on a particular stdio protocol.

#ifndef NEVERD_TOOLS_HARNESS_PLATFORM_JSONFRAME_H
#define NEVERD_TOOLS_HARNESS_PLATFORM_JSONFRAME_H

#include "Config.h"

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace neverd::harness::wire {
inline QByteArray frame(QByteArray data) {
  if (data.size() >= kMaxFrameBytes)
    return {};
  data.append('\n');
  return data;
}

inline QByteArray encode(const QJsonObject &message) {
  return frame(QJsonDocument(message).toJson(QJsonDocument::Compact));
}

inline QJsonDocument decode(const QByteArray &line) {
  if (line.size() > kMaxFrameBytes || !line.endsWith('\n'))
    return {};
  return QJsonDocument::fromJson(line);
}
} // namespace neverd::harness::wire

#endif // NEVERD_TOOLS_HARNESS_PLATFORM_JSONFRAME_H
