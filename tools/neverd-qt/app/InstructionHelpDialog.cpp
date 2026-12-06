//===- InstructionHelpDialog.cpp - Explain an instruction -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Ask the engine for the instruction reference's entry for the mnemonic under
/// the cursor and show it. The reference is a table written ahead of time in
/// every interface language, so a lookup is local, instant and the same for
/// every user; the text is laid out by presentInstructionHelp.
//===----------------------------------------------------------------------===//

#include "InstructionHelpDialog.h"

#include "../Config.h"
#include "../ResourceLimits.h"
#include "DialogReturnKey.h"
#include "DisassemblyView.h"
#include "Icons.h"
#include "Language.h"
#include "ListingView.h"
#include "Session.h"
#include "Theme.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QTextBrowser>
#include <QTextDocument>
#include <QVBoxLayout>

namespace neverd::gui {

InstructionHelpDialog::InstructionHelpDialog(Session &session,
                                             DisassemblyView &source)
    : QDialog(&source), session_(session), source_(source),
      instruction_(new QLabel(this)), body_(new QTextBrowser(this)),
      follow_(new QCheckBox(this)), copy_(new QPushButton(this)) {
  setObjectName(QStringLiteral("instructionHelpDialog"));
  setWindowIcon(icon(QStringLiteral("help")));
  resize(fontMetrics().averageCharWidth() *
             limits::gui::kInstructionHelpWidthCharacters,
         fontMetrics().height() * limits::gui::kInstructionHelpHeightLines);
  auto *layout = new QVBoxLayout(this);
  using namespace ::neverd::limits::gui_config;
  const auto margin = kLoadQuestionDialogMargin;
  layout->setContentsMargins(margin, margin, margin, margin);
  layout->setSpacing(kLoadQuestionDialogGroupSpacing);
  instruction_->setObjectName(QStringLiteral("instructionHelpHeading"));
  instruction_->setTextFormat(Qt::PlainText);
  instruction_->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                        Qt::TextSelectableByKeyboard);
  instruction_->setWordWrap(true);
  layout->addWidget(instruction_);
  body_->setObjectName(QStringLiteral("instructionHelpBody"));
  body_->setOpenLinks(false);
  body_->setOpenExternalLinks(false);
  layout->addWidget(body_, 1);
  follow_->setObjectName(QStringLiteral("instructionHelpFollow"));
  follow_->setChecked(true);
  copy_->setObjectName(QStringLiteral("copyInstructionHelp"));
  copy_->setEnabled(false);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
  buttons->addButton(copy_, QDialogButtonBox::ActionRole);
  connect(copy_, &QPushButton::clicked, this,
          [this] { QApplication::clipboard()->setText(document_.plain); });
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  leaveWithoutDefaultButton(*this);
  showAsMainAction(*buttons->button(QDialogButtonBox::Close));
  auto *footer = new QHBoxLayout;
  footer->addWidget(follow_, 1);
  footer->addWidget(buttons);
  layout->addLayout(footer);

  applyStyle();
  connect(&Theme::instance(), &Theme::changed, this,
          &InstructionHelpDialog::applyStyle);
  connect(follow_, &QCheckBox::toggled, this, [this] { refresh(); });
  connect(&source, &DisassemblyView::locationChanged, this,
          [this] { refresh(); });
  connect(&source, &DisassemblyView::graphModeChanged, this,
          [this] { refresh(); });
  connect(source.listing(), &ListingView::cursorChanged, this,
          [this] { refresh(); });
  connect(&session, &Session::stateChanged, this, [this] { refresh(); });
  retranslate();
  refresh();
}

void InstructionHelpDialog::retranslate() {
  setWindowTitle(tr("Instruction reference"));
  follow_->setText(tr("Follow the selected instruction"));
  copy_->setText(tr("Copy"));
  body_->setAccessibleName(tr("Instruction explanation"));
  if (shown_.empty() && !document_.found)
    showMessage(tr("Select an instruction in the disassembly."));
}

void InstructionHelpDialog::changeEvent(QEvent *event) {
  QDialog::changeEvent(event);
  if (event->type() != QEvent::LanguageChange)
    return;
  retranslate();
  // The new language is saved once every widget has been told of it, so ask
  // for the entry again when that is done.
  const QPointer<InstructionHelpDialog> self(this);
  QMetaObject::invokeMethod(
      this,
      [self] {
        if (self)
          self->refresh(/*force=*/true);
      },
      Qt::QueuedConnection);
}

void InstructionHelpDialog::applyStyle() {
  auto &theme = Theme::instance();
  auto font = theme.codeFont();
  font.setWeight(QFont::DemiBold);
  instruction_->setFont(font);
  // The document is rich text, so its look comes from a style sheet of the
  // workbench's colors and the disassembly font, not from fixed values.
  body_->document()->setDefaultStyleSheet(
      QStringLiteral("h2 { margin-top: 0px; margin-bottom: 2px; }"
                     "h3 { margin-top: 14px; margin-bottom: 3px; }"
                     "p { margin-top: 2px; margin-bottom: 2px; }"
                     "ul { margin-top: 2px; margin-bottom: 2px; }"
                     "pre { font-family: '%1'; margin-top: 3px;"
                     " margin-bottom: 3px; }"
                     "code { font-family: '%1'; }"
                     ".asm { color: %2; font-weight: 600; margin-bottom: 0px; }"
                     ".family, .meta, .note, .state, .fallback { color: %3; }"
                     ".family { font-weight: normal; }"
                     ".fallback { margin-top: 12px; }")
          .arg(theme.codeFont().family(),
               theme.color(ColorRole::ListingMnemonic).name(),
               theme.chrome("SecondaryText").name()));
  if (document_.found)
    render();
}

void InstructionHelpDialog::refresh(bool force) {
  // Unchecking "follow" keeps the explanation on the screen while the cursor
  // moves on.
  const bool pinned =
      generation_ != 0 && !follow_->isChecked() && !shown_.empty();
  if (pinned && !force)
    return;
  const auto wanted = pinned ? shown_ : source_.currentInstruction();
  if (!session_.loaded() || !session_.reportsInstructionHelp()) {
    ++generation_;
    shown_ = {};
    instruction_->clear();
    showMessage(tr("This engine does not provide the instruction reference."));
    return;
  }
  if (wanted.empty()) {
    ++generation_;
    shown_ = {};
    instruction_->clear();
    showMessage(tr("Select an instruction in the disassembly."));
    return;
  }
  instruction_->setText(wanted.text.simplified());
  const auto architecture = session_.architecture();
  const auto language = currentLanguage();
  if (generation_ && !force && wanted.mnemonic == shown_.mnemonic &&
      architecture == architecture_ && language == language_) {
    shown_ = wanted;
    return;
  }
  const auto generation = ++generation_;
  shown_ = wanted;
  architecture_ = architecture;
  language_ = language;
  session_.read(
      QStringLiteral("instruction_help"),
      {{"architecture", architecture},
       {"mnemonic", wanted.mnemonic},
       {"language", language}},
      this,
      [this, generation](const QJsonObject &reply) {
        if (generation == generation_)
          present(reply);
      },
      [this, generation](const QString &, const QString &message) {
        if (generation == generation_)
          showMessage(
              tr("Could not load the instruction reference: %1").arg(message));
      });
}

void InstructionHelpDialog::present(const QJsonObject &reply) {
  if (reply.value(QLatin1String("schema_version")).toInt() != 1) {
    showMessage(
        tr("The engine returned an invalid instruction reference reply."));
    return;
  }
  document_ = presentInstructionHelp(reply);
  render();
}

void InstructionHelpDialog::render() {
  if (!document_.found) {
    const auto message = document_.message;
    showMessage(message.isEmpty()
                    ? tr("The instruction reference has no entry for this "
                         "instruction.")
                    : message);
    return;
  }
  body_->setHtml(document_.html);
  body_->moveCursor(QTextCursor::Start);
  copy_->setEnabled(true);
}

void InstructionHelpDialog::showMessage(const QString &text) {
  document_ = {};
  copy_->setEnabled(false);
  body_->setPlainText(text);
}

} // namespace neverd::gui
