//===- InstructionIRDialog.h - Inspect instruction LowIR --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Modeless LowIR inspector attached to one disassembly view.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_INSTRUCTIONIRDIALOG_H
#define NEVERD_GUI_APP_INSTRUCTIONIRDIALOG_H

#include "Address.h"

#include <QDialog>
#include <QJsonObject>
#include <QString>
#include <optional>

class QLabel;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
class QTreeWidget;

namespace neverd::gui {
class DisassemblyView;
class Session;

class InstructionIRDialog final : public QDialog {
  Q_OBJECT
public:
  InstructionIRDialog(Session &session, DisassemblyView &source);

protected:
  void changeEvent(QEvent *event) override;

private:
  void retranslate();
  void refresh();
  void present(const QJsonObject &report);
  void renderReport();
  QString reportJson() const;
  void showJson();

  Session &session_;
  DisassemblyView &source_;
  QLabel *instruction_;
  QLabel *details_;
  QTabWidget *tabs_;
  QTreeWidget *operations_;
  QPlainTextEdit *json_;
  QPushButton *copyJson_;
  std::optional<Address> entry_, pc_;
  QString revision_;
  quint64 generation_ = 0;
  QJsonObject report_;
};
} // namespace neverd::gui

#endif // NEVERD_GUI_APP_INSTRUCTIONIRDIALOG_H
