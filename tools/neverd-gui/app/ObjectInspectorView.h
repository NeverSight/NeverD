//===- ObjectInspectorView.h - Offline artifact inspector ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Workbench controls for paged structure and physical byte queries.
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_OBJECTINSPECTORVIEW_H
#define NEVERD_GUI_APP_OBJECTINSPECTORVIEW_H

#include "Address.h"
#include "EngineClient.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QVector>
#include <QWidget>

class QAction;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
class QTableWidget;
class QTreeWidget;
class QToolButton;

namespace neverd::gui {

class ObjectInspectorView final : public QWidget {
  Q_OBJECT
public:
  explicit ObjectInspectorView(const QString &Worker,
                               QWidget *Parent = nullptr);
  void setInput(QString Path);
  void setDisassemblyInput(QString Path);

signals:
  void disassemblyRequested(Address Location);

private:
  enum class Reply {
    Summary,
    Page,
    Bytes,
    StageBytes,
    Prepare,
    Preview,
    Apply,
    Extract
  };
  void inspect();
  void requestPage();
  void readBytes(const QJsonObject &Range);
  void extractMember();
  bool canReadBytes(const QJsonObject &Range) const;
  void send(Reply Kind, const QJsonObject &Options);
  void receive(const QJsonObject &Message);
  void showSummary(const QJsonObject &Report);
  void showPage(const QJsonObject &Report);
  void filterStructure();
  void showField();
  void updateActions();
  void setupPlanMenu();
  void stage();
  void stageBytes(const QJsonObject &Row, const QString &Old);
  void startPlan();
  void changeOptions();
  void importPlan();
  void savePlan();
  void resetPlan(QJsonObject Value = {});
  void recordEdit(const QJsonObject &Edit);
  void showPreview(const QJsonObject &Report);
  void submitPlan(bool Apply);
  void invalidatePreview();
  QJsonObject selection() const;
  QJsonObject options() const;
  void clearRequest();
  bool canDisassemble() const;
  bool matchesPlan() const;

  EngineClient Client;
  QString Input, DisassemblyInput, Active, Sort;
  Reply Pending = Reply::Summary;
  bool Ready = false, Populating = false, Descending = false;
  qint64 Offset = 0, Total = 0;
  QComboBox *Slices;
  QLabel *Summary, *Status, *StructureHint;
  QLineEdit *Filter, *StructureFilter;
  QTreeWidget *Structure;
  QTableWidget *Table;
  QTabWidget *Details;
  QPlainTextEdit *FieldDetails, *Hex, *EditPreview;
  QToolButton *PlanMenu;
  QAction *Stage, *Preview, *Undo, *Redo, *ImportPlan, *SavePlan, *ApplyPlan,
      *NewPlan;
  QJsonObject Plan, PendingEdit, PendingField, PlanOptions, InputOptions,
      ArtifactSummary;
  QVector<QJsonArray> History;
  qsizetype HistoryIndex = 0;
  bool FreshPreview = false;
  QString PlanInput;
  QPushButton *Cancel, *Previous, *Next, *ShowEncoding, *ShowTarget,
      *Disassemble, *Extract;
};

} // namespace neverd::gui

#endif // NEVERD_GUI_APP_OBJECTINSPECTORVIEW_H
