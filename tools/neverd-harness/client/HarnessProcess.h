//===- HarnessProcess.h - Harness CLI subprocess client ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Own the CLI process and exchange frames on its private standard streams.

#ifndef NEVERD_TOOLS_HARNESS_CLIENT_HARNESSPROCESS_H
#define NEVERD_TOOLS_HARNESS_CLIENT_HARNESSPROCESS_H

#include <QJsonObject>
#include <QProcess>

namespace neverd::harness {
class HarnessProcess final : public QObject {
  Q_OBJECT

public:
  explicit HarnessProcess(QObject *parent = nullptr);
  ~HarnessProcess() override;

  /// Start the CLI with \p directory as its data directory (the default
  /// when empty), writing its messages in interface \p language.
  bool start(const QString &directory, const QString &language, QString &error);
  bool initialize(const QString &mode, QJsonObject options);
  bool active() const;
  bool send(const QJsonObject &message);
  bool waitForOutput(int milliseconds);
  void close();

signals:
  void received(const QJsonObject &message);
  /// Clients that own the terminal can present stderr in their own view.
  /// Without a receiver, diagnostics use the normal Qt warning handler.
  void diagnostic(const QString &message);
  void failed(const QString &error);

private:
  void readOutput();
  void fail(const QString &error);

  QProcess Process;
  QByteArray Input, Transcript;
  bool Workbench = false;
  bool Closing = false;
  bool Failed = false;
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_CLIENT_HARNESSPROCESS_H
