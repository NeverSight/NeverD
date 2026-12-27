//===- BytecodeView.h - VM documents ----------------------------*- C++ -*-===//
//
//                         NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The document-local function index, source and instruction selection share
/// a single recovery report. None of the rows denotes a native address.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_BYTECODEVIEW_H
#define NEVERD_GUI_APP_BYTECODEVIEW_H

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QSortFilterProxyModel;
class QStackedLayout;
class QStandardItemModel;
class QToolButton;
class QTreeView;

namespace neverd::gui {
class ChooserView;
class CodeView;
class DisassemblyView;
class ElidedLabel;
class ListingView;
class Session;

class BytecodeView final : public QWidget {
  Q_OBJECT
public:
  BytecodeView(Session &session, ChooserView &functions,
               DisassemblyView &assembly, CodeView &code);
  void showDocument(const QString &path, const QJsonObject &report);
  void closeDocument();
  void retranslate();
  bool active() const { return !path_.isEmpty(); }
  QString path() const { return path_; }
  QString dialect() const;
  QString selectedFunction() const;
  void focusFilter();
  void stepFunction(bool forward);
  void setSynchronized(bool enabled) { synchronized_ = enabled; }
  CodeView *code() const { return &code_; }
  /// Export exactly the selected body, never replacing a file.
  bool exportSource(const QString &file);

signals:
  void functionChanged();
  void notice(const QString &message, int severity);

private:
  void selectComponent();
  void readMemberWhenReady();
  void componentFailed(const QString &reason);
  void showFunctions(const QJsonArray &rows, int root);
  void showFunction(int index);
  void updateFunctionLabels();
  QString anonymousName(int id) const;
  void selectRow();
  void saveSource();
  void followInstruction();
  void followSource();

  Session &session_;
  ChooserView &functions_;
  ListingView &listing_;
  CodeView &code_;
  QComboBox *component_, *method_;
  QLineEdit *filter_;
  QStandardItemModel *model_;
  QSortFilterProxyModel *proxy_;
  QTreeView *tree_;
  QWidget *bar_, *listingBar_;
  QStackedLayout *members_;
  ElidedLabel *memberName_;
  QLabel *instructionCount_;
  QToolButton *copy_, *save_, *copyListing_;
  QLabel *count_, *empty_, *noSource_, *noInstructions_;

  QString path_, language_, dialect_, digest_, source_;
  QHash<int, QJsonObject> components_;
  QHash<int, QJsonArray> initialMembers_;
  QJsonArray methods_;
  QHash<int, int> firstInstruction_;
  int initialRoot_ = -1, currentRoot_ = -1;
  enum class MemberRead { Idle, Waiting, Reading };
  MemberRead memberRead_ = MemberRead::Idle;
  bool synchronized_ = true, following_ = false;
};
} // namespace neverd::gui

#endif // NEVERD_GUI_APP_BYTECODEVIEW_H
