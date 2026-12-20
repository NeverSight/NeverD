//===- NativePickerGtk.cpp - GtkFileChooserDialog automation -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Select files and directories in Qt's GTK 3 platform dialog.
//===----------------------------------------------------------------------===//

#include "NativePicker.h"

#include <QFileInfo>
#include <QGuiApplication>
#include <QScopeGuard>
#include <QWindow>
#include <QtTest>
#include <gtk/gtk.h>

namespace {
GtkFileChooser *visibleChooser() {
  GList *windows = gtk_window_list_toplevels();
  GtkFileChooser *result = nullptr;
  for (auto *item = windows; item; item = item->next) {
    if (GTK_IS_FILE_CHOOSER_DIALOG(item->data) &&
        gtk_widget_get_mapped(GTK_WIDGET(item->data))) {
      result = GTK_FILE_CHOOSER(item->data);
      break;
    }
  }
  g_list_free(windows);
  return result;
}

// GTK runs the overwrite question in a nested gtk_dialog_run(). Operate
// its mapped button from that loop, not the chooser's confirm-overwrite
// signal (which would bypass the system question).
struct OverwritePrompt {
  GtkFileChooser *Chooser;
  QString Name;
  int Response;
  bool Clicked = false;
};

gboolean answerOverwrite(gpointer data) {
  auto &prompt = *static_cast<OverwritePrompt *>(data);
  if (prompt.Clicked)
    return G_SOURCE_CONTINUE;
  auto *windows = gtk_window_list_toplevels();
  const auto cleanup = qScopeGuard([&] { g_list_free(windows); });
  for (auto *item = windows; item; item = item->next) {
    auto *dialog = GTK_WIDGET(item->data);
    if (!GTK_IS_MESSAGE_DIALOG(dialog) || !gtk_widget_get_mapped(dialog) ||
        gtk_window_get_transient_for(GTK_WINDOW(dialog)) !=
            GTK_WINDOW(prompt.Chooser))
      continue;
    gchar *message = nullptr;
    g_object_get(dialog, "text", &message, nullptr);
    const bool matches = QString::fromUtf8(message).contains(prompt.Name);
    g_free(message);
    auto *button =
        gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), prompt.Response);
    if (matches && GTK_IS_BUTTON(button) && gtk_widget_get_mapped(button) &&
        gtk_widget_is_sensitive(button)) {
      prompt.Clicked = true;
      gtk_button_clicked(GTK_BUTTON(button));
      break;
    }
  }
  return G_SOURCE_CONTINUE;
}
} // namespace

void driveNativePicker(QWindow *owner, PickerMode kind, PickerResponse response,
                       const QString &path) {
  QTRY_VERIFY2(visibleChooser(), "No mapped GTK file chooser");
  auto *chooser = visibleChooser();
  const auto action = kind == PickerMode::Save ? GTK_FILE_CHOOSER_ACTION_SAVE
                      : kind == PickerMode::Open
                          ? GTK_FILE_CHOOSER_ACTION_OPEN
                          : GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER;
  QCOMPARE(gtk_file_chooser_get_action(chooser), action);
  if (!path.isEmpty()) {
    if (kind == PickerMode::Save) {
      const QFileInfo info(path);
      QVERIFY(gtk_file_chooser_set_current_folder(
          chooser, qUtf8Printable(info.absolutePath())));
      gtk_file_chooser_set_current_name(chooser,
                                        qUtf8Printable(info.fileName()));
    } else {
      QVERIFY(gtk_file_chooser_select_filename(chooser, qUtf8Printable(path)));
    }
    // GTK resolves the new directory and selection asynchronously.
    const auto selected = [chooser] {
      auto *filename = gtk_file_chooser_get_filename(chooser);
      const auto value = QString::fromUtf8(filename);
      g_free(filename);
      return value;
    };
    QTRY_COMPARE(selected(), path);
  }
  auto *button = gtk_dialog_get_widget_for_response(
      GTK_DIALOG(chooser), response == PickerResponse::Cancel
                               ? GTK_RESPONSE_CANCEL
                               : GTK_RESPONSE_OK);
  QVERIFY(GTK_IS_BUTTON(button));
  QTRY_VERIFY(gtk_widget_is_sensitive(button));
  auto *display = gtk_widget_get_display(GTK_WIDGET(chooser));
  if (response == PickerResponse::CancelOverwrite ||
      response == PickerResponse::ConfirmOverwrite) {
    QVERIFY(gtk_file_chooser_get_do_overwrite_confirmation(chooser));
    const bool cancel = response == PickerResponse::CancelOverwrite;
    OverwritePrompt prompt{chooser, QFileInfo(path).fileName(),
                           cancel ? GTK_RESPONSE_CANCEL : GTK_RESPONSE_ACCEPT};
    const auto timer = g_timeout_add(20, answerOverwrite, &prompt);
    const auto stop = qScopeGuard([&] { g_source_remove(timer); });
    gtk_button_clicked(GTK_BUTTON(button));
    QTRY_VERIFY2(prompt.Clicked,
                 "No GTK overwrite prompt for the selected key");
    if (cancel) {
      QCOMPARE(visibleChooser(), chooser);
      return;
    }
  } else {
    gtk_button_clicked(GTK_BUTTON(button));
  }

  // GTK and Qt use separate X connections. A response can reach QML
  // before the unmap/focus events reach Qt. Xvfb has no window manager
  // to reactivate the owner for the next click.
  QTRY_VERIFY(!visibleChooser());
  gdk_display_sync(display);
  QGuiApplication::sync();
  owner->requestActivate();
  QVERIFY(QTest::qWaitForWindowActive(owner));
}
