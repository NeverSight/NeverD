//===- InstructionInspectorDialog.cpp - Inspect one instruction -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Show what the workbench knows of the instruction under the cursor, one page
/// for each kind of knowledge:
///
///  - the explanation: the engine's instruction reference entry for the
///    mnemonic, a table written ahead of time in every interface language, so
///    a lookup is local, instant and the same for every user (the text is laid
///    out by presentInstructionHelp);
///  - LowIR: the ordered operations the engine lifts the instruction to
///    (`instruction_ir`);
///  - MedIR: the operations of the optimized function that descend from those.
///    The engine answers per function, not per instruction, so the MedIR page
///    reads the function's MedIR once, as the MedIR window does, and picks the
///    rows the engine anchors to the instruction's address;
///  - the engine's report as JSON.
///
/// Under the LowIR and MedIR pages the operation of the row selected is
/// explained by the engine's IR reference (an IRHelpView), the way the
/// explanation page explains the instruction.
//===----------------------------------------------------------------------===//

#include "InstructionInspectorDialog.h"

#include "../Config.h"
#include "../ResourceLimits.h"
#include "DiagnosticText.h"
#include "DialogReturnKey.h"
#include "DisassemblyView.h"
#include "IRHelpText.h"
#include "IRHelpView.h"
#include "IRReferenceDialog.h"
#include "Icons.h"
#include "Language.h"
#include "ListingView.h"
#include "ModelessDialog.h"
#include "Session.h"
#include "Theme.h"
#include "WorkbenchStyle.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QVariant>
#include <functional>

namespace neverd::gui {
namespace {
constexpr char PageKey[] = "inspector/page";

// LowIR and MedIR tables put the operation and its opcode in the same columns,
// which the delegate relies on.
enum Column { Step, Opcode, Output, Inputs, SourceAddress };
enum MedColumn { MedStep, MedOpcode, MedOutput, MedInputs, MedBlock };
// What a row of operations says of itself, on its opcode cell: the opcode,
// and the operands the IR reference writes its formula for. Rows that only
// carry a notice or head a group have neither.
constexpr int OperationRole = Qt::UserRole + 1;
constexpr int RowRole = Qt::UserRole + 2;

/// The first row of \p tree that is an operation, if it has one.
QTreeWidgetItem *firstOperation(const QTreeWidget &tree) {
  const std::function<QTreeWidgetItem *(QTreeWidgetItem *)> search =
      [&](QTreeWidgetItem *parent) -> QTreeWidgetItem * {
    for (int index = 0; index < parent->childCount(); ++index) {
      auto *item = parent->child(index);
      if (!item->data(Opcode, OperationRole).toString().isEmpty())
        return item;
      if (auto *found = search(item))
        return found;
    }
    return nullptr;
  };
  return search(tree.invisibleRootItem());
}

// Keep the workbench's row, selection and focus painting. Only instruction
// data uses the disassembly font and its mnemonic color.
class OperationDelegate final : public QStyledItemDelegate {
public:
  using QStyledItemDelegate::QStyledItemDelegate;

  QSize sizeHint(const QStyleOptionViewItem &option,
                 const QModelIndex &index) const override {
    auto size = QStyledItemDelegate::sizeHint(option, index);
    size.rwidth() += option.fontMetrics.horizontalAdvance(QLatin1Char('0'));
    return size;
  }

protected:
  void initStyleOption(QStyleOptionViewItem *option,
                       const QModelIndex &index) const override {
    QStyledItemDelegate::initStyleOption(option, index);
    auto &theme = Theme::instance();
    if (index.column() == Step) {
      option->palette.setColor(QPalette::Text, theme.chrome("SecondaryText"));
      return;
    }
    option->font = theme.codeFont();
    option->fontMetrics = QFontMetrics(option->font);
    if (index.column() == Opcode)
      option->palette.setColor(QPalette::Text,
                               theme.color(ColorRole::ListingMnemonic));
  }
};

/// A table of operations, which both IR pages are.
void setUpOperations(QTreeWidget &tree, const QString &name, int columns,
                     int stretched) {
  using namespace ::neverd::limits::gui_config;
  tree.setObjectName(name);
  tree.setColumnCount(columns);
  tree.setItemDelegate(new OperationDelegate(&tree));
  tree.setIconSize(
      QSize(kWorkbenchStyleSmallIconSize, kWorkbenchStyleSmallIconSize));
  tree.setAlternatingRowColors(true);
  tree.setUniformRowHeights(true);
  tree.setEditTriggers(QAbstractItemView::NoEditTriggers);
  tree.setSelectionMode(QAbstractItemView::SingleSelection);
  tree.setSelectionBehavior(QAbstractItemView::SelectRows);
  tree.setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
  tree.header()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  tree.header()->setStretchLastSection(false);
  tree.header()->setSectionResizeMode(QHeaderView::ResizeToContents);
  tree.header()->setSectionResizeMode(stretched, QHeaderView::Stretch);
}

/// What a table says where it has no rows: one line across it.
void showNotice(QTreeWidget &tree, const QString &text) {
  tree.clear();
  tree.setRootIsDecorated(false);
  if (text.isEmpty())
    return;
  auto *item = new QTreeWidgetItem(&tree, {text});
  item->setFirstColumnSpanned(true);
  item->setFlags(Qt::ItemIsEnabled);
}

QString operandText(const QJsonValue &value) {
  if (!value.isObject())
    return {};
  const auto operand = value.toObject();
  if (const auto name = operand.value("name").toString(); !name.isEmpty())
    return name;
  const auto space = operand.value("space").toString();
  const auto offset = operand.value("offset").toString();
  if (space == QLatin1String("constant"))
    return offset;
  return QStringLiteral("%1[%2]").arg(
      space == QLatin1String("temporary") ? QStringLiteral("tmp") : space,
      offset);
}

QString operandDetails(const QJsonValue &value) {
  if (!value.isObject())
    return {};
  const auto operand = value.toObject();
  const auto storage = QStringLiteral("%1[%2] · %3 B")
                           .arg(operand.value("space").toString(),
                                operand.value("offset").toString())
                           .arg(operand.value("size").toInt());
  const auto name = operand.value("name").toString();
  return name.isEmpty() ? storage : name + QStringLiteral(" · ") + storage;
}

QString assembly(const QJsonObject &row) {
  return (row.value("mnemonic").toString() + QLatin1Char(' ') +
          row.value("op_str").toString())
      .trimmed();
}

/// The number of the block a MedIR block row opens ("block_3:"), or -1.
int blockOf(const QString &line) {
  const auto text = line.trimmed();
  if (!text.startsWith(QLatin1String("block_")))
    return -1;
  const auto end = text.indexOf(QLatin1Char(':'));
  bool ok = false;
  const int block = text.mid(6, end < 0 ? -1 : end - 6).toInt(&ok);
  return ok ? block : -1;
}

/// The page the user last left an inspector on; the explanation at first.
InstructionInspectorDialog::Page savedPage() {
  using Page = InstructionInspectorDialog::Page;
  const auto value = QSettings().value(PageKey).toInt();
  return value >= 0 && value <= static_cast<int>(Page::Json)
             ? static_cast<Page>(value)
             : Page::Explanation;
}
} // namespace

bool InstructionInspectorDialog::liftsInstructions(const Session &session) {
  return session.format() != QLatin1String("EVM") &&
         session.architecture().compare(QLatin1String("sbf"),
                                        Qt::CaseInsensitive) != 0;
}

InstructionInspectorDialog::InstructionInspectorDialog(Session &session,
                                                       DisassemblyView &source,
                                                       std::optional<Page> page)
    : QDialog(&source), session_(session), source_(source),
      instruction_(new QLabel(this)), details_(new QLabel(this)),
      tabs_(new QTabWidget(this)), explanation_(new QTextBrowser(tabs_)),
      operations_(new QTreeWidget(tabs_)),
      medOperations_(new QTreeWidget(tabs_)), json_(new QPlainTextEdit(tabs_)),
      follow_(new QCheckBox(this)), copy_(new QPushButton(this)),
      copyJson_(new QPushButton(this)), medReads_(new QObject(this)) {
  setObjectName(QStringLiteral("instructionInspectorDialog"));
  setWindowIcon(icon(QStringLiteral("ir")));
  resize(fontMetrics().averageCharWidth() *
             limits::gui::kInstructionInspectorWidthCharacters,
         fontMetrics().height() *
             limits::gui::kInstructionInspectorHeightLines);
  auto *layout = new QVBoxLayout(this);
  using namespace ::neverd::limits::gui_config;
  const auto margin = kLoadQuestionDialogMargin;
  layout->setContentsMargins(margin, margin, margin, margin);
  layout->setSpacing(kLoadQuestionDialogGroupSpacing);
  auto *heading = new QVBoxLayout;
  heading->setSpacing(kLoadQuestionDialogLineSpacing);
  instruction_->setObjectName(QStringLiteral("instructionInspectorHeading"));
  details_->setProperty("statusLine", true);
  for (auto *label : {instruction_, details_}) {
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                   Qt::TextSelectableByKeyboard);
    label->setWordWrap(true);
    heading->addWidget(label);
  }
  layout->addLayout(heading);
  tabs_->setObjectName(QStringLiteral("instructionInspectorTabs"));
  explanation_->setObjectName(QStringLiteral("instructionExplanation"));
  explanation_->setOpenLinks(false);
  explanation_->setOpenExternalLinks(false);
  setUpOperations(*operations_, QStringLiteral("instructionLowIR"),
                  SourceAddress + 1, Inputs);
  operations_->setColumnHidden(SourceAddress, true);
  setUpOperations(*medOperations_, QStringLiteral("instructionMedIR"),
                  MedBlock + 1, MedInputs);
  medOperations_->setColumnHidden(MedBlock, true);
  json_->setObjectName(QStringLiteral("instructionInspectorJson"));
  json_->setReadOnly(true);
  json_->setTabChangesFocus(true);
  json_->setLineWrapMode(QPlainTextEdit::NoWrap);
  // The tabs are in the order of Page.
  tabs_->addTab(explanation_, icon("help"), QString());
  tabs_->addTab(operations_, icon("ir_low"), QString());
  tabs_->addTab(medOperations_, icon("ir_med"), QString());
  tabs_->addTab(json_, icon("pseudocode"), QStringLiteral("JSON"));
  // Under the LowIR and MedIR pages, what the operation selected does.
  irHelp_ = new IRHelpView(session_, this);
  irHelp_->setObjectName(QStringLiteral("instructionIRExplanation"));
  irHelp_->hide();
  auto *body = new QSplitter(Qt::Vertical, this);
  body->setObjectName(QStringLiteral("instructionInspectorBody"));
  body->setChildrenCollapsible(false);
  body->addWidget(tabs_);
  body->addWidget(irHelp_);
  // The tab bar and table header already occupy part of the upper half.
  // Give the first paragraph below them room even in a compact inspector.
  body->setStretchFactor(0, 1);
  body->setStretchFactor(1, 1);
  layout->addWidget(body, 1);
  follow_->setObjectName(QStringLiteral("instructionInspectorFollow"));
  follow_->setChecked(true);
  copy_->setObjectName(QStringLiteral("copyInstructionInspector"));
  copyJson_->setObjectName(QStringLiteral("copyInstructionIR"));
  styleCommandButton(*copy_, QStringLiteral("copy"));
  styleCommandButton(*copyJson_, QStringLiteral("copy"));
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
  buttons->addButton(copy_, QDialogButtonBox::ActionRole);
  buttons->addButton(copyJson_, QDialogButtonBox::ActionRole);
  connect(copy_, &QPushButton::clicked, this, [this] {
    QApplication::clipboard()->setText(
        tabs_->currentWidget() == explanation_ ? document_.plain : medText());
  });
  connect(copyJson_, &QPushButton::clicked, this,
          [this] { QApplication::clipboard()->setText(reportJson()); });
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  leaveWithoutDefaultButton(*this);
  showAsMainAction(*buttons->button(QDialogButtonBox::Close));
  auto *footer = new QHBoxLayout;
  footer->addWidget(follow_, 1);
  footer->addWidget(buttons);
  layout->addLayout(footer);

  applyStyle();
  connect(&Theme::instance(), &Theme::changed, this,
          &InstructionInspectorDialog::applyStyle);
  tabs_->setCurrentIndex(static_cast<int>(page.value_or(savedPage())));
  retranslate();
  connect(tabs_, &QTabWidget::currentChanged, this,
          &InstructionInspectorDialog::pageChanged);
  for (auto *table : {operations_, medOperations_})
    connect(table, &QTreeWidget::currentItemChanged, this,
            [this] { explainOperation(); });
  connect(irHelp_, &IRHelpView::entryActivated, this,
          &InstructionInspectorDialog::openIRReference);
  connect(follow_, &QCheckBox::toggled, this, [this] { refresh(); });
  const auto follow = [this](const auto *sender, auto signal) {
    followed_ << connect(sender, signal, this, [this] { refresh(); });
  };
  follow(&source, &DisassemblyView::locationChanged);
  follow(&source, &DisassemblyView::graphModeChanged);
  follow(source.listing(), &ListingView::cursorChanged);
  follow(&session.queries(), &QueryService::contextChanged);
  follow(&session, &Session::stateChanged);
  explainOperation();
  refresh();
}

InstructionInspectorDialog::~InstructionInspectorDialog() {
  // The query service tells its listeners when the reads of a destroyed owner
  // are given up, and a widget is that owner as its destruction begins, after
  // the members of this class are gone. Nothing is left to show by then.
  for (const auto &connection : followed_)
    QObject::disconnect(connection);
}

void InstructionInspectorDialog::retranslate() {
  setWindowTitle(tr("Instruction inspector"));
  follow_->setText(tr("Follow the selected instruction"));
  copy_->setText(tr("Copy"));
  copyJson_->setText(tr("Copy JSON"));
  tabs_->setTabText(static_cast<int>(Page::Explanation), tr("Explanation"));
  explanation_->setAccessibleName(tr("Instruction explanation"));
  operations_->setHeaderLabels({tr("Step"), tr("Operation"), tr("Output"),
                                tr("Inputs"), tr("Source address")});
  operations_->setAccessibleName(tr("LowIR operations"));
  medOperations_->setHeaderLabels({tr("LowIR step"), tr("Operation"),
                                   tr("Output"), tr("Inputs"), tr("Block")});
  medOperations_->setAccessibleName(tr("MedIR operations"));
  json_->setAccessibleName(QStringLiteral("JSON"));
  showHeading();
  renderLow();
  renderMed();
}

void InstructionInspectorDialog::changeEvent(QEvent *event) {
  QDialog::changeEvent(event);
  if (event->type() != QEvent::LanguageChange)
    return;
  retranslate();
  // The reference is written in every language, so the entry is asked for
  // again in the new one; that waits until every widget has been told of it
  // and the language is saved.
  const QPointer<InstructionInspectorDialog> self(this);
  QMetaObject::invokeMethod(
      this,
      [self] {
        if (self)
          self->refresh(/*force=*/true);
      },
      Qt::QueuedConnection);
}

void InstructionInspectorDialog::applyStyle() {
  auto &theme = Theme::instance();
  auto font = theme.codeFont();
  json_->setFont(font);
  font.setWeight(QFont::DemiBold);
  instruction_->setFont(font);
  operations_->doItemsLayout();
  medOperations_->doItemsLayout();
  // The explanation is rich text, so its look comes from a style sheet of the
  // workbench's colors and the disassembly font, not from fixed values; the IR
  // explanation under the tables has the same look.
  IRHelpView::styleDocument(*explanation_->document());
  if (document_.found)
    renderHelp();
}

InstructionInspectorDialog::Target
InstructionInspectorDialog::liveTarget() const {
  Target target;
  if (!session_.loaded())
    return target;
  target.instruction = source_.currentInstruction();
  if (target.instruction.empty() || !source_.onInstruction())
    return target;
  target.pc = source_.currentAddress();
  target.entry = source_.currentFunction();
  return target;
}

void InstructionInspectorDialog::refresh(bool force) {
  // Unchecking "follow" keeps the instruction on the pages while the cursor
  // moves on.
  const bool following = follow_->isChecked();
  if (following)
    pinned_.reset();
  if (pinned_) {
    shown_ = *pinned_;
  } else {
    shown_ = liveTarget();
    if (!following && !shown_.instruction.empty())
      pinned_ = shown_;
  }
  const auto revision = session_.revision();
  showHeading();
  refreshHelp(force);
  refreshLow(revision);
  refreshMed(revision);
  showJson();
  updateButtons();
}

void InstructionInspectorDialog::showHeading() {
  instruction_->setText(shown_.instruction.text.simplified());
}

void InstructionInspectorDialog::pageChanged(int index) {
  QSettings().setValue(PageKey, index);
  // The MedIR of a function is read when its page first shows.
  refresh();
  explainOperation();
}

void InstructionInspectorDialog::explainOperation() {
  const auto *page = tabs_->currentWidget();
  const bool lowPage = page == operations_;
  irHelp_->setVisible(lowPage || page == medOperations_);
  if (!irHelp_->isVisibleTo(this))
    return;
  const auto *item = (lowPage ? operations_ : medOperations_)->currentItem();
  // Both pages keep the opcode in the same column.
  const auto opcode =
      item ? item->data(Opcode, OperationRole).toString() : QString();
  if (opcode.isEmpty()) {
    irHelp_->showHint();
    return;
  }
  irHelp_->showEntry(opcode, item->data(Opcode, RowRole).value<IRHelpRow>());
}

void InstructionInspectorDialog::openIRReference(const QString &name) {
  auto *dialog = new IRReferenceDialog(session_, &source_, name);
  showModelessDialog(dialog, &source_, &session_);
}

void InstructionInspectorDialog::updateButtons() {
  const auto *page = tabs_->currentWidget();
  const bool explains = page == explanation_;
  const bool listsMed = page == medOperations_;
  copy_->setVisible(explains || listsMed);
  copy_->setEnabled(explains ? document_.found : !medText().isEmpty());
  copyJson_->setVisible(page == operations_ || page == json_);
  copyJson_->setEnabled(!report_.isEmpty());
}

std::optional<InstructionInspectorDialog::Notice>
InstructionInspectorDialog::unreadable(const Target &target) const {
  if (target.instruction.empty() || !session_.loaded())
    return Notice::NoInstruction;
  if (!liftsInstructions(session_))
    return Notice::NotNative;
  if (!target.entry || !target.pc)
    return Notice::NotInFunction;
  if (!session_.reportsInstructionIR())
    return Notice::NoEngineSupport;
  return std::nullopt;
}

QString InstructionInspectorDialog::noticeText(const Status &status) const {
  switch (status.notice) {
  case Notice::None:
    return {};
  case Notice::NoInstruction:
    return tr("Select an instruction in the disassembly.");
  case Notice::Loading:
    return tr("Loading…");
  case Notice::NotInFunction:
    return tr("This instruction is not in a function, so it has no LowIR or "
              "MedIR.");
  case Notice::NotNative:
    return tr("LowIR and MedIR are not available for this kind of program.");
  case Notice::NoEngineSupport:
    return tr("This engine does not link IR operations to instructions.");
  case Notice::NoMedOperations:
    return tr("No MedIR operation is linked to this instruction; optimization "
              "may have removed it.");
  case Notice::TooLarge:
    return tr("This function's MedIR has %1 lines, more than is read here. "
              "Open it with Generate MedIR.")
        .arg(locale().toString(status.lines));
  case Notice::Failed:
    return status.detail;
  }
  return {};
}

// ===--------------------------------------------------------------------===//
// Explanation
// ===--------------------------------------------------------------------===//

void InstructionInspectorDialog::refreshHelp(bool force) {
  if (!session_.loaded() || !session_.reportsInstructionHelp()) {
    ++helpGeneration_;
    helpMnemonic_.clear();
    showHelpMessage(
        tr("This engine does not provide the instruction reference."));
    return;
  }
  if (shown_.instruction.empty()) {
    ++helpGeneration_;
    helpMnemonic_.clear();
    showHelpMessage(tr("Select an instruction in the disassembly."));
    return;
  }
  const auto mnemonic = shown_.instruction.mnemonic;
  const auto architecture = session_.architecture();
  const auto language = currentLanguage();
  if (helpGeneration_ && !force && mnemonic == helpMnemonic_ &&
      architecture == helpArchitecture_ && language == helpLanguage_)
    return;
  const auto generation = ++helpGeneration_;
  helpMnemonic_ = mnemonic;
  helpArchitecture_ = architecture;
  helpLanguage_ = language;
  session_.read(
      QStringLiteral("instruction_help"),
      {{"architecture", architecture},
       {"mnemonic", mnemonic},
       {"language", language}},
      this,
      [this, generation](const QJsonObject &reply) {
        if (generation == helpGeneration_)
          presentHelp(reply);
      },
      [this, generation](const QString &, const QString &message) {
        if (generation == helpGeneration_)
          showHelpMessage(tr("Could not load the instruction reference: %1")
                              .arg(workerDiagnostic(message)));
      });
}

void InstructionInspectorDialog::presentHelp(const QJsonObject &reply) {
  if (reply.value(QLatin1String("schema_version")).toInt() != 1) {
    showHelpMessage(
        tr("The engine returned an invalid instruction reference reply."));
    return;
  }
  document_ = presentInstructionHelp(reply);
  renderHelp();
}

void InstructionInspectorDialog::renderHelp() {
  if (!document_.found) {
    const auto message = document_.message;
    showHelpMessage(message.isEmpty()
                        ? tr("The instruction reference has no entry for this "
                             "instruction.")
                        : message);
    return;
  }
  explanation_->setHtml(document_.html);
  explanation_->moveCursor(QTextCursor::Start);
  updateButtons();
}

void InstructionInspectorDialog::showHelpMessage(const QString &text) {
  document_ = {};
  explanation_->setPlainText(text);
  updateButtons();
}

// ===--------------------------------------------------------------------===//
// LowIR
// ===--------------------------------------------------------------------===//

void InstructionInspectorDialog::refreshLow(const QString &revision) {
  const auto reason = unreadable(shown_);
  const auto entry = reason ? std::nullopt : shown_.entry;
  const auto pc = reason ? std::nullopt : shown_.pc;
  if (lowGeneration_ && lowReason_ == reason && lowEntry_ == entry &&
      lowPc_ == pc && lowRevision_ == revision)
    return;
  const auto generation = ++lowGeneration_;
  lowReason_ = reason;
  lowEntry_ = entry;
  lowPc_ = pc;
  lowRevision_ = revision;
  session_.cancelAnalysisReads(this, /*finishRunning=*/true);
  report_ = {};
  json_->clear();
  low_ = {reason.value_or(Notice::Loading), {}, 0};
  renderLow();
  if (reason)
    return;
  session_.read(
      QStringLiteral("instruction_ir"),
      {{"address", hexAddress(*entry)}, {"instruction", hexAddress(*pc)}}, this,
      [this, generation](const QJsonObject &report) {
        if (generation == lowGeneration_ && session_.revision() == lowRevision_)
          presentReport(report);
      },
      [this, generation](const QString &, const QString &message) {
        if (generation != lowGeneration_ || session_.revision() != lowRevision_)
          return;
        low_ = {Notice::Failed, workerDiagnostic(message), 0};
        renderLow();
        updateButtons();
      });
}

void InstructionInspectorDialog::presentReport(const QJsonObject &report) {
  const auto occurrences = report.value("occurrences").toArray();
  if (report.value("schema_version").toInt() != 1 || occurrences.isEmpty()) {
    low_ = {Notice::Failed,
            tr("The engine returned an invalid instruction report."), 0};
    renderLow();
    updateButtons();
    return;
  }
  report_ = report;
  low_ = {};
  renderLow();
  showJson();
  updateButtons();
}

void InstructionInspectorDialog::renderLow() {
  // The table is rebuilt in one go; the explanation under it follows the row
  // selected once it has been.
  const QSignalBlocker quiet(operations_);
  const auto explain = qScopeGuard([this] { explainOperation(); });
  if (!report_.isEmpty()) {
    renderReport();
    return;
  }
  operations_->setColumnHidden(SourceAddress, true);
  showNotice(*operations_, noticeText(low_));
  tabs_->setTabText(static_cast<int>(Page::LowIR), tr("LowIR"));
  details_->setText(shown_.pc ? hexAddress(*shown_.pc) : QString());
}

void InstructionInspectorDialog::renderReport() {
  const auto occurrences = report_.value("occurrences").toArray();
  const auto first = occurrences.first().toObject();
  const auto address = report_.value("address").toString();
  const bool grouped = occurrences.size() > 1;
  operations_->clear();
  operations_->setRootIsDecorated(grouped);
  const auto bytes =
      QByteArray::fromHex(first.value("bytes").toString().toLatin1());
  auto function = report_.value("function").toString();
  if (source_.listing()->currentFunction() == lowEntry_) {
    const auto name = source_.listing()->currentFunctionName();
    if (!name.isEmpty())
      function = QStringLiteral("%1 (%2)").arg(name, function);
  }
  QStringList context{address, QString::fromLatin1(bytes.toHex(' ').toUpper()),
                      report_.value("architecture").toString(),
                      tr("Function %1").arg(function)};
  if (!report_.value("lift_complete").toBool())
    context << tr("Incomplete function lift");
  if (report_.value("analysis_only").toBool())
    context << tr("Analysis only");
  const auto separator = QStringLiteral("  ·  ");
  const auto operationIcon = icon(QStringLiteral("ir_low"));
  qsizetype count = 0;
  bool showSource = false;
  for (const auto &value : occurrences) {
    const auto row = value.toObject();
    QStringList heading{tr("Block %1").arg(row.value("block").toInt())};
    const auto mode = row.value("mode").toString();
    if (mode != QLatin1String("default"))
      heading << mode;
    if (grouped)
      heading << assembly(row);
    if (const auto slot = row.value("delay_slot").toObject(); !slot.isEmpty())
      heading << tr("Unit %1 · delay slot %2")
                     .arg(row.value("unit_address").toString(),
                          slot.value("addr").toString());
    auto *group = operations_->invisibleRootItem();
    if (grouped) {
      group = new QTreeWidgetItem(group, {heading.join(separator)});
      group->setFirstColumnSpanned(true);
      group->setIcon(Step, operationIcon);
    } else {
      context.append(heading);
    }
    const auto ops = row.value("operations").toArray();
    count += ops.size();
    if (ops.isEmpty()) {
      auto *empty = new QTreeWidgetItem(group, {tr("No LowIR operations")});
      empty->setFirstColumnSpanned(true);
    }
    for (const auto &item : ops) {
      const auto op = item.toObject();
      QStringList inputs, inputDetails;
      for (const auto &input : op.value("inputs").toArray()) {
        inputs << operandText(input);
        inputDetails << operandDetails(input);
      }
      QStringList opcode{op.value("opcode").toString()};
      for (const char *key : {"intrinsic", "ordering", "address_space"})
        if (op.contains(key))
          opcode << op.value(key).toString();
      // The reference explains the operation for these operands, whose
      // sizes the report gives.
      IRHelpRow operands;
      operands.output = operandText(op.value("output"));
      operands.sizes << op.value("output").toObject().value("size").toInt();
      for (const auto &input : op.value("inputs").toArray()) {
        operands.inputs << operandText(input);
        operands.sizes << input.toObject().value("size").toInt();
      }
      const auto source = op.value("addr").toString();
      showSource |= source != address;
      auto *line = new QTreeWidgetItem(
          group,
          {QString::number(op.value("sequence").toInteger()),
           opcode.join(QLatin1Char(' ')), operandText(op.value("output")),
           inputs.join(QStringLiteral(", ")), source});
      line->setIcon(Step, operationIcon);
      line->setData(Opcode, OperationRole, op.value("opcode").toString());
      line->setData(Opcode, RowRole, QVariant::fromValue(operands));
      line->setToolTip(Output, operandDetails(op.value("output")));
      line->setToolTip(Inputs, inputDetails.join(QLatin1Char('\n')));
      for (int column : {Output, Inputs})
        line->setData(column, Qt::AccessibleDescriptionRole,
                      line->toolTip(column));
    }
    if (grouped)
      group->setExpanded(true);
  }
  operations_->setColumnHidden(SourceAddress, !showSource);
  // Something is explained as the page opens.
  if (auto *first = firstOperation(*operations_))
    operations_->setCurrentItem(first);
  details_->setText(context.join(separator));
  tabs_->setTabText(
      static_cast<int>(Page::LowIR),
      QStringLiteral("%1 (%2)").arg(tr("LowIR"), locale().toString(count)));
}

QString InstructionInspectorDialog::reportJson() const {
  return QString::fromUtf8(QJsonDocument(report_).toJson());
}

void InstructionInspectorDialog::showJson() {
  if (tabs_->currentWidget() == json_ && !report_.isEmpty() &&
      json_->document()->isEmpty())
    json_->setPlainText(reportJson());
}

// ===--------------------------------------------------------------------===//
// MedIR
// ===--------------------------------------------------------------------===//

void InstructionInspectorDialog::refreshMed(const QString &revision) {
  const auto reason = unreadable(shown_);
  const auto entry = reason ? std::nullopt : shown_.entry;
  if (med_.entry != entry || (entry && med_.revision != revision) ||
      (reason && medStatus_.notice != *reason)) {
    // The reads of the function left are of no use any more.
    ++medGeneration_;
    session_.cancelAnalysisReads(medReads_, /*finishRunning=*/true);
    med_ = {};
    med_.entry = entry;
    med_.revision = revision;
    medStatus_ = {reason.value_or(Notice::None), {}, 0};
  }
  if (!reason && !med_.started && tabs_->currentWidget() == medOperations_)
    startMed();
  renderMed();
}

void InstructionInspectorDialog::startMed() {
  med_.started = true;
  med_.block = -1;
  med_.operations.clear();
  medStatus_ = {Notice::Loading, {}, 0};
  readMedPage(*med_.entry, 0, ++medGeneration_);
}

void InstructionInspectorDialog::readMedPage(Address entry, int offset,
                                             quint64 generation) {
  // The page the MedIR window asks for, so that where it has read one the
  // inspector has it too.
  const QJsonObject payload{
      {"address", hexAddress(entry)},
      {"representation", "med"},
      {"source_options", QJsonObject()},
      {"offset", offset},
      {"limit", ::neverd::limits::gui::kCodeViewPageLines}};
  session_.read(
      QStringLiteral("decompile"), payload, medReads_,
      [this, generation, offset](const QJsonObject &page) {
        if (generation == medGeneration_ &&
            session_.revision() == med_.revision)
          takeMedPage(page, offset, generation);
      },
      [this, generation](const QString &, const QString &message) {
        if (generation == medGeneration_ &&
            session_.revision() == med_.revision)
          finishMed({Notice::Failed, workerDiagnostic(message), 0});
      });
}

void InstructionInspectorDialog::takeMedPage(const QJsonObject &page,
                                             int offset, quint64 generation) {
  // A page says whether the engine ties its rows to instructions at all; the
  // programs it cannot lift and the engines of an earlier version say not.
  if (page.value("mapping_status").toString() !=
      QLatin1String("instruction_anchors")) {
    finishMed({Notice::NoEngineSupport, {}, 0});
    return;
  }
  const auto total = page.value("total_lines").toInteger();
  if (offset == 0 &&
      total > ::neverd::limits::gui::kInstructionInspectorMedLines) {
    finishMed({Notice::TooLarge, {}, total});
    return;
  }
  const auto rows = page.value("rows").toArray();
  QString text = page.value("text").toString();
  if (text.endsWith(QLatin1Char('\n')))
    text.chop(1);
  const auto lines = text.split(QLatin1Char('\n'));
  if (!rows.isEmpty() && lines.size() != rows.size()) {
    finishMed({Notice::Failed,
               tr("The engine returned an invalid instruction report."), 0});
    return;
  }
  for (qsizetype index = 0; index < rows.size(); ++index) {
    const auto row = rows.at(index).toObject();
    const auto kind = row.value("kind").toString();
    if (kind == QLatin1String("block")) {
      med_.block = blockOf(lines.at(index));
      continue;
    }
    // The operations the optimizer made up, and the phis, descend from no
    // instruction and carry no address.
    const auto addresses = row.value("addresses").toArray();
    if (kind != QLatin1String("operation") || addresses.isEmpty())
      continue;
    const auto pc = addressValue(addresses.first());
    if (!pc)
      continue;
    MedOperation operation;
    operation.block = med_.block;
    operation.origin = row.value("origin_seq").toInt(-1);
    operation.text = lines.at(index).trimmed();
    // "OPCODE[ output =][ input…][ ; note]", the words of which hold no
    // space.
    auto body = operation.text;
    if (const auto note = body.indexOf(QLatin1Char(';')); note >= 0) {
      operation.note = body.mid(note + 1).trimmed();
      body = body.left(note);
    }
    const auto words = body.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (words.isEmpty()) {
      operation.opcode = operation.text;
    } else {
      operation.opcode = words.first();
      qsizetype input = 1;
      if (words.size() >= 3 && words.at(2) == QLatin1String("=")) {
        operation.output = words.at(1);
        input = 3;
      }
      operation.arguments = words.mid(input);
      operation.inputs = operation.arguments.join(QStringLiteral(", "));
    }
    med_.operations[*pc].append(std::move(operation));
  }
  const auto next = page.value("next_offset");
  if (!rows.isEmpty() && next.isDouble() && next.toInt() > offset) {
    readMedPage(*med_.entry, next.toInt(), generation);
    return;
  }
  finishMed({});
}

void InstructionInspectorDialog::finishMed(const Status &status) {
  medStatus_ = status;
  renderMed();
  updateButtons();
}

void InstructionInspectorDialog::renderMed() {
  // As for LowIR, the table is rebuilt in one go, and the row the user
  // selected stays selected while the operations are the same.
  const QSignalBlocker quiet(medOperations_);
  const auto explain = qScopeGuard([this] { explainOperation(); });
  tabs_->setTabText(static_cast<int>(Page::MedIR), tr("MedIR"));
  // Not read yet: the page is not showing.
  if (medStatus_.notice == Notice::None && !med_.started) {
    medShown_.clear();
    showNotice(*medOperations_, {});
    return;
  }
  auto status = medStatus_;
  QVector<MedOperation> operations;
  if (status.notice == Notice::None) {
    operations = med_.operations.value(shown_.pc.value_or(0));
    if (operations.isEmpty())
      status.notice = Notice::NoMedOperations;
  }
  medOperations_->setColumnHidden(MedBlock, true);
  if (status.notice != Notice::None) {
    medShown_.clear();
    showNotice(*medOperations_, noticeText(status));
    return;
  }
  const auto previous =
      medOperations_->indexOfTopLevelItem(medOperations_->currentItem());
  medOperations_->clear();
  medOperations_->setRootIsDecorated(false);
  const auto operationIcon = icon(QStringLiteral("ir_med"));
  bool showBlock = false;
  for (const auto &operation : operations) {
    showBlock |= operation.block != operations.first().block;
    QString opcode = operation.opcode;
    if (!operation.note.isEmpty())
      opcode += QStringLiteral(" · ") + operation.note;
    auto *line = new QTreeWidgetItem(
        medOperations_,
        {operation.origin >= 0 ? QString::number(operation.origin) : QString(),
         opcode, operation.output, operation.inputs,
         operation.block >= 0 ? QString::number(operation.block) : QString()});
    line->setIcon(MedStep, operationIcon);
    // The reference explains the operation for these operands, which the
    // MedIR text gives without sizes.
    IRHelpRow operands;
    operands.output = operation.output;
    operands.inputs = operation.arguments;
    line->setData(MedOpcode, OperationRole, operation.opcode);
    line->setData(MedOpcode, RowRole, QVariant::fromValue(operands));
  }
  medOperations_->setColumnHidden(MedBlock, !showBlock);
  QStringList texts;
  for (const auto &operation : operations)
    texts << operation.text;
  const auto shown = texts.join(QLatin1Char('\n'));
  auto *selected = shown == medShown_ && previous >= 0 &&
                           previous < medOperations_->topLevelItemCount()
                       ? medOperations_->topLevelItem(previous)
                       : firstOperation(*medOperations_);
  medShown_ = shown;
  if (selected)
    medOperations_->setCurrentItem(selected);
  tabs_->setTabText(static_cast<int>(Page::MedIR),
                    QStringLiteral("%1 (%2)").arg(
                        tr("MedIR"), locale().toString(operations.size())));
}

QString InstructionInspectorDialog::medText() const {
  if (medStatus_.notice != Notice::None || !med_.started || !shown_.pc)
    return {};
  QStringList lines;
  for (const auto &operation : med_.operations.value(*shown_.pc))
    lines << operation.text;
  return lines.isEmpty() ? QString()
                         : lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}
} // namespace neverd::gui
