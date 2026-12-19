//===- InstructionInspectorDialog.h - Inspect one instruction ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Modeless inspector of the instruction under one disassembly view's cursor,
/// a page for each thing the workbench knows of it: what it does (the
/// engine's built-in instruction reference, in the interface language, with
/// no model asked), the LowIR operations the engine lifts it to, the MedIR
/// operations that descend from those, and the engine's report as JSON. Under
/// the LowIR and MedIR pages the engine's IR reference explains the operation
/// of the row selected, in the same way.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_INSTRUCTIONINSPECTORDIALOG_H
#define NEVERD_GUI_APP_INSTRUCTIONINSPECTORDIALOG_H

#include "Address.h"
#include "InstructionHelpText.h"
#include "StyledText.h"

#include <QDialog>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QMetaObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

class QCheckBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
class QTextBrowser;
class QTreeWidget;

namespace neverd::gui {
class DisassemblyView;
class IRHelpView;
class Session;

class InstructionInspectorDialog final : public QDialog {
  Q_OBJECT
public:
  /// The pages, in the order of the tabs.
  enum class Page { Explanation, LowIR, MedIR, Json };

  /// Opens on \p page, or on the page the user last left an inspector on.
  InstructionInspectorDialog(Session &session, DisassemblyView &source,
                             std::optional<Page> page = std::nullopt);
  ~InstructionInspectorDialog() override;

  /// Whether the engine lifts the native instructions of the open program to
  /// LowIR and MedIR: the EVM and Solana programs describe themselves in
  /// their own bytecode instead.
  static bool liftsInstructions(const Session &session);

protected:
  void changeEvent(QEvent *event) override;

private:
  /// The instruction the pages show, where it is and what it belongs to.
  struct Target {
    InstructionText instruction;  ///< Empty when the cursor is not on one.
    std::optional<Address> entry; ///< The function it is in, if it is in one.
    std::optional<Address> pc;    ///< Its address.
  };

  /// What a page of operations says in the place of operations.
  enum class Notice {
    None,
    NoInstruction,
    Loading,
    NotInFunction,
    NotNative,
    NoEngineSupport,
    NoMedOperations,
    TooLarge,
    Failed
  };
  struct Status {
    Notice notice = Notice::None;
    QString detail;   ///< What the engine said, for Failed.
    qint64 lines = 0; ///< How many lines there are, for TooLarge.
  };

  /// One MedIR operation, as the engine prints it.
  struct MedOperation {
    int block = -1;  ///< The block it is in.
    int origin = -1; ///< The LowIR step it descends from.
    QString opcode, output, inputs, note, text;
    QStringList arguments; ///< The words \c inputs joins.
  };

  /// What the MedIR of one function says of its instructions, read page by
  /// page the first time the MedIR page shows and kept for every instruction
  /// of the function after that.
  struct MedIndex {
    std::optional<Address> entry;
    QString revision;
    bool started = false;
    int block = -1; ///< The block the last row read belongs to.
    QHash<Address, QVector<MedOperation>> operations;
  };

  void retranslate();
  void applyStyle();
  Target liveTarget() const;
  /// Shows what the cursor is on, unless the dialog keeps the instruction it
  /// shows; \p force asks again for the same one (a new language).
  void refresh(bool force = false);
  void showHeading();
  void pageChanged(int index);
  void updateButtons();
  /// Shows what the operation selected on the LowIR or MedIR page does, under
  /// the table, and nothing under the other pages.
  void explainOperation();
  /// Opens the IR reference on \p name, which an explanation linked to.
  void openIRReference(const QString &name);
  std::optional<Notice> unreadable(const Target &target) const;
  QString noticeText(const Status &status) const;

  // Explanation.
  void refreshHelp(bool force);
  void presentHelp(const QJsonObject &reply);
  void renderHelp();
  void showHelpMessage(const QString &text);

  // LowIR.
  void refreshLow(const QString &revision);
  void presentReport(const QJsonObject &report);
  void renderLow();
  void renderReport();
  QString reportJson() const;
  void showJson();

  // MedIR.
  void refreshMed(const QString &revision);
  void startMed();
  void readMedPage(Address entry, int offset, quint64 generation);
  void takeMedPage(const QJsonObject &page, int offset, quint64 generation);
  void finishMed(const Status &status);
  void renderMed();
  QString medText() const;

  Session &session_;
  DisassemblyView &source_;
  QLabel *instruction_;
  QLabel *details_;
  QTabWidget *tabs_;
  IRHelpView *irHelp_ = nullptr;
  QTextBrowser *explanation_;
  QTreeWidget *operations_;
  QTreeWidget *medOperations_;
  QPlainTextEdit *json_;
  QCheckBox *follow_;
  QPushButton *copy_;
  QPushButton *copyJson_;
  /// Owns the reads of MedIR pages, apart from the report's, so that one can
  /// be given up without the other.
  QObject *medReads_;
  /// What the pages follow, outside the dialog; see the destructor.
  QList<QMetaObject::Connection> followed_;

  Target shown_;                 ///< What the pages show now.
  std::optional<Target> pinned_; ///< The instruction kept while not following.

  QString helpMnemonic_, helpArchitecture_, helpLanguage_;
  quint64 helpGeneration_ = 0;
  InstructionHelpDocument document_;

  std::optional<Address> lowEntry_, lowPc_;
  std::optional<Notice> lowReason_;
  QString lowRevision_;
  quint64 lowGeneration_ = 0;
  Status low_;
  QJsonObject report_;

  MedIndex med_;
  quint64 medGeneration_ = 0;
  Status medStatus_;
  /// The MedIR rows the page shows, as text, to tell a page read again from a
  /// page of other operations.
  QString medShown_;
};
} // namespace neverd::gui

#endif // NEVERD_GUI_APP_INSTRUCTIONINSPECTORDIALOG_H
