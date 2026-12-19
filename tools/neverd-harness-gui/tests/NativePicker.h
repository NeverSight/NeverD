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

/// An empty path cancels the panel without choosing anything.
void driveNativePicker(QWindow *owner, PickerMode kind, const QString &path);

#endif // NEVERD_TOOLS_HARNESS_TESTS_NATIVEPICKER_H
