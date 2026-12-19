//===- NativePicker.h - Hosted Tool Center picker tests -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Operate the native dialog opened by the test window, never a Qt fallback.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_TESTS_NATIVEPICKER_H
#define NEVERD_TOOLS_HARNESS_TESTS_NATIVEPICKER_H

#include <QString>

class QWindow;

enum class PickerMode { Save, Open, Folder };
enum class PickerResponse { Accept, Cancel };

/// Enter a nonempty path before responding, including when cancelling
/// on an existing filename without authorizing replacement.
void driveNativePicker(QWindow *owner, PickerMode kind, PickerResponse response,
                       const QString &path = {});

#endif // NEVERD_TOOLS_HARNESS_TESTS_NATIVEPICKER_H
