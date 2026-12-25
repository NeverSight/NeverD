//===- SignatureLibrary.h - Offer the missing signature tree ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// When the workbench finds no local signature tree, ask whether to download
/// the library into the user data directory, then apply it if a file is open.
//===----------------------------------------------------------------------===//

#pragma once

#include <QObject>
#include <QPointer>

class QNetworkAccessManager;
class QProgressDialog;
class QWidget;

namespace neverd::gui {
class Session;
class SignatureDownload;

class SignatureLibrary final : public QObject {
  Q_OBJECT
public:
  SignatureLibrary(Session &session, QWidget *window,
                   QNetworkAccessManager *network = nullptr);
  /// Ask to download when no tree is present. \p applyAfter installs and then
  /// applies the tree to the open file.
  void offerDownload(bool applyAfter);
  void cancel();

private:
  void startDownload(bool applyAfter);

  Session &session_;
  QWidget *window_;
  SignatureDownload *download_;
  QPointer<QProgressDialog> progress_;
  bool applyAfter_ = false;
};

} // namespace neverd::gui
