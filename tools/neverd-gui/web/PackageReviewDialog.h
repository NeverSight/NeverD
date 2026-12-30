//===- PackageReviewDialog.h - Offline package review UI --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A bounded package evidence workbench over one NeverD worker owner.
///
//===----------------------------------------------------------------------===//

#pragma once

#include "FindingModel.h"
#include "PackageSession.h"
#include "app/WorkbenchTool.h"

#include <optional>

class QBoxLayout;
class QComboBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QScrollArea;
class QSortFilterProxyModel;
class QTableView;
class QTableWidget;
class QToolButton;

namespace neverd::gui {
class ElidedLabel;
}
namespace neverd::gui::web {
class PackageReviewDialog final : public WorkbenchTool {
  Q_OBJECT
public:
  explicit PackageReviewDialog(const QString &WorkerPath,
                               QWidget *Parent = nullptr,
                               ToolPlacement placement = ToolPlacement::Window);

  /// Accept a filename as a routing hint without opening it.
  static bool recognizes(const QString &FileName);
  /// Use the same preview-only routes as the two file pickers.
  void capturePath(const QString &Path);
  void openJournal(const QString &Path);
  /// Consult a visible owner even if this page is hidden. No teardown:
  /// another workbench client may still veto the close.
  bool requestWorkbenchClose(QWidget *Owner);

public slots:
  void done(int Result) override;

protected:
  bool event(QEvent *Event) override;

private:
  void connectSession();
  bool canRestart() const;
  void updateState();
  void clearReport();
  void showAssessment();
  void showFinding();
  void showEmptyFindings();
  QString previewSummary() const;
  void showCaptureState();
  void showInputs();
  void fillArtifacts();
  void fillMembers();
  void saveJournal();
  void loadJournal();
  bool discardUnsaved(QWidget *Owner);
  QJsonObject selectedFinding() const;
  QString manifestID() const;

  const QString WorkerProgram;
  std::optional<PackageSession> Session;
  FindingModel Model;
  QSortFilterProxyModel *Filter;
  QScrollArea *Scroll;
  QLineEdit *Search;
  QTableView *Table;
  QPlainTextEdit *Details;
  QLabel *Status, *Coverage, *JournalStatus, *IntroMark, *PreviewNote, *Empty;
  QWidget *Form, *PreviewBand;
  ElidedLabel *Intro;
  QBoxLayout *PreviewRow;
  QWidget *Inputs, *Reading;
  QBoxLayout *InputColumns = nullptr;
  ElidedLabel *CapturedName = nullptr;
  QToolButton *InputsToggle = nullptr;
  QTableWidget *Summary = nullptr;
  QProgressBar *Progress;
  QComboBox *Artifact, *Container, *Member, *Kind, *Disposition;
  QComboBox *RegistryOriginal, *RegistryMetadata, *RegistryDescriptor;
  QGroupBox *Registry;
  QPushButton *CaptureFile, *CaptureDirectory, *Commit, *Extract, *Analyze;
  QPushButton *Apply, *Save, *Load, *Restore, *Cancel;
  QJsonObject LoadedJournal, DisplayedJournal;
  QString SavedHead, PendingCapture, RestoreFinding, PreviewName, PreviewFormat;
  bool PendingDisposition = false;
};
} // namespace neverd::gui::web
