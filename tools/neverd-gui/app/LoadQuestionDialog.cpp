//===- LoadQuestionDialog.cpp - A question asked before a load ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "LoadQuestionDialog.h"

#include "../Config.h"
#include "ElidedLabel.h"
#include "LoadHeading.h"
#include "ScreenRoom.h"
#include "Theme.h"

#include <QDialogButtonBox>
#include <QEvent>
#include <QFont>
#include <QLabel>
#include <QPushButton>
#include <QScreen>
#include <QSize>
#include <QStringList>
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
  const QSize wanted(
      ::neverd::limits::gui_config::kLoadQuestionDialogDialogWidth, 0);
  setFixedWidth(
      fitToScreen(wanted, screen()->availableGeometry().size()).width());
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(
      ::neverd::limits::gui_config::kLoadQuestionDialogMargin,
      ::neverd::limits::gui_config::kLoadQuestionDialogMargin,
      ::neverd::limits::gui_config::kLoadQuestionDialogMargin,
      ::neverd::limits::gui_config::kLoadQuestionDialogMargin);
  layout->setSpacing(
      ::neverd::limits::gui_config::kLoadQuestionDialogGroupSpacing);

  auto *question = line(this, QStringLiteral("question"));
  question->setWordWrap(true);
  question->setText(text.question);
  auto *lines = addLoadHeading(*layout, *question, text.glyph);
  QStringList context{text.question};
  if (!text.detail.isEmpty()) {
    auto *detail = new ElidedLabel(this, text.elide);
    detail->setObjectName(text.detailName);
    detail->setProperty("statusLine", true);
    detail->setAlignment(question->alignment());
    // Use the code face without taking the listing's zoom or overriding
    // the interface size inherited from the dialog.
    QFont code;
    code.setFamily(Theme::instance().codeFont().family());
    detail->setFont(code);
    detail->setFullText(text.detail);
    if (!text.detailToolTip.isEmpty()) {
      detail->setToolTip(text.detailToolTip);
      detail->setAccessibleName(text.detailToolTip);
    }
    context << detail->accessibleName();
    lines->addWidget(detail);
  }
  if (!text.note.isEmpty()) {
    auto *note = line(this, text.noteName);
    note->setAlignment(question->alignment());
    // Keep a mismatch in body ink; ordinary build facts are secondary.
    note->setProperty("statusLine", !text.cautious);
    note->setWordWrap(true);
    note->setText(text.note);
    note->setToolTip(text.noteToolTip);
    context << text.note;
    if (!text.noteToolTip.isEmpty())
      context << text.noteToolTip;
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
  // Focus stays on an answer. Include what the elided line and hover-only
  // samples would otherwise leave out when that answer is announced.
  const auto description = context.join(u'\n');
  yes->setAccessibleDescription(description);
  no->setAccessibleDescription(description);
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
  layout()->activate();
  const int needed = heightForWidth(width());
  if (maximumHeight() != needed)
    setFixedHeight(needed);
}

bool LoadQuestionDialog::event(QEvent *event) {
  if (event->type() != QEvent::Show && event->type() != QEvent::LayoutRequest)
    return QDialog::event(event);

  // Polish can change the path font. A later change of reading size can
  // rewrap the warning while the user is deciding which answer to give.
  const bool handled = QDialog::event(event);
  if (isVisible())
    fitHeight();
  return handled;
}

} // namespace neverd::gui
