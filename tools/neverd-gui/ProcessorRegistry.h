//===- ProcessorRegistry.h - Local processor plugin settings ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_GUI_PROCESSORREGISTRY_H
#define NEVERD_TOOLS_NEVERD_GUI_PROCESSORREGISTRY_H

#include <QDir>
#include <QStandardPaths>

namespace neverd::gui {

/// This file belongs to the application user, never to the input/project.
/// All worker processes receive its location, not a list from project IPC.
inline QString processorRegistryFile() {
  const auto custom = qEnvironmentVariable("NEVERD_PROCESSOR_REGISTRY");
  if (!custom.isEmpty())
    return custom;
  const auto root =
      QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
  return root.isEmpty()
             ? QString()
             : QDir(root).filePath(QStringLiteral("processors.json"));
}

} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_PROCESSORREGISTRY_H
