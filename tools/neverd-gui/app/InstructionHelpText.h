//===- InstructionHelpText.h - The instruction reference as text -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Lay the engine's instruction-reference reply out as the document a reader
/// sees and the text they copy. Every word in a reply (headings, summaries,
/// notes) is already in the reader's language, written into the reference
/// itself, so nothing here is translated by the workbench and a reply reads
/// the same here as in `neverd isa`.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_INSTRUCTIONHELPTEXT_H
#define NEVERD_GUI_APP_INSTRUCTIONHELPTEXT_H

#include <QJsonObject>
#include <QString>

namespace neverd::gui {

/// What the worker's `instruction_help` payload came to.
struct InstructionHelpDocument {
  bool found = false; ///< The mnemonic has an entry.
  QString title;      ///< The mnemonic and its family, for the heading.
  QString message;    ///< Why there is no entry, when there is none.
  QString html;       ///< The entry as rich text; empty when not found.
  QString plain;      ///< The entry as text for the clipboard.
  bool rightToLeft =
      false; ///< Whether the reply's language reads right to left.
};

/// \p reply (the payload of `instruction_help`) as a document. The code in it
/// (operations, forms, instructions, machine state) stays left to right in
/// any language.
InstructionHelpDocument presentInstructionHelp(const QJsonObject &reply);

} // namespace neverd::gui

#endif // NEVERD_GUI_APP_INSTRUCTIONHELPTEXT_H
