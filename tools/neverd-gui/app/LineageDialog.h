//===- LineageDialog.h - Version comparison review workspace ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Offline source composition, graph navigation, explicit path conflicts and
/// retained analyst assessments through one disposable worker session.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_LINEAGEDIALOG_H
#define NEVERD_GUI_LINEAGEDIALOG_H

#include "LineageSession.h"
#include "WorkbenchTool.h"

#include <QMap>
#include <QStringList>
#include <QTimer>

class QKeyEvent;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QSplitter;
class QTabWidget;

namespace neverd::gui {
class ElidedLabel;
class LineageGraph;
class LineagePageView;
class LineageReleaseView;
class LineageDialog final : public WorkbenchTool {
  Q_OBJECT
public:
  explicit LineageDialog(const QString &Worker, QWidget *Parent = nullptr,
                         ToolPlacement Placement = ToolPlacement::Window);
  LineageSession &session() { return Session; }
  void openGraph(const QString &Path);
  void addComparisons(const QStringList &Paths);
  bool requestWorkbenchClose(QWidget *Owner);

signals:
  void workbenchCloseReady();

protected:
  bool event(QEvent *Event) override;
  void closeEvent(QCloseEvent *Event) override;

private:
  class PairView;
  PairView *Pair = nullptr;
  LineageSession Session;
  LineagePageView *Versions, *Functions, *Sources, *Conflicts, *Reviews;
  LineagePageView *TraceNodes, *TraceEdges, *TraceConflicts;
  LineageGraph *Graph;
  LineageReleaseView *Releases;
  QSplitter *Panes = nullptr;
  QTabWidget *Tabs;
  QWidget *InitialPage, *FunctionPane, *TracePane, *SourcesPane;
  QLabel *Summary, *Status;
  ElidedLabel *FunctionTitle, *TraceTitle;
  QLineEdit *Search;
  QPlainTextEdit *Details;
  QPushButton *Add, *Open, *Save, *Cancel, *Rename, *Trace, *Inspect, *Export,
      *Members, *OptionsButton;
  QProgressBar *Progress;
  QTimer Filter;
  QJsonObject Options, InitialLoad;
  QMap<QString, QString> Labels;
  QString CurrentVersion, TraceVersion, TraceAddress, SavedPath,
      PendingOpenPath;
  enum class CloseState { None, Waiting, StoppingReads };
  CloseState Closing = CloseState::None;
  bool Dirty = false;
  bool handleShortcut(QKeyEvent *Event);
  void load(QJsonObject Input);
  void update();
  void loaded(bool Appended, const QString &OpenedPath);
  QString versionLabel(const QString &ID) const;
  void updateTitles();
  void selectVersion(const QString &ID);
  void navigateToVersion(const QString &ID);
  void trace(const QJsonObject &Row);
  void activateReport(const QString &Report);
  QWidget *detail(QWidget *Parent, const char *Name, const QString &Title);
  void showDetail(QWidget *Page, QWidget *Owner);
  void source(const QString &Report);
  void members(const QJsonObject &Conflict);
  void metadata();
  void options();
  bool save(QWidget *Owner);
};
} // namespace neverd::gui

#endif // NEVERD_GUI_LINEAGEDIALOG_H
