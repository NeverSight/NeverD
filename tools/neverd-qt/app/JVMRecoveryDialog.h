//===- JVMRecoveryDialog.h - Class and JAR navigation ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Release, class and method selection for the shared JVM worker.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_GUI_JVMRECOVERYDIALOG_H
#define NEVERD_GUI_JVMRECOVERYDIALOG_H
#include "../EngineClient.h"
#include "ReportDialog.h"

#include <QJsonArray>
class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
namespace neverd::gui {
class FilePathEdit;
class JVMRecoveryDialog final : public ReportDialog {
  Q_OBJECT
public:
  explicit JVMRecoveryDialog(const QString &Worker, QWidget *Parent = nullptr);
  bool exportView(const QString &Path, bool FullReport);

private:
  EngineClient Client;
  QString Active;
  QStringList Dependencies;
  bool Ready = false, Inventory = false;
  QFormLayout *Form;
  FilePathEdit *Path;
  QComboBox *Release, *Classes, *Methods, *Results;
  QCheckBox *Preview;
  QLabel *Status;
  QPushButton *Deps, *Clear, *Inspect, *Analyze, *Cancel, *Copy, *Save, *Export;
  QWidget *ViewActions;
  QTabWidget *Tabs;
  class DetailView;
  QPlainTextEdit *Java;
  DetailView *IR, *Bytecode, *Evidence;
  QListWidget *Mappings;
  QJsonObject Report, Index;
  void request(bool InventoryOnly);
  void receive(const QJsonObject &Message);
  void updateActions();
  void updateViewActions();
  void classes();
  void methods();
  QJsonObject currentFunction() const;
  void select(bool ChooseTab = false);
  void showCurrentTab();
  QString detailText(const DetailView *View) const;
  void resetIndex();
  QByteArray selectedText() const;
};
} // namespace neverd::gui
#endif // NEVERD_GUI_JVMRECOVERYDIALOG_H
