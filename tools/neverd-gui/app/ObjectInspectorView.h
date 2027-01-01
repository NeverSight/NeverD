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
#include <functional>

class QAction;
class QHBoxLayout;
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

class ActionRegistry;
class ElidedLabel;
class IconLabel;

class ObjectInspectorView final : public QWidget {
  Q_OBJECT
public:
  explicit ObjectInspectorView(const QString &Worker, QWidget *Parent = nullptr,
                               ActionRegistry *Registry = nullptr);
  bool hasInput() const { return !Input.isEmpty(); }
  void setInput(QString Path);
  // A restored dock follows the live project, never a path from the layout.
  void followTarget(const QString &Path, bool Reload = false);
  bool requestTargetChange(QWidget *Owner, std::function<void()> Resume);
  void setDisassemblyInput(QString Path);
  bool requestWorkbenchClose(QWidget *Owner);

signals:
  void disassemblyRequested(Address Location);
  void compareCopyRequested(const QString &Original, const QString &Copy);
  void workbenchCloseReady();

private:
  bool event(QEvent *Event) override;
  bool editOrCopyPending() const;
  enum class Reply {
    Summary,
    Page,
    FindEditable,
    Bytes,
    ReadValue,
    Prepare,
    Apply,
    Extract
  };
  void inspect();
  QJsonObject pageOptions(int TableIndex, qint64 From) const;
  void requestPage();
  void findEditable();
  void findInNextTable();
  void readBytes(const QJsonObject &Range);
  void extractMember();
  bool canReadBytes(const QJsonObject &Range) const;
  void send(Reply Kind, const QJsonObject &Options);
  void receive(const QJsonObject &Message);
  void showSummary(const QJsonObject &Report);
  void showPage(const QJsonObject &Report, int Current = 0);
  void filterStructure();
  void showField();
  void updateActions();
  struct ValueDelegate;
  void setupEditCommands(QHBoxLayout *Commands);
  void fieldMenu(const QPoint &Point);
  void focusEditor(bool Bytes = false);
  void commitValue(const QJsonObject &Row, const QString &HexValue);
  void resetChanges();
  void refreshChanges();
  QJsonObject changeFor(const QJsonObject &Row) const;
  void renderValue(int Index);
  void saveCopy(QWidget *Owner, std::function<void()> Resume = {});
  void applyCopy(bool ConfirmedSignatureImpact = false);
  void changeOptions();
  void setOptions(const QJsonObject &Options);
  void switchSlice(int Index);
  QJsonObject selection() const;
  QJsonObject options() const;
  void clearRequest();
  void updateInputBar(bool BackToFolder = false);
  void openInput(QString Path, bool BackToFolder = false);
  bool browsingFolder() const;
  bool canDisassemble() const;

  EngineClient Client;
  QString Input, DisassemblyInput, Active, Sort, PageFilter;
  Reply Pending = Reply::Summary;
  std::function<void()> AfterRequest;
  bool Stopping = false, Following = false;
  bool Ready = false, Populating = false, Descending = false;
  qint64 Offset = 0, Total = 0;
  QVector<int> FindTables;
  QComboBox *Slices;
  ElidedLabel *Summary, *InputInfo = nullptr;
  IconLabel *InputIcon = nullptr;
  QLabel *EmptyHint = nullptr, *Status, *StructureHint;
  QHBoxLayout *InputBar = nullptr;
  QWidget *ReportBody = nullptr;
  struct FolderPage;
  FolderPage *Folder = nullptr;
  QToolButton *FolderBack = nullptr;
  QLineEdit *Filter, *StructureFilter;
  QTreeWidget *Structure;
  QTableWidget *Table;
  QTabWidget *Details;
  QPlainTextEdit *FieldDetails, *Hex;
  QPushButton *FindEditable;
  QAction *Edit, *Undo, *Redo, *Save;
  QJsonObject Binding, PendingEdit, InputOptions, ArtifactSummary;
  QString Destination, SavedPath;
  QVector<QJsonArray> History{QJsonArray{}};
  QJsonArray Saved;
  qsizetype HistoryIndex = 0;
  bool EditAsBytes = false;
  QPushButton *Cancel, *Previous, *Next, *ShowEncoding, *ShowTarget,
      *Disassemble, *Extract, *CompareCopy = nullptr;
};

} // namespace neverd::gui

#endif // NEVERD_GUI_APP_OBJECTINSPECTORVIEW_H
