//===- CommandInput.cpp - Single-line workbench prompts ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep short commands on Qt's standard text editor, with a labeled action
/// and room for an example beside the field label.
//===----------------------------------------------------------------------===//

#include "CommandInput.h"

#include "ElidedLabel.h"
#include "Icons.h"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStyle>
#include <QTextDocument>

namespace neverd::gui {

// Keep Qt's text editor, label buddy, default buttons and input handling.
QHBoxLayout *inputHeading(QInputDialog &dialog, const QString &caption,
                          const QString &glyph) {
  dialog.setLabelText(caption);
  auto *layout = qobject_cast<QBoxLayout *>(dialog.layout());
  auto *label =
      dialog.findChild<QLabel *>(QString(), Qt::FindDirectChildrenOnly);
  if (!layout || !label || layout->indexOf(label) < 0)
    return nullptr;

  layout->removeWidget(label);
  auto *heading = new QHBoxLayout;
  auto *symbol = new QLabel(&dialog);
  const int side = dialog.style()->pixelMetric(QStyle::PM_SmallIconSize);
  symbol->setPixmap(icon(glyph).pixmap(side, side));
  heading->addWidget(symbol);
  heading->addWidget(label);
  layout->insertLayout(0, heading);
  return heading;
}

QString commandInput(QWidget *parent, const CommandPrompt &prompt,
                     const QString &initial) {
  QInputDialog dialog(parent);
  dialog.setWindowTitle(prompt.Title);
  dialog.setTextValue(initial);
  dialog.setOkButtonText(prompt.Action);
  auto *heading = inputHeading(dialog, prompt.Label, prompt.Glyph);
  if (heading && prompt.Rename) {
    // Keep the original name in view without sizing the dialog to it.
    auto *name = new ElidedLabel(&dialog);
    name->setObjectName(QStringLiteral("layoutOriginalName"));
    name->setProperty("statusLine", true);
    // The window, not the first letter of a mixed-script name, owns the edge.
    name->setAlignment(QStyle::visualAlignment(
        dialog.layoutDirection(), Qt::AlignTrailing | Qt::AlignVCenter));
    name->setFullText(initial);
    name->setToolTip(Qt::convertFromPlainText(initial));
    heading->addWidget(name, 1);
  } else if (heading) {
    heading->addStretch();
    if (!prompt.Hint.isEmpty()) {
      auto *hint = new QLabel(prompt.Hint, &dialog);
      hint->setObjectName(QStringLiteral("commandInputHint"));
      hint->setTextFormat(Qt::PlainText);
      hint->setProperty("statusLine", true);
      heading->addWidget(hint);
    }
  }
  auto *field = dialog.findChild<QLineEdit *>();
  auto *box = dialog.findChild<QDialogButtonBox *>();
  if (field && box) {
    field->setObjectName(QStringLiteral("commandInputField"));
    field->setAccessibleName(prompt.Label);
    field->setClearButtonEnabled(true);
    field->setAccessibleDescription(prompt.Rename ? initial : prompt.Hint);
    auto *ok = box->button(QDialogButtonBox::Ok);
    const auto update = [ok, original = prompt.Rename ? initial : QString()](
                            const QString &text) {
      const auto value = text.trimmed();
      ok->setEnabled(!value.isEmpty() && value != original);
    };
    QObject::connect(field, &QLineEdit::textChanged, &dialog, update);
    update(field->text());
  }
  return dialog.exec() == QDialog::Accepted ? dialog.textValue() : QString();
}

} // namespace neverd::gui
