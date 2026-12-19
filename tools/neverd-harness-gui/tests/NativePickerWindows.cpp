//===- NativePickerWindows.cpp - Common Item Dialog automation -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Operate the Common Item Dialog owned by the Tool Center window.
//===----------------------------------------------------------------------===//

#include "NativePicker.h"

#include <QDir>
#include <QWindow>
#include <QtCore/qt_windows.h>
#include <QtTest>
#include <cwchar>
#include <dlgs.h>
#include <string>

namespace {
bool hasClass(HWND window, const wchar_t *name) {
  wchar_t buffer[64];
  return GetClassNameW(window, buffer, 64) && !std::wcscmp(buffer, name);
}

HWND ownedDialog(HWND owner) {
  // Qt opens the Common Item Dialog on a separate thread. The owner's
  // enabled popup can refer to a different window when reopening.
  struct Search {
    HWND Owner;
    HWND Dialog;
  } search{owner, nullptr};
  EnumWindows(
      [](HWND window, LPARAM data) -> BOOL {
        auto &target = *reinterpret_cast<Search *>(data);
        DWORD process = 0;
        GetWindowThreadProcessId(window, &process);
        if (process == GetCurrentProcessId() &&
            GetWindow(window, GW_OWNER) == target.Owner &&
            IsWindowVisible(window) && hasClass(window, L"#32770")) {
          target.Dialog = window;
          return FALSE;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&search));
  return search.Dialog;
}

HWND nameField(HWND dialog, PickerMode kind) {
  // FOS_PICKFOLDERS uses a direct Edit. File dialogs nest the name
  // under a ComboBox. Never type in Explorer's search field.
  if (kind == PickerMode::Folder) {
    const auto field = GetDlgItem(dialog, edt1);
    return IsWindowVisible(field) && hasClass(field, L"Edit") ? field : nullptr;
  }
  HWND field = nullptr;
  EnumChildWindows(
      dialog,
      [](HWND child, LPARAM data) -> BOOL {
        if (IsWindowVisible(child) && hasClass(child, L"Edit") &&
            hasClass(GetParent(child), L"ComboBox")) {
          *reinterpret_cast<HWND *>(data) = child;
          return FALSE;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&field));
  return field;
}
} // namespace

void driveNativePicker(QWindow *owner, PickerMode kind, PickerResponse response,
                       const QString &path) {
  const auto parent = reinterpret_cast<HWND>(owner->winId());
  QTRY_VERIFY2(ownedDialog(parent), "No owned Windows Common Item Dialog");
  const auto dialog = ownedDialog(parent);
  QTRY_VERIFY2(nameField(dialog, kind), "No file or folder name control");
  // The shell exposes controls before activation. BM_CLICK can be
  // ignored until the dialog owns focus on its STA thread.
  const auto active = [dialog] {
    GUITHREADINFO info{sizeof(GUITHREADINFO)};
    const auto thread = GetWindowThreadProcessId(dialog, nullptr);
    return thread && GetGUIThreadInfo(thread, &info) &&
           info.hwndActive == dialog && IsChild(dialog, info.hwndFocus);
  };
  QTRY_VERIFY(active());
  const auto button =
      GetDlgItem(dialog, response == PickerResponse::Cancel ? IDCANCEL : IDOK);
  QVERIFY(button);
  if (!path.isEmpty()) {
    // Let the initial directory load finish before editing the name.
    QTest::qWait(500);
    const auto field = nameField(dialog, kind);
    QVERIFY(field);
    const auto text = QDir::toNativeSeparators(path).toStdWString();
    DWORD_PTR accepted = 0;
    QVERIFY(SendMessageTimeoutW(field, WM_SETTEXT, 0,
                                reinterpret_cast<LPARAM>(text.c_str()),
                                SMTO_ABORTIFHUNG, 3000, &accepted));
    QVERIFY(accepted);
    std::wstring current(text.size() + 1, 0);
    const auto count =
        GetWindowTextW(field, current.data(), int(current.size()));
    current.resize(count);
    QVERIFY(current == text);
  }
  QTRY_VERIFY(active() && IsWindowEnabled(button));
  QVERIFY(PostMessageW(button, BM_CLICK, 0, 0));
}
