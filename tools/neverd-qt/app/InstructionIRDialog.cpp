//===- InstructionIRDialog.cpp - Inspect instruction LowIR ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Present the worker's ordered LowIR operations at the selected native PC.
//===----------------------------------------------------------------------===//

#include "InstructionIRDialog.h"

#include "../Config.h"
#include "../ResourceLimits.h"
#include "DialogReturnKey.h"
#include "DisassemblyView.h"
#include "Icons.h"
#include "ListingView.h"
#include "Session.h"
#include "Theme.h"

#include <QApplication>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QEvent>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTextDocument>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace neverd::gui {
namespace {
enum Column { Step, Opcode, Output, Inputs, SourceAddress };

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
} // namespace

InstructionIRDialog::InstructionIRDialog(Session &session,
                                         DisassemblyView &source)
    : QDialog(&source), session_(session), source_(source),
      instruction_(new QLabel(this)), details_(new QLabel(this)),
      tabs_(new QTabWidget(this)), operations_(new QTreeWidget(tabs_)),
      json_(new QPlainTextEdit(tabs_)), copyJson_(new QPushButton(this)) {
  setObjectName(QStringLiteral("instructionIRDialog"));
  setWindowIcon(icon(QStringLiteral("ir_low")));
  resize(fontMetrics().averageCharWidth() *
             limits::gui::kInstructionIRWidthCharacters,
         fontMetrics().height() * limits::gui::kInstructionIRHeightLines);
  auto *layout = new QVBoxLayout(this);
  using namespace ::neverd::limits::gui_config;
  const auto margin = kLoadQuestionDialogMargin;
  layout->setContentsMargins(margin, margin, margin, margin);
  layout->setSpacing(kLoadQuestionDialogGroupSpacing);
  auto *heading = new QVBoxLayout;
  heading->setSpacing(kLoadQuestionDialogLineSpacing);
  instruction_->setObjectName(QStringLiteral("instructionIRHeading"));
  details_->setProperty("statusLine", true);
  for (auto *label : {instruction_, details_}) {
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                   Qt::TextSelectableByKeyboard);
    label->setWordWrap(true);
    heading->addWidget(label);
  }
  layout->addLayout(heading);
  operations_->setObjectName(QStringLiteral("instructionIROperations"));
  operations_->setColumnCount(SourceAddress + 1);
  operations_->setItemDelegate(new OperationDelegate(operations_));
  operations_->setIconSize(
      QSize(kWorkbenchStyleSmallIconSize, kWorkbenchStyleSmallIconSize));
  operations_->setAlternatingRowColors(true);
  operations_->setUniformRowHeights(true);
  operations_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  operations_->setSelectionMode(QAbstractItemView::SingleSelection);
  operations_->setSelectionBehavior(QAbstractItemView::SelectRows);
  operations_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
  operations_->header()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  operations_->header()->setStretchLastSection(false);
  operations_->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
  operations_->header()->setSectionResizeMode(Inputs, QHeaderView::Stretch);
  operations_->setColumnHidden(SourceAddress, true);
  json_->setReadOnly(true);
  json_->setTabChangesFocus(true);
  json_->setLineWrapMode(QPlainTextEdit::NoWrap);
  tabs_->addTab(operations_, QString());
  tabs_->addTab(json_, QStringLiteral("JSON"));
  layout->addWidget(tabs_, 1);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
  copyJson_->setObjectName(QStringLiteral("copyInstructionIR"));
  buttons->addButton(copyJson_, QDialogButtonBox::ActionRole);
  connect(copyJson_, &QPushButton::clicked, this,
          [this] { QApplication::clipboard()->setText(reportJson()); });
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  leaveWithoutDefaultButton(*this);
  showAsMainAction(*buttons->button(QDialogButtonBox::Close));
  layout->addWidget(buttons);
  const auto applyFont = [this] {
    auto font = Theme::instance().codeFont();
    json_->setFont(font);
    font.setWeight(QFont::DemiBold);
    instruction_->setFont(font);
    operations_->doItemsLayout();
  };
  applyFont();
  connect(&Theme::instance(), &Theme::changed, this, applyFont);
  connect(tabs_, &QTabWidget::currentChanged, this,
          &InstructionIRDialog::showJson);
  connect(&source, &DisassemblyView::locationChanged, this,
          &InstructionIRDialog::refresh);
  connect(&source, &DisassemblyView::graphModeChanged, this,
          &InstructionIRDialog::refresh);
  connect(source.listing(), &ListingView::cursorChanged, this,
          &InstructionIRDialog::refresh);
  connect(&session.queries(), &QueryService::contextChanged, this,
          &InstructionIRDialog::refresh);
  connect(&session, &Session::stateChanged, this,
          &InstructionIRDialog::refresh);
  retranslate();
  refresh();
}

void InstructionIRDialog::retranslate() {
  setWindowTitle(tr("Instruction LowIR"));
  copyJson_->setText(tr("Copy JSON"));
  operations_->setHeaderLabels({tr("Step"), tr("Operation"), tr("Output"),
                                tr("Inputs"), tr("Source address")});
  operations_->setAccessibleName(tr("Operations"));
  json_->setAccessibleName(QStringLiteral("JSON"));
  tabs_->setTabText(0, tr("Operations"));
  if (!report_.isEmpty())
    renderReport();
  else if (!pc_)
    instruction_->setText(tr("Select an instruction in the disassembly."));
}

void InstructionIRDialog::changeEvent(QEvent *event) {
  QDialog::changeEvent(event);
  if (event->type() == QEvent::LanguageChange)
    retranslate();
}

void InstructionIRDialog::refresh() {
  const auto entry = source_.currentFunction();
  const auto pc = session_.loaded() && session_.reportsInstructionIR() &&
                          entry && source_.onInstruction()
                      ? source_.currentAddress()
                      : std::nullopt;
  const auto revision = session_.revision();
  if (generation_ && entry_ == entry && pc_ == pc && revision_ == revision)
    return;
  const auto generation = ++generation_;
  entry_ = entry;
  pc_ = pc;
  revision_ = revision;
  session_.cancelAnalysisReads(this, /*finishRunning=*/true);
  operations_->clear();
  json_->clear();
  report_ = {};
  details_->clear();
  copyJson_->setEnabled(false);
  operations_->setColumnHidden(SourceAddress, true);
  tabs_->setTabText(0, tr("Operations"));
  if (!pc) {
    instruction_->setText(tr("Select an instruction in the disassembly."));
    return;
  }
  instruction_->setText(hexAddress(*pc));
  details_->setText(tr("Loading instruction LowIR…"));
  session_.read(
      QStringLiteral("instruction_ir"),
      {{"address", hexAddress(*entry)}, {"instruction", hexAddress(*pc)}}, this,
      [this, generation](const QJsonObject &report) {
        if (generation == generation_ && session_.revision() == revision_)
          present(report);
      },
      [this, generation](const QString &, const QString &message) {
        if (generation == generation_ && session_.revision() == revision_)
          details_->setText(message);
      });
}

void InstructionIRDialog::present(const QJsonObject &report) {
  const auto occurrences = report.value("occurrences").toArray();
  if (report.value("schema_version").toInt() != 1 || occurrences.isEmpty()) {
    details_->setText(tr("The engine returned an invalid instruction report."));
    return;
  }
  report_ = report;
  copyJson_->setEnabled(true);
  renderReport();
  showJson();
}

void InstructionIRDialog::renderReport() {
  const auto occurrences = report_.value("occurrences").toArray();
  const auto first = occurrences.first().toObject();
  const auto address = report_.value("address").toString();
  const bool grouped = occurrences.size() > 1;
  operations_->clear();
  operations_->setRootIsDecorated(grouped);
  instruction_->setText(assembly(first));
  const auto bytes =
      QByteArray::fromHex(first.value("bytes").toString().toLatin1());
  auto function = report_.value("function").toString();
  if (source_.listing()->currentFunction() == entry_) {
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
  const auto operationIcon = windowIcon();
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
      const auto source = op.value("addr").toString();
      showSource |= source != address;
      auto *line = new QTreeWidgetItem(
          group,
          {QString::number(op.value("sequence").toInteger()),
           opcode.join(QLatin1Char(' ')), operandText(op.value("output")),
           inputs.join(QStringLiteral(", ")), source});
      line->setIcon(Step, operationIcon);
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
  details_->setText(context.join(separator));
  tabs_->setTabText(0, QStringLiteral("%1 (%2)").arg(tr("Operations"),
                                                     locale().toString(count)));
}

QString InstructionIRDialog::reportJson() const {
  return QString::fromUtf8(QJsonDocument(report_).toJson());
}

void InstructionIRDialog::showJson() {
  if (tabs_->currentWidget() == json_ && !report_.isEmpty() &&
      json_->document()->isEmpty())
    json_->setPlainText(reportJson());
}
} // namespace neverd::gui
