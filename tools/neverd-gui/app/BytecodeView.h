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

#include <QFuture>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QTimer>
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
  QString listingTitle() const;
  QString selectedFunction() const;
  /// Identity only, for matching open documents. No snapshots, paths or
  /// selection.
  QJsonObject identity() const;
  /// Current position in the reader's coordinate system. No native address.
  QJsonObject context() const;
  /// A different archive member must be read and verified before success.
  QFuture<bool> locate(const QJsonObject &position);
  void focusFilter();
  void stepFunction(bool forward);
  void setSynchronized(bool enabled) { synchronized_ = enabled; }
  CodeView *code() const { return &code_; }
  /// Export exactly the selected body, never replacing a file.
  bool exportSource(const QString &file);

signals:
  void functionChanged();
  void positionChanged();
  void notice(const QString &message, int severity);

private:
  bool reveal(const QJsonObject &position, int member, const QJsonArray &rows,
              int root);
  void selectComponent();
  void readMemberWhenReady();
  void componentFailed(const QString &reason);
  void showFunctions(const QJsonArray &rows, int root);
  void showFunction(int index);
  void updateFunctionLabels();
  QString anonymousName(int id) const;
  void selectRow();
  void copyText(QToolButton *button, const QString &text);
  void resetCopy();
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
  QToolButton *copied_ = nullptr;
  QTimer copyFeedback_;
  QLabel *count_, *empty_, *noSource_, *noInstructions_;

  bool webDocument() const { return language_ == QLatin1String("Web"); }
  QString path_, language_, dialect_, digest_, source_, original_, document_;
  bool listingActive_ = false, opening_ = false;
  int sectionStart_ = 0, sectionLines_ = 0;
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
