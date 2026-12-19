//===- NativePickerMac.mm - AppKit save and open panel automation --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Drive the AppKit sheet attached to the Tool Center window.
//===----------------------------------------------------------------------===//

#include "NativePicker.h"

#include <AppKit/AppKit.h>
#include <Carbon/Carbon.h>
#include <CoreGraphics/CoreGraphics.h>
#include <QFileInfo>
#include <QWindow>
#include <QtTest>
#include <unistd.h>

void driveNativePicker(QWindow *owner, PickerMode kind, PickerResponse response,
                       const QString &path) {
  auto *view = reinterpret_cast<NSView *>(owner->winId());
  QTRY_VERIFY([view.window.attachedSheet isKindOfClass:NSSavePanel.class]);
  auto *panel = static_cast<NSSavePanel *>(view.window.attachedSheet);
  QTRY_VERIFY(panel.visible && panel.keyWindow);
  const bool open = [panel isKindOfClass:NSOpenPanel.class];
  QCOMPARE(open, kind != PickerMode::Save);
  if (open) {
    auto *picker = static_cast<NSOpenPanel *>(panel);
    QCOMPARE(bool(picker.canChooseDirectories), kind == PickerMode::Folder);
    QCOMPARE(bool(picker.canChooseFiles), kind == PickerMode::Open);
  }
  // AppKit hosts the panel out of process. Use the hosted desktop's
  // existing test permission, never request it or change privacy settings.
  QVERIFY2(CGPreflightPostEventAccess(),
           "No hosted keyboard automation permission");
  const auto active = [&] {
    return NSApp.active &&
           NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier ==
               getpid() &&
           view.window.attachedSheet == panel && panel.keyWindow &&
           panel.visible;
  };
  QTRY_VERIFY(active());
  // AppKit can expose the key sheet before its opening animation
  // enables the default button. Pump events through that interval.
  QTest::qWait(1000);
  const auto key = [&](CGKeyCode code, UniChar character = 0) {
    QVERIFY(active());
    for (bool down : {true, false}) {
      auto event = CGEventCreateKeyboardEvent(nullptr, code, down);
      QVERIFY(event);
      if (character)
        CGEventKeyboardSetUnicodeString(event, 1, &character);
      CGEventPost(kCGHIDEventTap, event);
      CFRelease(event);
    }
  };
  if (path.isEmpty()) {
    QVERIFY(response == PickerResponse::Cancel);
    key(kVK_Escape);
    return;
  }

  // The sheet starts in the fixture parent. Type into the name editor
  // (Save) or use the file list's type-to-select (Open/Choose).
  const QFileInfo item(path);
  QTRY_COMPARE(QString::fromNSString(panel.directoryURL.path),
               item.absolutePath());
  for (const auto ch : item.completeBaseName())
    key(kVK_ANSI_A, ch.unicode());
  if (open) {
    QTRY_COMPARE(QString::fromNSString(panel.URL.path), path);
  } else {
    QTRY_COMPARE(QString::fromNSString(panel.nameFieldStringValue),
                 item.completeBaseName());
  }
  key(response == PickerResponse::Cancel ? kVK_Escape : kVK_Return);
}
