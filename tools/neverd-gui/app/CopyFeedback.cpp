//===- CopyFeedback.cpp - Paired pane copy acknowledgement ----------------===//
//
//                         NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep the accessible command name and button geometry stable during feedback.
//===----------------------------------------------------------------------===//

#include "CopyFeedback.h"

#include "../Config.h"
#include "Icons.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QToolButton>

namespace neverd::gui {

CopyFeedback::CopyFeedback() {
  Timer.setSingleShot(true);
  QObject::connect(&Timer, &QTimer::timeout, &Timer, [this] { reset(); });
}

void CopyFeedback::copy(QToolButton *button, const QString &text) {
  QGuiApplication::clipboard()->setText(text);
  if (button != Current) {
    reset();
    Current = button;
    Idle = button->icon();
    button->setIcon(icon(QStringLiteral("copied")));
    button->setToolTip(
        QCoreApplication::translate("neverd::gui::CopyFeedback", "Copied"));
    button->setAccessibleDescription(button->toolTip());
  }
  Timer.start(limits::gui_config::kCopyFeedbackMs);
}

void CopyFeedback::reset() {
  Timer.stop();
  if (!Current)
    return;
  Current->setIcon(Idle);
  Current->setToolTip(Current->accessibleName());
  Current->setAccessibleDescription({});
  Current = nullptr;
}

} // namespace neverd::gui
