//===- ModelessDialog.cpp - Browsers owned by their source pane -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Follow native window ownership without blocking input to analysis panes.
//===----------------------------------------------------------------------===//

#include "ModelessDialog.h"

#include "ScreenRoom.h"
#include "Session.h"

#include <QApplication>
#include <QDebug>
#include <QDialog>
#include <QEvent>
#include <QObject>
#include <QScreen>
#include <QTimer>
#include <QWidget>
#include <QWindow>
#include <kddockwidgets/qtwidgets/views/DockWidget.h>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace neverd::gui {
namespace {
constexpr char OwnerName[] = "modelessDialogOwner";

void setTransientOwner(QWindow *window, QWindow *parent) {
  window->setTransientParent(parent);
#ifdef Q_OS_WIN
  // Qt 6.8 updates this property without changing an existing HWND's owner.
  // Synchronize it before a floating owner is destroyed, and again when the
  // pane reaches its destination. Offscreen windows do not have Win32 handles.
  if (QGuiApplication::platformName() == QStringLiteral("windows")) {
    const auto native = reinterpret_cast<HWND>(window->winId());
    const auto owner =
        parent ? reinterpret_cast<HWND>(parent->winId()) : nullptr;
    SetLastError(ERROR_SUCCESS);
    if (!SetWindowLongPtrW(native, GWLP_HWNDPARENT,
                           reinterpret_cast<LONG_PTR>(owner))) {
      const auto error = GetLastError();
      if (error != ERROR_SUCCESS)
        qWarning() << "Unable to update modeless window owner:" << error;
    }
  }
#endif
}

// Qt otherwise centers on the whole top level, even with a pane as
// parent. A dialog-local Show filter runs after the application's input
// sizing rules, but before the window appears. Never follow later resizes.
class PanePlacement final : public QObject {
  bool eventFilter(QObject *object, QEvent *event) override {
    if (event->type() != QEvent::Show)
      return false;
    auto *dialog = static_cast<QDialog *>(object);
    auto *pane = dialog->parentWidget();
    if (!pane || pane->isWindow() || !pane->isVisible() ||
        (dialog->windowType() != Qt::Dialog &&
         dialog->windowType() != Qt::Tool) ||
        dialog->testAttribute(Qt::WA_Moved))
      return false;
    const QPoint center = pane->mapToGlobal(pane->rect().center());
    auto *screen = QGuiApplication::screenAt(center);
    if (!screen)
      screen = pane->screen();
    if (!screen)
      return false;
    const auto area = screen->availableGeometry();
    // In a comparison layout leave the other column readable. Keep the
    // layout's preferred room for controls when the source is very small.
    const auto room = pane->size().expandedTo(dialog->sizeHint());
    const auto size = fitToScreen(dialog->size().boundedTo(room), area.size());
    if (dialog->size() != size)
      dialog->resize(size);
    if (QGuiApplication::platformName().startsWith(QLatin1String("wayland")))
      return false;
    // The workbench draws its own title. On Cocoa the native frame may
    // still include space for a system caption while the dialog is hidden.
    const auto bounds = dialog->windowFlags().testFlag(Qt::FramelessWindowHint)
                            ? dialog->geometry()
                            : dialog->frameGeometry();
    const QPoint origin = paneDialogPosition(center, bounds.size(),
                                             pane->window()->geometry(), area);
    dialog->move(dialog->pos() + (origin - bounds.topLeft()));
    return false;
  }
};

class DialogOwner final : public QObject {
public:
  DialogOwner(QDialog *dialog, QWidget *source, Session *session)
      : QObject(dialog), Dialog(dialog), Source(source) {
    setObjectName(QLatin1String(OwnerName));
    if (session)
      connect(session, &Session::unloaded, this, [this] { Dialog->reject(); });
    for (auto *parent = source; parent; parent = parent->parentWidget())
      if (auto *dock =
              qobject_cast<KDDockWidgets::QtWidgets::DockWidget *>(parent)) {
        connect(dock, &KDDockWidgets::QtWidgets::DockWidget::isOpenChanged,
                this, [this](bool open) {
                  if (!open)
                    Dialog->reject();
                });
        break;
      }
    if (auto *parent = qobject_cast<QDialog *>(source))
      connect(parent, &QDialog::finished, this, [this] { Dialog->reject(); });
    qApp->installEventFilter(this);
  }

  ~DialogOwner() override { qApp->removeEventFilter(this); }

private:
  bool eventFilter(QObject *object, QEvent *event) override {
    // A floating native owner may be destroyed before the queued update.
    // Detach while the old ancestry still exists: Windows destroys owned
    // windows with their owner even when the QObject parent survives.
    if (event->type() == QEvent::ParentAboutToChange)
      if (auto *widget = qobject_cast<QWidget *>(object);
          widget && (widget == Source || widget->isAncestorOf(Source)))
        if (auto *window = Dialog->windowHandle())
          setTransientOwner(window, nullptr);
    // Wait until the destination window exists, including grouped docking.
    if (event->type() == QEvent::ParentChange || event->type() == QEvent::Show)
      if (auto *widget = qobject_cast<QWidget *>(object);
          widget && (widget == Source || widget->isAncestorOf(Source)))
        QTimer::singleShot(0, this, [this] {
          if (Dialog->isVisible())
            if (auto *window = Dialog->windowHandle())
              setTransientOwner(window, Source->window()->windowHandle());
        });
    return false;
  }

  QDialog *Dialog;
  QWidget *Source;
};
} // namespace

void showModelessDialog(QDialog *dialog, QWidget *source, Session *session) {
  if (auto *owner = dialog->findChild<QObject *>(QLatin1String(OwnerName),
                                                 Qt::FindDirectChildrenOnly))
    delete owner;
  if (!dialog->objectName().isEmpty())
    for (auto *previous : source->findChildren<QDialog *>(
             dialog->objectName(), Qt::FindDirectChildrenOnly))
      if (previous != dialog && previous->isVisible())
        previous->reject();
  if (dialog->parentWidget() != source)
    dialog->setParent(source, dialog->windowFlags());
  dialog->setWindowModality(Qt::NonModal);
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  new DialogOwner(dialog, source, session);
  // When the caller already placed the frame, attach our caption before
  // Qt adds the native one to the requested position on first show.
  if (dialog->testAttribute(Qt::WA_Moved))
    dialog->ensurePolished();
  PanePlacement placement;
  dialog->installEventFilter(&placement);
  dialog->show();
  dialog->removeEventFilter(&placement);
  dialog->raise();
  dialog->activateWindow();
}
} // namespace neverd::gui
