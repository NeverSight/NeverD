//===- IRHelpText.h - The IR reference as text -------------------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Lay the engine's IR-reference reply (what a LowIR or MedIR operation does)
/// out as the document a reader sees and the text they copy. Every word in a
/// reply (headings, summaries, notes) is already in the reader's language,
/// written into the reference itself, so nothing here is translated by the
/// workbench and a reply reads the same here as in `neverd ir`.
///
/// The reader asks about a row of an IR table or window. The reply says what
/// the operation is; the row says what it is applied to, and the document
/// writes the operation's formula once with the row's own operands in it.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_IRHELPTEXT_H
#define NEVERD_GUI_APP_IRHELPTEXT_H

#include <QJsonObject>
#include <QList>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <optional>

namespace neverd::gui {

/// The operands of one row of a LowIR or MedIR table or window, as the row
/// shows them.
struct IRHelpRow {
  QString output;     ///< What the row writes; empty when it writes nothing.
  QStringList inputs; ///< What it reads, in order.
  /// The size in bytes of the output, then of each input, where the source
  /// gives them (the LowIR table does); empty where it does not.
  QList<int> sizes;

  bool operator==(const IRHelpRow &) const = default;
};

/// What the worker's `ir_help` payload came to.
struct IRHelpDocument {
  bool found = false; ///< The name has an entry.
  bool topic = false; ///< The entry explains the notation, not one operation.
  QString name;       ///< The opcode, or the topic.
  QString title;      ///< What the heading says.
  QString message;    ///< Why there is no entry, when there is none.
  QString html;       ///< The entry as rich text; empty when not found.
  QString plain;      ///< The entry as text for the clipboard.
  /// The entries the document links to, as `ir:NAME` anchors.
  QStringList links;
  bool rightToLeft =
      false; ///< Whether the reply's language reads right to left.
};

/// The scheme of the anchors a document links its entries with.
inline constexpr char IRLinkScheme[] = "ir";

/// \p reply (the payload of `ir_help` for a name) as a document. With \p row,
/// an operation's formula is also written for that row's operands. The code in
/// a document (formulas, operands, examples) stays left to right in any
/// language.
IRHelpDocument presentIRHelp(const QJsonObject &reply,
                             const std::optional<IRHelpRow> &row = {});

/// What a line of a LowIR or MedIR window says of its operation.
struct IRLine {
  QString opcode;               ///< `INT_ADD`, `PHI`, ...
  std::optional<IRHelpRow> row; ///< Its operands, where the window spells them.
};

/// The operation on \p line of the window showing \p representation (`low` or
/// `med`), or none for a line that holds no operation: a header, a block
/// label, the successors, a blank line.
std::optional<IRLine> parseIRLine(const QString &representation,
                                  const QString &line);

/// The topic that explains \p representation (`low` or `med`) as a whole, for
/// the line of a window that holds no operation; empty for any other.
QString irTopicOf(const QString &representation);

} // namespace neverd::gui

Q_DECLARE_METATYPE(neverd::gui::IRHelpRow)

#endif // NEVERD_GUI_APP_IRHELPTEXT_H
