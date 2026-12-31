#pragma once

#include "Address.h"
#include "WrappingDialog.h"

#include <QTimer>
#include <optional>

class QLineEdit;
class QListWidget;
class QLabel;

namespace neverd::gui {

class AddressSpace;
class ListingView;
class Session;

/// A resolved jump destination, shared by the expression and list dialogs.
/// The address stays readable even when its column no longer fits.
class JumpTarget final : public QWidget {
public:
  JumpTarget(const QIcon &icon, int bitness, QWidget *parent);
  void setAddress(std::optional<Address> address);

private:
  QLabel *label_;
  int digits_;
};

/// "Jump anywhere": an address, expression or name with live name matches,
/// the recent jump history and a preview of the place Enter goes to.
class JumpDialog final : public WrappingDialog {
  Q_OBJECT
public:
  /// \p here is the address `.` and `here` stand for.
  JumpDialog(Session &session, const AddressSpace &space,
             std::optional<Address> here, QWidget *parent = nullptr);
  /// The expression to evaluate, or a chosen match's address.
  QString result() const { return result_; }
  static void remember(const QString &text);

protected:
  void changeEvent(QEvent *event) override;
  bool eventFilter(QObject *object, QEvent *event) override;

private:
  void retranslate();
  void showRecent();
  void search();
  QString destination() const;
  /// Show where Enter goes: the chosen match, else the typed expression.
  void updatePreview();
  void updatePanes();
  void accept() override;
  Session &session_;
  QLineEdit *input_;
  QListWidget *matches_;
  QLabel *hint_;
  ListingView *preview_;
  QLabel *previewHint_;
  JumpTarget *target_;
  bool namesPending_ = false;
  bool unresolved_ = false;
  int totalMatches_ = 0;
  QString namesError_;
  std::optional<Address> here_;
  QTimer debounce_;
  QString result_;
  quint64 serial_ = 0;
  quint64 previewSerial_ = 0;
};

} // namespace neverd::gui
