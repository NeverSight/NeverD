//===- ModelContextLookup.h - Server context limits --------------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One bounded lookup of a model's advertised context window.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_MODELS_MODELCONTEXTLOOKUP_H
#define NEVERD_TOOLS_HARNESS_MODELS_MODELCONTEXTLOOKUP_H

#include "ModelProfile.h"

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTimer>

namespace neverd::harness {
class ModelContextLookup final : public QObject {
  Q_OBJECT
public:
  explicit ModelContextLookup(QObject *parent = nullptr);
  void start(const ModelProfile &profile, const QString &key);
  void cancel();

signals:
  /// Zero means the server supplied no usable limit for the requested model.
  void resolved(int tokens);

private:
  void fetch(bool detail, bool allowFallback);

  QNetworkAccessManager Network;
  QNetworkReply *Reply = nullptr;
  QNetworkRequest Request;
  QTimer Deadline;
  QString Model;
  QUrl ModelsUrl;
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_MODELS_MODELCONTEXTLOOKUP_H
