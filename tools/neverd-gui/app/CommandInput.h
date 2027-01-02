//===- CommandInput.h - Single-line workbench prompts ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep short commands on Qt's standard text editor, with a labeled action
/// and room for an example beside the field label.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_GUI_APP_COMMANDINPUT_H
#define NEVERD_TOOLS_NEVERD_GUI_APP_COMMANDINPUT_H

#include <QString>

class QHBoxLayout;
class QInputDialog;
class QLabel;
class QWidget;

namespace neverd::gui {

/// Keep Qt's label and buddy. The caller can add context after the label.
QHBoxLayout *inputHeading(QInputDialog &dialog, const QString &caption,
                          const QString &glyph = {});

/// A trailing example, separate from the text the user submits.
QLabel *inputHint(QHBoxLayout &heading);

struct CommandPrompt {
  QString Title, Label, Glyph, Action;
  QString Hint;
  bool Rename = false;
};

/// Returns an empty string on cancellation. Examples never enter the field.
QString commandInput(QWidget *parent, const CommandPrompt &prompt,
                     const QString &initial);

} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_COMMANDINPUT_H
