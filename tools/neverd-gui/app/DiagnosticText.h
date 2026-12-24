//===- DiagnosticText.h - Localized worker messages -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Translate known diagnostics for display, never the worker reply.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_NEVERD_GUI_APP_DIAGNOSTICTEXT_H
#define NEVERD_TOOLS_NEVERD_GUI_APP_DIAGNOSTICTEXT_H

#include <QJsonObject>
#include <QString>

namespace neverd::gui {
QString patchDiagnostic(const QString &message);
QString workerDiagnostic(const QString &message);
QString workerFailureText(const QJsonObject &reply,
                          const QString &fallback = {});
QString workerDiagnostic(const QString &operation, const QString &message);
} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_DIAGNOSTICTEXT_H
