//===- ModelDefaults.h - Model token budgets ------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared by the settings form and the CLI. A preset never rewrites an ID,
/// selects a server or opts a saved profile into network requests.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_MODELS_MODELDEFAULTS_H
#define NEVERD_TOOLS_HARNESS_MODELS_MODELDEFAULTS_H

#include <QString>
#include <QUrl>

namespace neverd::harness {
// A model name on a gateway does not imply DeepSeek's native wire options.
bool isDeepSeekServer(const QUrl &server);

struct ModelDefaults {
  int ContextTokens = 0;
  int OutputTokens = 0;
  // A router or a non-chat service may have a name but no fixed budgets.
  bool Known = false;
  QString DisplayName;
  // Explicit family for exact gateway aliases. Never infer wire settings
  // from a human-readable label.
  bool DeepSeekFamily = false;
};

ModelDefaults modelDefaults(const QString &model, const QUrl &server,
                            int serverContext = 0, int serverOutput = 0);
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_MODELS_MODELDEFAULTS_H
