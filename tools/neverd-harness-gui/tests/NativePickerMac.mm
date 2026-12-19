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
#include <ApplicationServices/ApplicationServices.h>
#include <Carbon/Carbon.h>
#include <CoreGraphics/CoreGraphics.h>
#include <QFileInfo>
#include <QWindow>
#include <QtTest>
#include <unistd.h>

namespace {
id attribute(id element, CFStringRef key) {
  CFTypeRef value = nullptr;
  if (AXUIElementCopyAttributeValue((AXUIElementRef)element, key, &value) !=
      kAXErrorSuccess)
    return nil;
  return [(id)value autorelease];
}

// AppKit hosts the question remotely. Look only under this process's
// Save sheet, and require both buttons and the actual fixture name.
id overwriteButton(NSString *name, bool replace) {
  id app = [(id)AXUIElementCreateApplication(getpid()) autorelease];
  for (id window in attribute(app, kAXWindowsAttribute)) {
    for (id panel in attribute(window, kAXChildrenAttribute)) {
      if (![attribute(panel, kAXRoleAttribute) isEqual:@"AXSheet"])
        continue;
      for (id sheet in attribute(panel, kAXChildrenAttribute)) {
        if (![attribute(sheet, kAXRoleAttribute) isEqual:@"AXSheet"])
          continue;
        id cancel = nil, confirm = nil;
        bool matches = false;
        for (id child in attribute(sheet, kAXChildrenAttribute)) {
          id role = attribute(child, kAXRoleAttribute);
          if ([role isEqual:@"AXStaticText"])
            matches |=
                [attribute(child, kAXValueAttribute) containsString:name];
          if (![role isEqual:@"AXButton"])
            continue;
          id title = attribute(child, kAXTitleAttribute);
          if ([title isEqual:@"Cancel"])
            cancel = child;
          if ([title isEqual:@"Replace"])
            confirm = child;
        }
        if (matches && cancel && confirm)
          return replace ? confirm : cancel;
      }
    }
  }
  return nil;
}
} // namespace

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
  // Qt adds defaultSuffix after acceptance. AppKit must see the full
  // existing filename before Save to present its own question.
  const bool overwrite = response == PickerResponse::CancelOverwrite ||
                         response == PickerResponse::ConfirmOverwrite;
  const auto name = overwrite ? item.fileName() : item.completeBaseName();
  for (const auto ch : name)
    key(kVK_ANSI_A, ch.unicode());
  if (open) {
    QTRY_COMPARE(QString::fromNSString(panel.URL.path), path);
  } else {
    QTRY_COMPARE(QString::fromNSString(panel.nameFieldStringValue), name);
  }
  key(response == PickerResponse::Cancel ? kVK_Escape : kVK_Return);
  if (overwrite) {
    QVERIFY2(AXIsProcessTrusted(), "No hosted accessibility permission");
    QTRY_VERIFY(panel.attachedSheet.visible && panel.attachedSheet.keyWindow);
    const bool replace = response == PickerResponse::ConfirmOverwrite;
    const auto button = [&] {
      return overwriteButton(name.toNSString(), replace);
    };
    QTRY_VERIFY2(button(), "No AppKit overwrite sheet for the selected key");
    // A synchronous AXPress can block the host of the remote sheet.
    // Let it settle, then click the actual button at its AX coordinates.
    QTest::qWait(500);
    id answer = button();
    QVERIFY(answer && [attribute(answer, kAXEnabledAttribute) boolValue]);
    CGPoint point;
    CGSize size;
    auto position = (AXValueRef)attribute(answer, kAXPositionAttribute);
    auto bounds = (AXValueRef)attribute(answer, kAXSizeAttribute);
    QVERIFY(position && AXValueGetValue(position, kAXValueTypeCGPoint, &point));
    QVERIFY(bounds && AXValueGetValue(bounds, kAXValueTypeCGSize, &size));
    point.x += size.width / 2;
    point.y += size.height / 2;
    NSPoint screen = NSMakePoint(
        point.x, NSMaxY(NSScreen.screens.firstObject.frame) - point.y);
    QVERIFY(
        NSApp.active && view.window.attachedSheet == panel &&
        panel.attachedSheet.keyWindow &&
        NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier ==
            getpid() &&
        NSPointInRect(screen, panel.attachedSheet.frame));
    for (const auto type : {kCGEventLeftMouseDown, kCGEventLeftMouseUp}) {
      auto event =
          CGEventCreateMouseEvent(nullptr, type, point, kCGMouseButtonLeft);
      QVERIFY(event);
      CGEventPost(kCGHIDEventTap, event);
      CFRelease(event);
    }
    if (!replace)
      QTRY_VERIFY(!panel.attachedSheet && active());
  }
}
