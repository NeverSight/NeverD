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
#include "ElidedLabel.h"
#include "Icons.h"
#include "KeepTranslated.h"
#include "MainWindow.h"
#include "ModelessDialog.h"
#include "OutputWindow.h"
#include "Resolve.h"
#include "Session.h"
#include "Theme.h"

#include <QApplication>
#include <QClipboard>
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
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>
#include <optional>

namespace neverd::gui {
namespace {

// Follow the chosen typeface at interface size, not the listing zoom.
// Mirror the alignment, not the number itself (in particular the minus sign).
void formatNumber(QLabel *field, bool trailing) {
  field->setLayoutDirection(Qt::LeftToRight);
  const auto refresh = [field, trailing] {
    QFont font = Theme::instance().codeFont();
    const QFont ui = QApplication::font();
    if (ui.pointSizeF() > 0)
      font.setPointSizeF(ui.pointSizeF());
    else
      font.setPixelSize(ui.pixelSize());
    field->setFont(font);
    const bool right = trailing != field->parentWidget()->isRightToLeft();
    field->setAlignment(Qt::AlignAbsolute | Qt::AlignVCenter |
                        (right ? Qt::AlignRight : Qt::AlignLeft));
  };
  QObject::connect(&Theme::instance(), &Theme::changed, field, refresh);
  refresh();
}

QDialog *calculatorResult(QWidget *owner, const QString &expression,
                          std::optional<Address> value, const QString &error) {
  auto *dialog = new QDialog(owner);
  dialog->setObjectName(QStringLiteral("calculatorResultDialog"));
  auto *layout = new QVBoxLayout(dialog);
  auto *heading = new QHBoxLayout;
  auto *glyph = new QLabel(dialog);
  const auto symbol = [glyph, valid = value.has_value()] {
    const int side = glyph->style()->pixelMetric(QStyle::PM_SmallIconSize);
    glyph->setPixmap(icon(valid ? QStringLiteral("calculator")
                                : QStringLiteral("message_warning"))
                         .pixmap(side, side));
  };
  QObject::connect(&Theme::instance(), &Theme::changed, glyph, symbol);
  symbol();
  heading->addWidget(glyph);
  auto *formula = new ElidedLabel(dialog);
  formula->setObjectName(QStringLiteral("calculatorExpression"));
  formatNumber(formula, false);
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
      formatNumber(digits, true);
      digits->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                      Qt::TextSelectableByKeyboard);
      grid->addWidget(digits, index, 1);
      auto *copy = new QToolButton(dialog);
      copy->setObjectName(QStringLiteral("calculatorCopy") + id);
      copy->setFocusPolicy(Qt::StrongFocus);
      copy->setAutoRaise(true);
      copy->setIcon(rowIcon(QStringLiteral("copy")));
      grid->addWidget(copy, index, 2);
      keepTranslated(*label, [label, digits, copy, title] {
        const QString name = title();
        label->setText(name);
        digits->setAccessibleName(name);
        const QString hint = MainWindow::tr("Copy %1").arg(name);
        copy->setAccessibleName(hint);
        copy->setToolTip(hint);
      });
      QObject::connect(
          copy, &QToolButton::clicked, feedback, [feedback, number] {
            QApplication::clipboard()->setText(number);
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
    feedback->setFullText({});
  });
  dialog->resize(::neverd::limits::gui_config::kMainWindowInputDialogWidth,
                 dialog->sizeHint().height());
  return dialog;
}
} // namespace

void MainWindow::showCalculator() {
  const QPointer<QWidget> owner = commandView();
  const auto epoch = session_.epoch();
  const auto base = currentAddress();
  auto *input = new QInputDialog(owner);
  input->setObjectName(QStringLiteral("calculatorDialog"));
  input->setInputMode(QInputDialog::TextInput);
  keepTranslated(*input, [input] {
    input->setWindowTitle(tr("Evaluate expression"));
    input->setLabelText(tr("Expression:"));
    input->setOkButtonText(tr("Calculate"));
  });
  if (auto *field = input->findChild<QLineEdit *>()) {
    field->setObjectName(QStringLiteral("calculatorInput"));
    field->setPlaceholderText(QStringLiteral("0x1000 + 0x20"));
    field->setClearButtonEnabled(true);
    field->setLayoutDirection(Qt::LeftToRight);
  }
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
