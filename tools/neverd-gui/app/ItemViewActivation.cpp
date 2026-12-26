#include "ItemViewActivation.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>

namespace neverd::gui {
namespace {

/// Turns Return and Enter on the view it filters into its activation.
class ReturnActivates : public QObject {
public:
  explicit ReturnActivates(QAbstractItemView &view)
      : QObject(&view), view_(view) {}

protected:
  bool eventFilter(QObject *object, QEvent *event) override {
    if (object != &view_ || event->type() != QEvent::KeyPress)
      return false;
    const auto *key = static_cast<QKeyEvent *>(event);
    // An open editor takes the keys itself; the view sees none of them.
    if ((key->key() != Qt::Key_Return && key->key() != Qt::Key_Enter) ||
        (key->modifiers() & ~Qt::KeypadModifier) != Qt::NoModifier)
      return false;
    const QModelIndex current = view_.currentIndex();
    if (!current.isValid())
      return false;
    emit view_.activated(current);
    return true;
  }

private:
  QAbstractItemView &view_;
};

/// Keep typing in the query. The view knows which rows are hidden and how
/// many fit on a page, even after the user resizes the dialog.
class FilterNavigation final : public QObject {
public:
  FilterNavigation(QLineEdit &filter, QAbstractItemView &view)
      : QObject(&view), view_(view) {
    filter.installEventFilter(this);
  }

protected:
  bool eventFilter(QObject *, QEvent *event) override {
    if (event->type() != QEvent::ShortcutOverride &&
        event->type() != QEvent::KeyPress)
      return false;
    const auto *key = static_cast<QKeyEvent *>(event);
    const int code = key->key();
    if ((key->modifiers() & ~Qt::KeypadModifier) ||
        (code != Qt::Key_Up && code != Qt::Key_Down && code != Qt::Key_PageUp &&
         code != Qt::Key_PageDown))
      return false;
    event->accept();
    if (event->type() == QEvent::ShortcutOverride)
      return true;
    // The palette has only matching commands. Wrap one step, never a page.
    if (auto *list = qobject_cast<QListWidget *>(&view_)) {
      if (!list->count())
        return true;
      if (code == Qt::Key_Up && list->currentRow() == 0) {
        list->setCurrentRow(list->count() - 1);
        return true;
      }
      if (code == Qt::Key_Down && list->currentRow() == list->count() - 1) {
        list->setCurrentRow(0);
        return true;
      }
    }
    QKeyEvent move(QEvent::KeyPress, code, Qt::NoModifier);
    QApplication::sendEvent(&view_, &move);
    return true;
  }

private:
  QAbstractItemView &view_;
};

} // namespace

void activateOnReturn(QAbstractItemView &view) {
  view.installEventFilter(new ReturnActivates(view));
}

void navigateFromFilter(QLineEdit &filter, QAbstractItemView &view) {
  new FilterNavigation(filter, view);
}

} // namespace neverd::gui
