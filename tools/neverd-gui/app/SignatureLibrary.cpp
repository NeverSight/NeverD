//===- SignatureLibrary.cpp - Offer the missing signature tree ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SignatureLibrary.h"

#include "Session.h"
#include "SignatureDownload.h"

#include "neverd/sigs/SignatureInstall.h"

#include <QDir>
#include <QFileInfo>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>

namespace neverd::gui {

SignatureLibrary::SignatureLibrary(Session &session, QWidget *window,
                                   QNetworkAccessManager *network)
    : QObject(window), session_(session), window_(window),
      download_(new SignatureDownload(network, this)) {
  connect(download_, &SignatureDownload::progress, this,
          [this](qint64 received, qint64 total) {
            if (!progress_)
              return;
            if (total > 0) {
              progress_->setMaximum(1000);
              progress_->setValue(static_cast<int>(received * 1000 / total));
            } else {
              progress_->setMaximum(0);
            }
          });
  connect(download_, &SignatureDownload::installed, this,
          [this](const QString &path) {
            if (progress_)
              progress_->reset();
            if (applyAfter_ && session_.loaded())
              session_.loadSignatures(path, true);
            applyAfter_ = false;
          });
  connect(download_, &SignatureDownload::failed, this,
          [this](const QString &message) {
            if (progress_)
              progress_->reset();
            applyAfter_ = false;
            QMessageBox::warning(window_, tr("Signature download"), message);
          });
}

void SignatureLibrary::offerDownload(bool applyAfter) {
  if (download_->running())
    return;
  const auto UTF8 = neverd::sigs::signatureInstallDirectory().u8string();
  const auto destination = QString::fromUtf8(
      reinterpret_cast<const char *>(UTF8.data()),
      static_cast<int>(UTF8.size()));
  auto *box = new QMessageBox(
      QMessageBox::Question, tr("Download signatures"),
      tr("No signature library was found. Download it into %1?")
          .arg(QDir::toNativeSeparators(destination)),
      QMessageBox::Yes | QMessageBox::No, window_);
  box->setObjectName(QStringLiteral("signatureDownloadPrompt"));
  box->setDefaultButton(QMessageBox::Yes);
  box->setAttribute(Qt::WA_DeleteOnClose);
  connect(box, &QMessageBox::finished, this, [this, applyAfter](int result) {
    if (result == QMessageBox::Yes)
      startDownload(applyAfter);
    else if (applyAfter)
      session_.loadBundledSignatures();
  });
  box->open();
}

void SignatureLibrary::cancel() {
  download_->cancel();
  if (progress_)
    progress_->reset();
}

void SignatureLibrary::startDownload(bool applyAfter) {
  applyAfter_ = applyAfter;
  auto *dialog = new QProgressDialog(tr("Downloading signatures…"),
                                     tr("Cancel"), 0, 0, window_);
  dialog->setObjectName(QStringLiteral("signatureDownloadProgress"));
  dialog->setWindowModality(Qt::WindowModal);
  dialog->setMinimumDuration(0);
  progress_ = dialog;
  connect(dialog, &QProgressDialog::canceled, this,
          &SignatureLibrary::cancel);
  download_->start();
}

} // namespace neverd::gui
