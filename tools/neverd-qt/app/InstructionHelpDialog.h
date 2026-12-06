//===- InstructionHelpDialog.h - Explain an instruction ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Modeless explanation of the instruction under one disassembly view's
/// cursor: what it does, its forms, flags and worked examples, in the
/// interface language, from the engine's built-in instruction reference. No
/// model is asked; the text was written into the reference ahead of time.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_INSTRUCTIONHELPDIALOG_H
#define NEVERD_GUI_APP_INSTRUCTIONHELPDIALOG_H

#include "InstructionHelpText.h"
#include "StyledText.h"

#include <QDialog>
#include <QJsonObject>
#include <QString>

class QCheckBox;
class QLabel;
class QPushButton;
class QTextBrowser;

namespace neverd::gui {
class DisassemblyView;
class Session;

class InstructionHelpDialog final : public QDialog {
  Q_OBJECT
public:
  InstructionHelpDialog(Session &session, DisassemblyView &source);

protected:
  void changeEvent(QEvent *event) override;

private:
  void retranslate();
  void applyStyle();
  /// Look the instruction under the cursor up, unless the dialog keeps the
  /// one it shows; \p force asks again for the same one (a new language).
  void refresh(bool force = false);
  void present(const QJsonObject &reply);
  void showMessage(const QString &text);
  void render();

  Session &session_;
  DisassemblyView &source_;
  QLabel *instruction_;
  QTextBrowser *body_;
  QCheckBox *follow_;
  QPushButton *copy_;
  InstructionText shown_;
  QString architecture_, language_;
  quint64 generation_ = 0;
  InstructionHelpDocument document_;
};
} // namespace neverd::gui

#endif // NEVERD_GUI_APP_INSTRUCTIONHELPDIALOG_H
