//===- SignatureLibrary.h - Offer the missing signature tree ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#pragma once

#include "WrappingDialog.h"

class QLabel;
class QNetworkAccessManager;
class QProgressBar;
class QPushButton;

namespace neverd::gui {
class ElidedLabel;
class Session;
class SignatureDownload;

/// Keep the destination visible from confirmation through installation.
class SignatureLibrary final : public WrappingDialog {
  Q_OBJECT
public:
  SignatureLibrary(Session &session, QWidget *window,
                   QNetworkAccessManager *network = nullptr);
  void offerDownload(const QString &destination);
  void reject() override;

private:
  void progress(qint64 received, qint64 total);
  void ask(const QString &message, const QString &action);

  Session &session_;
  SignatureDownload *download_;
  QLabel *status_, *percent_, *amount_;
  ElidedLabel *path_;
  QProgressBar *bar_;
  QPushButton *cancel_, *primary_;
  QString destination_;
  quint64 epoch_ = 0;
  bool confirming_ = false;
};

} // namespace neverd::gui
