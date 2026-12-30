//===- ComparisonDialog.h - Binary comparison review window ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Paired inputs, inventories, disassembly, CFGs and analyst mapping edits.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_COMPARISONDIALOG_H
#define NEVERD_GUI_COMPARISONDIALOG_H

#include "ComparisonSession.h"
#include "WorkbenchTool.h"

#include <QMetaObject>
#include <QPointer>
#include <QTimer>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QTableView;
class QToolButton;

namespace neverd::gui {
class ComparisonGraph;
class ComparisonSourceView;
class ComparisonModel;
class ComparisonRegionsDialog;
class ComparisonFlowDialog;
class ComparisonImpactDialog;
class ComparisonChangesDialog;
class ComparisonReviewDialog;
class ComparisonValidationDialog;
class ComparisonDialog final : public WorkbenchTool {
  Q_OBJECT
public:
  ComparisonDialog(const QString &Worker, const QString &PrimaryPath = {},
                   QWidget *Parent = nullptr,
                   ToolPlacement Placement = ToolPlacement::Window);
  ComparisonSession &session() { return Session; }
  /// External selections stage a choice. Only Compare or Reopen starts it.
  /// With no explicit primary, fill it first and then replace the secondary.
  /// Passing a pair cancels any staged report.
  void setInputs(const QString &Primary, const QString &Secondary,
                 const QWidget *DropTarget = nullptr);
  void openComparison(const QString &Path);
  bool requestWorkbenchClose(QWidget *Owner) const;
  /// Unlike a drop, Compare with original is itself the confirmation.
  void compareProduced(const QString &Original, const QString &Output);

signals:
  void revealRequested();
  void addToVersionsRequested(const QString &Report);

protected:
  bool event(QEvent *Event) override;
  void closeEvent(QCloseEvent *Event) override;
  void keyPressEvent(QKeyEvent *Event) override;

private:
  ComparisonSession Session;
  ComparisonModel *Functions, *Instructions;
  ComparisonGraph *PrimaryGraph, *SecondaryGraph;
  QLineEdit *Paths[2], *Bases[2], *Search, *RestorePath;
  QComboBox *Loaders[2], *Side, *Kind, *FlowProfile;
  QCheckBox *Names, *AnalyzeRegions, *RegionCalls, *AnalyzeDataFlow,
      *AnalyzeFlowRegions, *FlowFragments;
  QDoubleSpinBox *Threshold;
  QSpinBox *Timeout, *FlowFunctions;
  QTableView *FunctionTable, *InstructionTable;
  QLabel *Summary, *Status, *FunctionTitle;
  QGridLayout *Frame;
  QWidget *Setup, *Results, *PairCommands;
  QToolButton *InputsToggle = nullptr;
  QPushButton *SwapInputs = nullptr, *AddToVersions = nullptr;
  QPlainTextEdit *Evidence;
  ComparisonSourceView *Source;
  QPushButton *Start, *Cancel, *Save, *Reopen, *ClearRestore, *Undo, *Redo,
      *Confirm, *Unmatch, *Remap, *Counterpart, *Regions, *DataFlow, *Impact,
      *RetryDetail, *Changes, *Reviews, *Validate;
  QPointer<ComparisonRegionsDialog> RegionsView, FlowRegionsView;
  QPointer<ComparisonFlowDialog> FlowView;
  QPointer<ComparisonImpactDialog> ImpactView;
  QPointer<ComparisonChangesDialog> ChangesView;
  QPointer<ComparisonReviewDialog> ReviewView;
  QPointer<ComparisonValidationDialog> ValidationView;
  class ReviewPages;
  ReviewPages *Pages = nullptr;
  void showReview(QDialog *View);
  void showImpact(const QString &Side, const QString &Address);
  QProgressBar *Progress;
  QTimer Filter;
  QString SavedPath, SavedRevision, Restoring;
  QString PrimaryAddress, SecondaryAddress, SelectedSide = "primary";
  /// What the input controls named as the comparison shown was started from
  /// them, and as the last start was: one that fails or is cancelled leaves
  /// the earlier comparison, or none.
  QStringList Compared, Started;
  /// A start from the controls is under way, and the session took it up.
  bool Starting = false, Began = false;
  QStringList inputs() const;
  bool acceptsSelection();
  bool confirmDiscardEdits(QWidget *Owner) const;
  bool stageInputs(const QString &Primary, const QString &Secondary);
  QMetaObject::Connection StartAfterHello;
  bool DetailStopped = false;
  bool PendingFunction = false;
  void run(const QString &Restore = {});
  void update();
  void updateVersionLink();
  void inventory();
  void clearPair();
  void setFunctionTitle(const QString &Title);
  void selectInventoryRow();
  bool selectFunction(QString Which, QString Address);
  void inspectFunction(const QString &Side, const QString &Address);
  void showPage(const QJsonObject &Page);
  void edit(const QString &Kind);
};
} // namespace neverd::gui

#endif // NEVERD_GUI_COMPARISONDIALOG_H
