//===- SignatureLibrary.cpp - Offer the missing signature tree ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SignatureLibrary.h"

#include "../Config.h"
#include "DialogReturnKey.h"
#include "ElidedLabel.h"
#include "Icons.h"
#include "Session.h"
#include "SignatureDownload.h"

#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QProgressBar>
#include <QPushButton>
#include <QTextDocument>
#include <QVBoxLayout>
#include <algorithm>

namespace neverd::gui {
namespace config = ::neverd::limits::gui_config;

SignatureLibrary::SignatureLibrary(Session &session, QWidget *window,
                                   QNetworkAccessManager *network)
    : WrappingDialog(window), session_(session),
      download_(new SignatureDownload(network, this)) {
  setObjectName(QStringLiteral("signatureDownloadProgress"));
  auto *layout = new QVBoxLayout(this);
  const int margin = config::kPdbPromptDialogMargin;
  layout->setContentsMargins(margin, margin, margin, margin);
  layout->setSpacing(config::kPdbPromptDialogGroupSpacing);
  auto *heading = new QHBoxLayout;
  status_ = new QLabel(this);
  status_->setObjectName(QStringLiteral("signatureStatus"));
  status_->setTextFormat(Qt::PlainText);
  status_->setWordWrap(true);
  status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  percent_ = new QLabel(this);
  percent_->setObjectName(QStringLiteral("signaturePercent"));
  percent_->setTextFormat(Qt::PlainText);
  heading->addWidget(status_, 1);
  heading->addWidget(percent_);
  layout->addLayout(heading);
  bar_ = new QProgressBar(this);
  bar_->setTextVisible(false);
  // Reserve the track so starting or retrying does not move the dialog
  // or its buttons under the pointer.
  auto policy = bar_->sizePolicy();
  policy.setRetainSizeWhenHidden(true);
  bar_->setSizePolicy(policy);
  bar_->setFixedHeight(config::kPdbPromptDialogProgressHeight);
  layout->addWidget(bar_);
  path_ = new ElidedLabel(this);
  path_->setObjectName(QStringLiteral("signatureDestination"));
  path_->setProperty("statusLine", true);
  layout->addWidget(path_);
  layout->addStretch();
  auto *footer = new QHBoxLayout;
  amount_ = new QLabel(this);
  amount_->setObjectName(QStringLiteral("signatureAmount"));
  amount_->setTextFormat(Qt::PlainText);
  amount_->setProperty("statusLine", true);
  amount_->setWordWrap(true);
  footer->addWidget(amount_, 1);
  cancel_ = new QPushButton(this);
  cancel_->setObjectName(QStringLiteral("signatureCancel"));
  primary_ = new QPushButton(this);
  primary_->setObjectName(QStringLiteral("signatureStart"));
  footer->addWidget(cancel_);
  footer->addWidget(primary_);
  layout->addLayout(footer);
  leaveWithoutDefaultButton(*this);
  showAsMainAction(*primary_);
  connect(download_, &SignatureDownload::sizeKnown, this, [this](qint64 bytes) {
    if (!confirming_ || bytes <= 0)
      return;
    status_->setText(
        tr("No signature library was found. Download it here? (%1)")
            .arg(QLocale().formattedDataSize(bytes)));
  });
  connect(cancel_, &QPushButton::clicked, this, &SignatureLibrary::reject);
  connect(primary_, &QPushButton::clicked, this, [this] {
    setWindowIcon(icon("signatures"));
    confirming_ = false;
    // A repeated Return should not immediately press Cancel.
    setFocus(Qt::OtherFocusReason);
    download_->start(destination_);
  });

  using Stage = SignatureDownload::Stage;
  connect(
      download_, &SignatureDownload::stageChanged, this, [this](Stage stage) {
        switch (stage) {
        case Stage::Discovering:
          status_->setText(tr("Looking for the latest signature library…"));
          break;
        case Stage::Checksums:
          status_->setText(tr("Fetching checksum information…"));
          break;
        case Stage::Downloading:
          status_->setText(tr("Downloading signatures…"));
          break;
        case Stage::Installing:
          status_->setText(tr("Extracting and installing signatures…"));
          break;
        case Stage::Idle:
          return;
        }
        bar_->setAccessibleName(status_->text());
        bar_->show();
        primary_->hide();
        cancel_->setText(stage == Stage::Installing ? tr("Run in background")
                                                    : tr("Cancel"));
        progress(0, 0);
      });
  connect(download_, &SignatureDownload::progress, this,
          &SignatureLibrary::progress);
  connect(download_, &SignatureDownload::installed, this,
          [this](const QString &path) {
            accept();
            // A background install may outlive the file that requested it.
            if (session_.loaded() && session_.epoch() == epoch_)
              session_.loadSignatures(path, true);
          });
  connect(download_, &SignatureDownload::failed, this,
          [this](const QString &error) {
            setWindowIcon(icon("message_critical"));
            ask(error, tr("Retry"));
          });
}

void SignatureLibrary::offerDownload(const QString &destination) {
  if (isVisible()) {
    raise();
    activateWindow();
    return;
  }
  if (download_->running()) {
    open();
    return;
  }
  destination_ = destination;
  epoch_ = session_.epoch();
  confirming_ = true;
  setWindowTitle(tr("Download signatures"));
  setWindowIcon(icon("signatures"));
  path_->setFullText(QDir::toNativeSeparators(destination));
  path_->setToolTip(Qt::convertFromPlainText(path_->accessibleName()));
  ask(tr("No signature library was found. Download it here?"), tr("Download"));
  download_->lookUpSize();
}

void SignatureLibrary::ask(const QString &message, const QString &action) {
  status_->setText(message);
  bar_->hide();
  bar_->setAccessibleDescription({});
  percent_->clear();
  amount_->clear();
  cancel_->setText(tr("Cancel"));
  primary_->setText(action);
  primary_->show();
  if (!isVisible()) {
    // Size the first offer, not every retry. The shorter progress text
    // must not shrink a reopened prompt. WrappingDialog still grows to fit.
    if (!testAttribute(Qt::WA_Resized))
      resize(config::kPdbPromptDialogDialogWidth, minimumSizeHint().height());
    open();
  }
  primary_->setFocus(Qt::OtherFocusReason);
}

void SignatureLibrary::progress(qint64 received, qint64 total) {
  const QLocale locale;
  if (total > 0) {
    const int value =
        static_cast<int>(std::clamp<qint64>(received * 1000 / total, 0, 1000));
    bar_->setRange(0, 1000);
    bar_->setValue(value);
    percent_->setText(locale.toString(value / 10) + locale.percent());
    amount_->setText(QStringLiteral("%1 / %2").arg(
        locale.formattedDataSize(received), locale.formattedDataSize(total)));
  } else {
    bar_->setRange(0, 0);
    percent_->clear();
    amount_->setText(received > 0 ? locale.formattedDataSize(received)
                                  : QString{});
  }
  bar_->setAccessibleDescription(amount_->text());
}

void SignatureLibrary::reject() {
  if (download_->stage() != SignatureDownload::Stage::Installing)
    download_->cancel();
  if (confirming_ && session_.loaded() && session_.epoch() == epoch_ &&
      !QFileInfo(destination_).isDir())
    session_.loadBundledSignatures();
  confirming_ = false;
  WrappingDialog::reject();
}

} // namespace neverd::gui
