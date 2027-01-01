//===- InputFormat.h - Workbench file recognition ---------------*- C++ -*-===//
//
//                         NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A recent-file badge and the corresponding reader for a new input.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_INPUTFORMAT_H
#define NEVERD_GUI_APP_INPUTFORMAT_H

#include "../../common/ScriptInput.h"

#include <QString>

namespace neverd::gui {

using BytecodeKind = script::Kind;

struct InputFormat {
  QString Label, Badge;
  BytecodeKind Bytecode = BytecodeKind::None;
  script::Binary Image = script::Binary::Unknown;
};

/// Probe the file, never a whole archive. The reader owns validation. Saved
/// projects bypass automatic routing and retain their native load options.
InputFormat inputFormat(const QString &path);

} // namespace neverd::gui

#endif // NEVERD_GUI_APP_INPUTFORMAT_H
