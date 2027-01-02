//===- SymbolTablePromptDialog.cpp - Load an image's symbols --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The question shows the table and the first names it holds, so planted
/// names can be told before they load; the tooltip lists them one a line.
//===----------------------------------------------------------------------===//

#include "SymbolTablePromptDialog.h"

#include "BidiText.h"

#include <QJsonArray>
#include <QStringList>

namespace neverd::gui {

SymbolTablePromptDialog::SymbolTablePromptDialog(const QJsonObject &reference,
                                                 QWidget *parent)
    : LoadQuestionDialog(QStringLiteral("symbolTablePrompt"),
                         textFor(reference), parent) {}

LoadQuestionDialog::Text
SymbolTablePromptDialog::textFor(const QJsonObject &reference) {
  Text text;
  text.glyph = QStringLiteral("names");
  text.title = tr("Symbol table found");
  text.question = tr("Load the symbol table?");
  text.yesText = tr("Load table");
  text.noText = tr("Skip table");
  QStringList names;
  for (const auto &name : reference.value("names").toArray())
    names << name.toString();
  const QString table = reference.value("table").toString();
  // Keep the complete table name with the question. Only the samples can
  // run out of room; their ellipsis should not lose a closing parenthesis.
  text.question += QLatin1Char(' ') + tr("(%1)").arg(leftToRight(table));
  text.detail = names.join(QStringLiteral(", "));
  text.detailName = QStringLiteral("names");
  text.elide = Qt::ElideRight;
  if (!names.isEmpty())
    text.detailToolTip = names.join(u'\n');
  return text;
}

} // namespace neverd::gui
