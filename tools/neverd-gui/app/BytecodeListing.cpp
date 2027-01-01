//===- BytecodeListing.cpp - Original VM instructions ---------------------===//
//
//                         NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Display the reader's instructions in order. A PC belongs only to this
/// method, prototype or code object; it must not enter native navigation.
//===----------------------------------------------------------------------===//

#include "CodeView.h"
#include "ListingView.h"
#include "WorkerCodes.h"

#include <QJsonArray>
#include <algorithm>

namespace neverd::gui {
namespace {
using Role = ListingRole;

/// Keep a literal containing a newline on its one instruction row.
QString singleLine(QString text) {
  return text.replace(u'\r', QStringLiteral("\\r"))
      .replace(u'\n', QStringLiteral("\\n"))
      .replace(u'\t', QStringLiteral("\\t"));
}

QString word(qint64 value) {
  return QStringLiteral("0x%1").arg(value, 8, 16, QLatin1Char('0'));
}

StyledLine displayInstruction(const QJsonObject &row, int mnemonicWidth,
                              qint64 nextPc) {
  StyledLine result;
  const auto append = [&](QString text, Role role) {
    if (text.isEmpty())
      return;
    if (!result.text.isEmpty())
      result.text += QLatin1Char(' ');
    result.spans.append(
        {int(result.text.size()), int(text.size()), int(role), {}});
    result.text += text;
  };

  const auto targets = row["successors"].toArray();
  const bool branch =
      targets.size() > 1 ||
      (targets.size() == 1 && targets.first().toInteger() != nextPc);
  const auto opcode = row["opcode"].toString();
  append(opcode, branch ? Role::FlowMnemonic : Role::Mnemonic);
  result.text = result.text.leftJustified(mnemonicWidth + 1);

  // Lua words include operands in the dialect's original encoding. Do not
  // reinterpret them as operands of another Lua VM or invent register names.
  if (row["word"].isDouble())
    append(word(row["word"].toInteger()), Role::OpcodeBytes);
  for (const auto &extra : row["auxiliary_words"].toArray())
    append(word(extra.toInteger()), Role::OpcodeBytes);

  if (row["pool_index"].isDouble())
    append(QStringLiteral("#%1").arg(row["pool_index"].toInteger()),
           Role::Number);
  if (row["local"].isDouble())
    append(QString::number(row["local"].toInteger()), Role::Register);
  for (const auto *field : {"increment", "operand"})
    if (row[field].isDouble())
      append(QString::number(row[field].toInteger()), Role::Number);
  const auto owner = row["owner"].toString();
  const auto name = row["name"].toString();
  if (!name.isEmpty() || !owner.isEmpty())
    append(singleLine(owner.isEmpty() || name.isEmpty() ? owner + name
                                                        : owner + u'.' + name),
           Role::CodeName);
  append(singleLine(row["descriptor"].toString()), Role::Keyword);
  const auto argument = row["argument"].toString();
  if (!argument.isEmpty() &&
      argument != QString::number(row["operand"].toInteger(-1)))
    append(singleLine(argument), Role::DataName);

  if (row["default_target"].isDouble()) {
    for (const auto &entry : row["cases"].toArray()) {
      const auto item = entry.toObject();
      append(QStringLiteral("%1:%2")
                 .arg(item["key"].toInteger())
                 .arg(item["target"].toInteger()),
             Role::Label);
    }
    append(QStringLiteral("default:%1").arg(row["default_target"].toInteger()),
           Role::Label);
  } else if (row["target"].isDouble()) {
    append(QStringLiteral("→ %1").arg(row["target"].toInteger()), Role::Label);
  } else if (branch) {
    QStringList values;
    for (const auto &target : targets)
      values << QString::number(target.toInteger());
    append(QStringLiteral("→ ") + values.join(QStringLiteral(", ")),
           Role::Label);
  }
  if (row["handler"].isDouble() && row["handler"] != row["target"])
    append(QStringLiteral("handler:%1").arg(row["handler"].toInteger()),
           Role::Label);
  if (result.spans.size() == 1)
    result.text = opcode;
  return result;
}
} // namespace

void ListingView::showOriginal(const CodeText &source) {
  clear();
  bytecodeColumns_ = 0;
  atStart_ = atEnd_ = true;
  // Raw rows share selection, search and scrolling with bytecode, but have
  // only a line number. Never create an address, PC, or operand for text.
  for (int i = 0; i < source.lineCount(); ++i) {
    auto &line = lines_.emplace_back();
    line.prefix = QString::number(i + 1);
    line.row.insert("original_line", i + 1);
    line.styled = source.sourceListingLine(i);
    bytecodeColumns_ = std::max(bytecodeColumns_, int(line.styled.text.size()));
  }
  updateMetrics();
  updateScrollBar();
  updateView();
  emit searchDocumentChanged();
  emit cursorChanged();
}

void ListingView::showBytecode(const QJsonArray &instructions) {
  clear();
  bytecodeColumns_ = 0;
  atStart_ = atEnd_ = true;
  int mnemonicWidth = 0;
  for (const auto &value : instructions)
    mnemonicWidth = std::max(mnemonicWidth,
                             int(value.toObject()["opcode"].toString().size()));
  for (qsizetype i = 0; i < instructions.size(); ++i) {
    auto &line = lines_.emplace_back();
    line.row = instructions.at(i).toObject();
    line.prefix = QStringLiteral("%1").arg(line.row["pc"].toInteger(), 4, 10,
                                           QLatin1Char('0'));
    const qint64 next =
        i + 1 < instructions.size()
            ? instructions.at(i + 1).toObject()["pc"].toInteger()
            : -1;
    line.styled = displayInstruction(line.row, mnemonicWidth, next);
    bytecodeColumns_ = std::max(bytecodeColumns_, int(line.styled.text.size()));
  }
  updateMetrics();
  updateScrollBar();
  updateView();
  emit searchDocumentChanged();
  emit cursorChanged();
}

int ListingView::bytecodeRowForPC(qint64 pc) const {
  // The reader supplies instructions in decode order. Multi-byte opcodes
  // and auxiliary words leave gaps, not additional jump destinations.
  const auto found = std::lower_bound(
      lines_.cbegin(), lines_.cend(), pc, [](const Line &line, qint64 value) {
        return line.row["pc"].toInteger(-1) < value;
      });
  return found != lines_.cend() && found->row["pc"].toInteger(-1) == pc
             ? int(found - lines_.cbegin())
             : -1;
}

void ListingView::setBytecodeCursor(int row, int column) {
  if (displaysBytecode() && row >= 0 && row < int(lines_.size()))
    moveCursor(row, column, false);
}
} // namespace neverd::gui
