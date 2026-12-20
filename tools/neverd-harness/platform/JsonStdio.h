//===- JsonStdio.h - Harness command transport ------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One bounded newline stream shared by the workspace and MCP commands.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_PLATFORM_JSONSTDIO_H
#define NEVERD_TOOLS_HARNESS_PLATFORM_JSONSTDIO_H

#include <QByteArray>
#include <QObject>
#include <functional>

namespace neverd::harness {
bool writeStdio(const QByteArray &frame);
int serveStdio(QObject &server, std::function<bool(const QByteArray &)> frame,
               std::function<void(bool)> close);
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_PLATFORM_JSONSTDIO_H
