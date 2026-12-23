//===- IRHelpView.h - What a LowIR or MedIR operation does ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The text view of the engine's built-in IR reference: given the name of an
/// operation (`INT_ADD`) or of a topic (`lowir`), it asks the worker for the
/// entry in the interface language and shows it, with the formula written for
/// the row the reader is looking at. The reference is written ahead of time in
/// every interface language, so a question is a local lookup that asks no
/// model; replies are kept, so moving down a table of operations shows each
/// one at once.
///
/// The inspector's LowIR and MedIR pages and the IR reference window show it
/// the same way, so an operation reads the same wherever it is explained.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_IRHELPVIEW_H
#define NEVERD_GUI_APP_IRHELPVIEW_H

#include "IRHelpText.h"

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QTextBrowser>
#include <optional>

namespace neverd::gui {
class Session;

class IRHelpView final : public QTextBrowser {
  Q_OBJECT
public:
  explicit IRHelpView(Session &session, QWidget *parent = nullptr);

  /// Explains \p name, an operation or a topic. With \p row, an operation's
  /// formula is written for that row's operands as well.
  void showEntry(const QString &name,
                 const std::optional<IRHelpRow> &row = std::nullopt);
  /// Shows \p text in the place of an entry: a hint, or why there is none.
  void showMessage(const QString &text);
  /// Shows the hint that says what to select.
  void showHint();
  /// Says that the reference could not be read, and why.
  void showFailure(const QString &message);

  /// What the view shows now (not QTextEdit::document(), the text itself).
  const IRHelpDocument &shown() const { return document_; }
  /// The name asked for last, which is shown once its answer arrives.
  QString entryName() const { return name_; }

  /// The rules rich help text is laid out by, from the workbench's colors and
  /// the disassembly font.
  static void styleDocument(QTextDocument &document);

signals:
  /// The reader followed a link to another entry.
  void entryActivated(const QString &name);
  /// The view shows another document, or none.
  void documentChanged();

protected:
  void changeEvent(QEvent *event) override;

private:
  void retranslate();
  void applyStyle();
  /// Shows the entry asked for, from the replies kept or from the worker.
  void refresh();
  /// Drops interest in the request that is on its way, if any.
  void forgetRequest();
  void present(const QJsonObject &reply);
  void render();
  bool available() const;

  Session &session_;
  QString name_;
  std::optional<IRHelpRow> row_;
  /// Replies by language and name; each is the reader's language in full.
  QHash<QString, QJsonObject> replies_;
  quint64 generation_ = 0;
  /// The key (language and name) of the request on its way; empty if none.
  QString pending_;
  bool availableShown_ = false;
  IRHelpDocument document_;
};
} // namespace neverd::gui

#endif // NEVERD_GUI_APP_IRHELPVIEW_H
