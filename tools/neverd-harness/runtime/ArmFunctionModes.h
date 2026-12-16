//===- ArmFunctionModes.h - Asserted ARM and Thumb function modes -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The ARM or Thumb mode a person asserts for functions of a 32-bit ARM
/// object whose image does not record it.
///
/// The assertion is part of how NeverD loads the file, and NeverD keeps it
/// beside the file with the object's other state. The workbench and every
/// later analysis therefore read the object the same way, and the Harness
/// holds no copy of its own. NeverD decodes as told: an assertion is checked
/// only as far as one instruction decoding at the address, so the window
/// shows what each asserted function now begins with.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_ARMFUNCTIONMODES_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_ARMFUNCTIONMODES_H

#include "project/ProjectStore.h"

#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QString>
#include <functional>
#include <optional>

namespace neverd::harness::arm_function_modes {
using Done = std::function<void(QJsonObject)>;

/// The modes \p text asserts, as {"0xADDRESS": "arm" | "thumb"}: entries
/// ADDRESS:mode, each hexadecimal address once, separated by commas or by
/// what a list copied from an answer has in their place. Empty text asserts
/// none. Nothing where the text is anything else.
std::optional<QJsonObject> parse(const QString &text);

/// \p modes as a person types them, in address order.
QString text(const QJsonObject &modes);

/// Says that an object takes no function modes.
QString unsupported();

/// Whether the tool result \p result is NeverD's refusal to decode for want
/// of an ARM or Thumb mode.
bool refusedForMode(const QJsonObject &result);
/// The entry of the function such a refusal names, or nothing when it names
/// none: bytes at a bare address may be data rather than a function.
std::optional<QString> refusedFunction(const QJsonObject &result);

/// Whether \p text names a function mode to assert, as ADDRESS:mode.
bool namesMode(const QString &text);

/// What a model is asked to add to its answer once reads of \p objects were
/// refused for want of a mode: the person can assert one only if told which.
QString deliveryRequest(const QStringList &objects);
/// The modes a successful assume_arm_modes \p result says the session now
/// assumes, as {"0xADDRESS": "arm" | "thumb"}; nothing for another result.
std::optional<QJsonObject> assumedModes(const QJsonObject &result);
/// Whether \p text names every mode of \p modes as ADDRESS:mode.
bool namesEvery(const QString &text, const QJsonObject &modes);
/// What a model is asked to add to its answer when it decoded objects with
/// modes it assumed, \p assumed by object name: they are its reading, and
/// the person checks and asserts them only if the answer lists them.
QString assumptionRequest(const QMap<QString, QJsonObject> &assumed);

/// Reads how NeverD loads \p object: {"supported", "modes", "text"}, or
/// {"error"}. Only a 32-bit ARM image loaded by its own format takes
/// function modes, and "supported" says whether the object is one.
void read(const QString &worker, const AnalysisObject &object,
          int timeoutSeconds, QObject *owner, Done done);

/// Saves \p modes as part of how NeverD loads \p object. Answers the saved
/// {"modes", "text"} and, in "decoded", what the asserted functions begin
/// with as [{"address", "mode", "code"}]; or {"error"}, with nothing saved.
void apply(const QString &worker, const AnalysisObject &object,
           const QJsonObject &modes, int timeoutSeconds, QObject *owner,
           Done done);

} // namespace neverd::harness::arm_function_modes

#endif // NEVERD_TOOLS_HARNESS_RUNTIME_ARMFUNCTIONMODES_H
