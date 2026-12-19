//===- LoadQuestionDialog.cpp - A question asked before a load ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "LoadQuestionDialog.h"

#include "../Config.h"
#include "ElidedLabel.h"
#include "LoadHeading.h"

#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

namespace neverd::gui {
namespace {

QLabel *line(QWidget *parent, const QString &name) {
  auto *label = new QLabel(parent);
  label->setObjectName(name);
  label->setTextFormat(Qt::PlainText);
  return label;
}

} // namespace

LoadQuestionDialog::LoadQuestionDialog(const QString &name, const Text &text,
                                       QWidget *parent)
    : QDialog(parent) {
  setObjectName(name);
  setWindowTitle(text.title);
  setFixedWidth(::neverd::limits::gui_config::kLoadQuestionDialogDialogWidth);
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(
      ::neverd::limits::gui_config::kLoadQuestionDialogMargin,
      ::neverd::limits::gui_config::kLoadQuestionDialogMargin,
      ::neverd::limits::gui_config::kLoadQuestionDialogMargin,
      ::neverd::limits::gui_config::kLoadQuestionDialogMargin);
  layout->setSpacing(
      ::neverd::limits::gui_config::kLoadQuestionDialogLineSpacing);

  auto *question = line(this, QStringLiteral("question"));
  question->setWordWrap(true);
  question->setText(text.question);
  auto *lines = addLoadHeading(*layout, *question, text.glyph);
  if (!text.detail.isEmpty()) {
    auto *detail = new ElidedLabel(this, text.elide);
    detail->setObjectName(text.detailName);
    detail->setProperty("statusLine", true);
    detail->setFullText(text.detail);
    if (!text.detailToolTip.isEmpty()) {
      detail->setToolTip(text.detailToolTip);
      detail->setAccessibleName(text.detailToolTip);
    }
    lines->addWidget(detail);
  }
  if (!text.note.isEmpty()) {
    auto *note = line(this, text.noteName);
    note->setWordWrap(true);
    note->setText(text.note);
    note->setToolTip(text.noteToolTip);
    lines->addSpacing(
        ::neverd::limits::gui_config::kLoadQuestionDialogLineSpacing);
    lines->addWidget(note);
  }
  layout->addSpacing(
      ::neverd::limits::gui_config::kLoadQuestionDialogGroupSpacing);

  auto *buttons = new QDialogButtonBox(this);
  buttons->setCenterButtons(true);
  auto *yes = buttons->addButton(QDialogButtonBox::Yes);
  auto *no = buttons->addButton(QDialogButtonBox::No);
  yes->setObjectName(QStringLiteral("yes"));
  no->setObjectName(QStringLiteral("no"));
  // A question about a file that is likely the wrong one defaults to No.
  QPushButton *answer = text.cautious ? no : yes;
  answer->setDefault(true);
  answer->setFocus();
  connect(yes, &QPushButton::clicked, this, &QDialog::accept);
  connect(no, &QPushButton::clicked, this, &QDialog::reject);
  layout->addWidget(buttons);

  fitHeight();
}

void LoadQuestionDialog::fitHeight() {
  // The lines reach the layout's size once its requests are handled.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
  layout()->activate();
  setFixedHeight(heightForWidth(width()));
}

void LoadQuestionDialog::showEvent(QShowEvent *event) {
  // The style sheet gives the detail line its font as the dialog polishes,
  // after the constructor measured it: a Chinese or Japanese detail then
  // needed a pixel more than the dialog had.
  fitHeight();
  QDialog::showEvent(event);
}

} // namespace neverd::gui
