//===- ChatDialog.h - Transient workbench chat dialogs ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#pragma once

#include <QDialog>

namespace neverd::gui::pluginui {

// Keep the actual chat window as the modal parent without blocking the event
// loop. On macOS open() can reparent an already framed dialog as Qt::Sheet,
// restoring an opaque native background and shadow around the workbench frame.
inline void showChatDialog(QDialog &dialog) {
  dialog.setAttribute(Qt::WA_DeleteOnClose);
  dialog.setWindowModality(Qt::WindowModal);
  dialog.show();
}

} // namespace neverd::gui::pluginui
