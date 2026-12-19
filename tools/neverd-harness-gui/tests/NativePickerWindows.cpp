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

// The hosted English Common Item Dialog uses nested DirectUI buttons
// with ID 0, not IDYES/IDNO children of the file dialog.
HWND overwriteButton(HWND dialog, bool replace) {
  const auto prompt = ownedDialog(dialog);
  wchar_t title[64];
  if (!prompt || IsWindowEnabled(dialog) ||
      !GetWindowTextW(prompt, title, 64) ||
      std::wcscmp(title, L"Confirm Save As"))
    return nullptr;
  struct Buttons {
    HWND Yes = nullptr;
    HWND No = nullptr;
  } buttons;
  EnumChildWindows(
      prompt,
      [](HWND child, LPARAM data) -> BOOL {
        wchar_t label[32];
        if (IsWindowVisible(child) && IsWindowEnabled(child) &&
            hasClass(child, L"Button") && GetWindowTextW(child, label, 32)) {
          auto &found = *reinterpret_cast<Buttons *>(data);
          if (!std::wcscmp(label, L"&Yes"))
            found.Yes = child;
          if (!std::wcscmp(label, L"&No"))
            found.No = child;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&buttons));
  if (!buttons.Yes || !buttons.No)
    return nullptr;
  return replace ? buttons.Yes : buttons.No;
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
  const bool overwrite = response == PickerResponse::CancelOverwrite ||
                         response == PickerResponse::ConfirmOverwrite;
  if (!path.isEmpty()) {
    // Let the initial directory load finish before editing the name.
    QTest::qWait(500);
    const auto field = nameField(dialog, kind);
    QVERIFY(field);
    const auto text = QDir::toNativeSeparators(path).toStdWString();
    if (overwrite) {
      // WM_SETTEXT can leave the shell's previous Save selection active.
      // Edit the selected name to trigger the question for the new file.
      QVERIFY(SendMessageTimeoutW(field, EM_SETSEL, 0, -1, SMTO_ABORTIFHUNG,
                                  3000, nullptr));
      QVERIFY(SendMessageTimeoutW(field, EM_REPLACESEL, TRUE,
                                  reinterpret_cast<LPARAM>(text.c_str()),
                                  SMTO_ABORTIFHUNG, 3000, nullptr));
    } else {
      // The folder edit's input limit truncates long paths with EM_REPLACESEL.
      DWORD_PTR accepted = 0;
      QVERIFY(SendMessageTimeoutW(field, WM_SETTEXT, 0,
                                  reinterpret_cast<LPARAM>(text.c_str()),
                                  SMTO_ABORTIFHUNG, 3000, &accepted));
      QVERIFY(accepted);
    }
    std::wstring current(text.size() + 1, 0);
    const auto count =
        GetWindowTextW(field, current.data(), int(current.size()));
    current.resize(count);
    QVERIFY(current == text);
  }
  QTRY_VERIFY(active() && IsWindowEnabled(button));
  QVERIFY(PostMessageW(button, BM_CLICK, 0, 0));
  if (overwrite) {
    const bool replace = response == PickerResponse::ConfirmOverwrite;
    QTRY_VERIFY2(overwriteButton(dialog, replace),
                 "No owned Confirm Save As question");
    const auto answer = overwriteButton(dialog, replace);
    QVERIFY(answer && PostMessageW(answer, BM_CLICK, 0, 0));
    QTRY_VERIFY(!IsWindowVisible(answer));
    if (!replace)
      QTRY_VERIFY(IsWindowEnabled(dialog) && active());
  }
}
