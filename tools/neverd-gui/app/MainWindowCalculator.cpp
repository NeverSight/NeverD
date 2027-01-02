//===- MainWindowCalculator.cpp - Expression input and results ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Present one evaluated number in four copyable representations.
//===----------------------------------------------------------------------===//
#include "../Config.h"
#include "Address.h"
#include "BidiText.h"
#include "CommandInput.h"
#include "CopyFeedback.h"
#include "ElidedLabel.h"
#include "IconLabel.h"
#include "Icons.h"
#include "KeepTranslated.h"
#include "MainWindow.h"
#include "ModelessDialog.h"
#include "OutputWindow.h"
#include "Resolve.h"
#include "Session.h"
#include "Theme.h"
#include "WorkbenchStyle.h"

#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFont>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QShortcut>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <optional>

namespace neverd::gui {
namespace {

struct CalculatorResult final : QDialog {
  using QDialog::QDialog;
  CopyFeedback copied;
};

enum class NumberRole { Expression, Hex, Alternate };

// Follow the chosen typeface at interface size, not the listing zoom.
// Mirror the alignment, not the number itself (in particular the minus sign).
void formatNumber(QLabel *field, NumberRole role) {
  field->setLayoutDirection(Qt::LeftToRight);
  const auto refresh = [field, role] {
    const auto &theme = Theme::instance();
    QFont font = theme.codeFont();
    const QFont ui = QApplication::font();
    if (ui.pointSizeF() > 0)
      font.setPointSizeF(ui.pointSizeF());
    else
      font.setPixelSize(ui.pixelSize());
    if (role == NumberRole::Hex) {
      font.setWeight(std::max(font.weight(), QFont::DemiBold));
      field->setStyleSheet(
          theme.highContrast()
              ? QString()
              : QStringLiteral("color: %1")
                    .arg(theme.color(ColorRole::CodeNumber).name()));
    }
    field->setFont(font);
    const auto edge =
        role == NumberRole::Expression ? Qt::AlignLeading : Qt::AlignTrailing;
    field->setAlignment(QStyle::visualAlignment(
        field->parentWidget()->layoutDirection(), edge | Qt::AlignVCenter));
  };
  QObject::connect(&Theme::instance(), &Theme::changed, field, refresh);
  refresh();
}

QDialog *calculatorResult(QWidget *owner, const QString &expression,
                          std::optional<Address> value, const QString &error) {
  auto *dialog = new CalculatorResult(owner);
  dialog->setWindowIcon(icon(QStringLiteral("calculator")));
  dialog->setObjectName(QStringLiteral("calculatorResultDialog"));
  auto *layout = new QVBoxLayout(dialog);
  auto *heading = new QHBoxLayout;
  // The title bar already identifies the calculator.
  if (!value)
    heading->addWidget(
        new IconLabel(icon(QStringLiteral("message_warning")), dialog));
  auto *formula = new ElidedLabel(dialog);
  formula->setObjectName(QStringLiteral("calculatorExpression"));
  // The field already has padding. QLabel's automatic frame indent can
  // clip the last digit (the first in RTL) after the middle is elided.
  formula->setIndent(0);
  formatNumber(formula, NumberRole::Expression);
  formula->setFullText(expression);
  heading->addWidget(formula, 1);
  layout->addLayout(heading);

  auto *feedback = new ElidedLabel(dialog);
  feedback->setObjectName(QStringLiteral("calculatorFeedback"));
  feedback->setProperty("statusLine", true);
  if (value) {
    auto *grid = new QGridLayout;
    grid->setColumnStretch(1, 1);
    layout->addLayout(grid);
    const auto row = [&](int index, const QString &id, const QString &number,
                         QString (*title)()) {
      auto *label = new QLabel(dialog);
      label->setProperty("statusLine", true);
      grid->addWidget(label, index, 0);
      auto *digits = new QLabel(number, dialog);
      digits->setObjectName(QStringLiteral("calculatorValue") + id);
      digits->setTextFormat(Qt::PlainText);
      formatNumber(digits,
                   index == 0 ? NumberRole::Hex : NumberRole::Alternate);
      digits->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                      Qt::TextSelectableByKeyboard);
      grid->addWidget(digits, index, 1);
      auto *copy = makeRowTool(dialog, toolIcon(QStringLiteral("copy")));
      copy->setObjectName(QStringLiteral("calculatorCopy") + id);
      grid->addWidget(copy, index, 2);
      // Return on a copy command must not press the dialog's default OK.
      auto *activate = new QShortcut(copy);
      activate->setKeys({Qt::Key_Return, Qt::Key_Enter});
      activate->setContext(Qt::WidgetShortcut);
      QObject::connect(activate, &QShortcut::activated, copy,
                       &QToolButton::click);
      keepTranslated(*label, [label, digits, copy, title] {
        const QString name = title();
        label->setText(name);
        digits->setAccessibleName(name);
        const QString hint = MainWindow::tr("Copy %1").arg(name);
        copy->setAccessibleName(hint);
        copy->setToolTip(hint);
      });
      QObject::connect(
          copy, &QToolButton::clicked, feedback,
          [dialog, copy, feedback, number] {
            dialog->copied.copy(copy, number);
            feedback->setFullText(
                MainWindow::tr("Copied: %1").arg(leftToRight(number)));
          });
    };
    row(0, QStringLiteral("Hex"), displayAddress(*value) + QLatin1Char('h'),
        [] { return MainWindow::tr("Hexadecimal"); });
    row(1, QStringLiteral("Decimal"), QString::number(*value),
        [] { return MainWindow::tr("Decimal"); });
    row(2, QStringLiteral("Octal"), QString::number(*value, 8),
        [] { return MainWindow::tr("Octal"); });
    row(3, QStringLiteral("Signed"), QString::number(qint64(*value)),
        [] { return MainWindow::tr("Signed"); });
  } else {
    auto *message = new QLabel(dialog);
    message->setObjectName(QStringLiteral("calculatorError"));
    message->setTextFormat(Qt::PlainText);
    message->setText(error);
    message->setWordWrap(true);
    message->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                     Qt::TextSelectableByKeyboard);
    layout->addWidget(message);
  }
  auto *footer = new QHBoxLayout;
  footer->addWidget(feedback, 1);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok, dialog);
  auto *ok = buttons->button(QDialogButtonBox::Ok);
  ok->setDefault(true);
  ok->setFocus(Qt::OtherFocusReason);
  footer->addWidget(buttons);
  layout->addLayout(footer);
  QObject::connect(buttons, &QDialogButtonBox::accepted, dialog,
                   &QDialog::accept);
  keepTranslated(*dialog, [dialog, feedback] {
    dialog->setWindowTitle(MainWindow::tr("Evaluate expression"));
    dialog->copied.reset();
    feedback->setFullText({});
  });
  dialog->resize(::neverd::limits::gui_config::kMainWindowInputDialogWidth,
                 dialog->sizeHint().height());
  return dialog;
}
} // namespace

void MainWindow::showCalculator() {
  const QPointer<QWidget> owner = browserView();
  const auto epoch = session_.epoch();
  const auto base = currentAddress();
  auto *input = new QInputDialog(owner);
  input->setObjectName(QStringLiteral("calculatorDialog"));
  input->setWindowIcon(icon(QStringLiteral("calculator")));
  input->setInputMode(QInputDialog::TextInput);
  // QInputDialog builds the label and button layout lazily. Materialize
  // it before moving the label, just as for the other command prompts.
  input->setOkButtonText(tr("Calculate"));
  auto *heading = inputHeading(*input, tr("Expression:"));
  auto *hint = heading ? inputHint(*heading) : nullptr;
  auto *field = input->findChild<QLineEdit *>();
  if (field) {
    field->setObjectName(QStringLiteral("calculatorInput"));
    field->setClearButtonEnabled(true);
    field->setLayoutDirection(Qt::LeftToRight);
    if (auto *box = input->findChild<QDialogButtonBox *>()) {
      auto *ok = box->button(QDialogButtonBox::Ok);
      ok->setEnabled(false);
      connect(field, &QLineEdit::textChanged, ok, [ok](const QString &text) {
        ok->setEnabled(!text.trimmed().isEmpty());
      });
    }
  }
  keepTranslated(*input, [input, hint, field] {
    input->setWindowTitle(tr("Evaluate expression"));
    input->setLabelText(tr("Expression:"));
    input->setOkButtonText(tr("Calculate"));
    const auto example =
        tr("e.g. %1").arg(leftToRight(QStringLiteral("0x1000 + 0x20")));
    if (hint)
      hint->setText(example);
    if (field) {
      field->setAccessibleDescription(example);
      if (!hint)
        field->setPlaceholderText(example);
    }
  });
  connect(input, &QDialog::accepted, this, [this, input, owner, epoch, base] {
    const auto text = input->textValue();
    if (text.trimmed().isEmpty() || !owner || session_.epoch() != epoch)
      return;
    resolveExpression(
        session_, this, text, base,
        [this, owner, epoch, text](std::optional<Address> value,
                                   const QString &error) {
          if (!owner || session_.epoch() != epoch)
            return;
          showModelessDialog(calculatorResult(owner, text, value, error), owner,
                             &session_);
          if (value) {
            const auto result =
                tr("Hex: %1h\nDecimal: %2\nOctal: %3\nSigned: %4")
                    .arg(displayAddress(*value))
                    .arg(*value)
                    .arg(QString::number(*value, 8))
                    .arg(qint64(*value));
            output_->append(
                result.split(QLatin1Char('\n')).join(QStringLiteral("  ")), 0);
          }
        });
  });
  showModelessDialog(input, owner, &session_);
}

} // namespace neverd::gui
