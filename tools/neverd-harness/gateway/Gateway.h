//===- Gateway.h - External MCP tool gateway -------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Serve one external client's tools without opening a Harness workspace.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_GATEWAY_GATEWAY_H
#define NEVERD_TOOLS_HARNESS_GATEWAY_GATEWAY_H

#include <QString>

namespace neverd::harness {
int runGateway(const QString &home);
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_GATEWAY_GATEWAY_H
