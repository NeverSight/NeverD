//===- IRReferenceDialog.h - Browse the IR reference ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Modeless window over the engine's built-in IR reference: every LowIR and
/// MedIR operation by category, and the topics that explain the notation, with
/// a filter and the explanation of the one selected. Right-clicking a line of
/// a LowIR or MedIR window opens it on that line's operation; Help opens it
/// on the notation. Like the instruction reference it is local, written in
/// every interface language, and asks no model.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_IRREFERENCEDIALOG_H
#define NEVERD_GUI_APP_IRREFERENCEDIALOG_H

#include "IRHelpText.h"

#include <QDialog>
#include <QJsonObject>
#include <QString>
#include <optional>

class QLineEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace neverd::gui {
class IRHelpView;
class Session;

class IRReferenceDialog final : public QDialog {
  Q_OBJECT
public:
  /// Opens on \p name, an operation or a topic (none: nothing selected). With
  /// \p row, the operation's formula is also written for that row's operands.
  IRReferenceDialog(Session &session, QWidget *parent, const QString &name = {},
                    const std::optional<IRHelpRow> &row = std::nullopt);

  /// Shows \p name, selecting it in the list.
  void showEntry(const QString &name,
                 const std::optional<IRHelpRow> &row = std::nullopt);

protected:
  void changeEvent(QEvent *event) override;

private:
  void retranslate();
  void applyStyle();
  /// Asks the worker for the list of operations and topics, in the language.
  void loadList();
  void presentList(const QJsonObject &reply);
  void filterList();
  void selectItem(const QString &name);
  QTreeWidgetItem *itemNamed(const QString &name) const;

  Session &session_;
  QLineEdit *filter_;
  QTreeWidget *list_;
  IRHelpView *help_;
  QPushButton *copy_;
  bool listed_ = false;
  /// The language the list was last asked for in; empty when none is on its
  /// way or shown.
  QString listRequested_;
  quint64 listGeneration_ = 0;
};
} // namespace neverd::gui

#endif // NEVERD_GUI_APP_IRREFERENCEDIALOG_H
