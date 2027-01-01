//===- TerminalMouse.cpp - Mouse navigation ------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Route optional terminal mouse input through the same actions as the
/// keyboard.

#include "TerminalScreen.h"

#include <algorithm>

namespace neverd::harness::terminal {
using ftxui::Mouse;

Element WorkspaceScreen::clickable(Element content, QString id, Action run) {
  if (!State.mouse)
    return content;
  const auto page = Current;
  auto &target = ClickTargets.emplace_back(
      ClickTarget{{}, std::move(id), [this, page, run = std::move(run)] {
                    if (Current == page)
                      run();
                  }});
  return content | ftxui::reflect(target.Bounds);
}

Element WorkspaceScreen::listItem(Element row, int index,
                                  const QString &caption) {
  if (!State.mouse)
    return row;
  const auto id = QString::number(index) + " " + caption;
  return clickable(std::move(row), id, [this, index, caption] {
    // A provider listing or a queue can change while a click is in flight.
    // Never apply the click to the replacement item at the same index.
    if (!Client.connected())
      return;
    if (Current == Page::Search) {
      if (SearchDirty || static_cast<size_t>(index) >= SearchHits.size())
        return;
    } else {
      auto matching = matches();
      if (static_cast<size_t>(index) >= matching.size() ||
          Choices[matching[index]].Label != caption)
        return;
    }
    Selected = index;
    handle(Event::Return);
  });
}

Element WorkspaceScreen::commandLink(Element content, const QString &command) {
  if (!State.mouse)
    return content;
  return clickable(std::move(content), "command-" + command,
                   [this, command, origin = chatKey()] {
                     if (!Client.connected() || Ticket ||
                         Current != Page::Chat || chatKey() != origin)
                       return;
                     // Look up the current command to honor context, pending
                     // sends and permissions just as the keyboard palette does.
                     actions();
                     for (size_t index = 0; index < Choices.size(); ++index)
                       if (Choices[index].Command == command) {
                         executeChoice(index);
                         return;
                       }
                     chat();
                   });
}

Element WorkspaceScreen::shortcut(Element content, const QString &key) {
  if (!State.mouse)
    return content;
  if (Guide && key == "Ctrl-U")
    return clickable(std::move(content), "guide-clear",
                     [this] { handle(Event::CtrlU); });
  if (key == "/" && Current == Page::Chat)
    return shortcut(std::move(content), "Ctrl-P");
  // Only map visible key names. Approval and destructive confirmation
  // responses must still be given explicitly on the keyboard.
  static const QMap<QString, Event> actions{{"F1", Event::F1},
                                            {"F2", Event::F2},
                                            {"F3", Event::F3},
                                            {"F4", Event::F4},
                                            {"F5", Event::F5},
                                            {"F6", Event::F6},
                                            {"F7", Event::F7},
                                            {"F8", Event::F8},
                                            {"F9", Event::F9},
                                            {"F10", Event::F10},
                                            {"Esc", Event::Escape},
                                            {"Enter", Event::Return},
                                            {"Tab", Event::Tab},
                                            {"Ctrl-B", Event::CtrlB},
                                            {"Ctrl-F", Event::CtrlF},
                                            {"Ctrl-G", Event::CtrlG},
                                            {"Ctrl-K", Event::CtrlK},
                                            {"Ctrl-L", Event::CtrlL},
                                            {"Ctrl-N", Event::CtrlN},
                                            {"Ctrl-O", Event::CtrlO},
                                            {"Ctrl-P", Event::CtrlP},
                                            {"Ctrl-R", Event::CtrlR},
                                            {"Ctrl-S", Event::CtrlS},
                                            {"Ctrl-T", Event::CtrlT},
                                            {"Alt-Z", Event::AltZ},
                                            {"Ctrl-Y", Event::CtrlY},
                                            {"Alt-G", Event::AltG},
                                            {"←", Event::ArrowLeft},
                                            {"→", Event::ArrowRight},
                                            {"↑", Event::ArrowUp},
                                            {"Space", Event::Character(" ")}};
  if (auto it = actions.constFind(key); it != actions.cend())
    return clickable(std::move(content), "key-" + key,
                     [this, event = it.value()] { handle(event); });
  if (Current == Page::Reader && !ReaderFinding) {
    for (const auto &entry : ReaderKeys)
      if (entry.enabled() && entry.Hint.section(' ', 0, 0) == key)
        return clickable(std::move(content), Title + key,
                         [this, event = entry.Key] { handle(event); });
  }
  if (Current == Page::Reader && !EvidenceId.isEmpty() &&
      (key == "N" || key == "P" || key == "R" || key == "A"))
    return clickable(std::move(content), EvidenceId + key, [this, key] {
      handle(Event::Character(key.toStdString()));
    });
  return content;
}

void WorkspaceScreen::scrollTranscript(int lines) {
  Located.reset();
  const int end = std::max(0, static_cast<int>(Transcript.size()) - PageRows);
  Top = std::clamp(Top + lines, 0, end);
  Follow = Top == end;
}

void WorkspaceScreen::handleMouse(const Mouse &mouse) {
  if (mouse.control || mouse.shift || mouse.meta) {
    Press.reset();
    if (Mark && Mark->Dragging)
      Mark.reset();
    return;
  }
  if (dragPassage(mouse) || dragImage(mouse))
    return;
  if ((mouse.button == Mouse::WheelUp || mouse.button == Mouse::WheelDown) &&
      mouse.motion == Mouse::Pressed) {
    Press.reset();
    if (Mark)
      Mark->Dragging = false;
    const int step = mouse.button == Mouse::WheelUp ? -1 : 1;
    const int delta = step * std::min(3, PageRows);
    if (Guide)
      Guide->Top += step * std::min(3, Guide->Rows);
    else if (Current == Page::Chat)
      scrollTranscript(delta);
    else if (Current == Page::Image)
      handleImage(Event::Character(step < 0 ? '+' : '-'));
    else if (listPage() && Client.connected())
      handleList(step < 0 ? Event::ArrowUp : Event::ArrowDown);
    else if (Current == Page::Reader || Current == Page::Activity ||
             Current == Page::Approval || Current == Page::Confirm)
      ReaderTop = std::clamp(
          ReaderTop + delta, 0,
          std::max(0, static_cast<int>(ReaderLines.size()) - PageRows));
    else if (Current == Page::File && Client.connected())
      handleFile(step < 0 ? Event::ArrowUp : Event::ArrowDown);
    return;
  }

  // Use the cells actually laid out by FTXUI, even after wrapping, resizing
  // or switching to a language with double-width characters.
  if (mouse.button != Mouse::Left || mouse.motion == Mouse::Moved) {
    if (Press && (Press->X != mouse.x || Press->Y != mouse.y ||
                  mouse.button != Mouse::Left))
      Press.reset();
    return;
  }
  const auto down = std::exchange(Press, std::nullopt);
  for (const auto &target : ClickTargets) {
    if (!target.Bounds.Contain(mouse.x, mouse.y))
      continue;
    if (mouse.motion == Mouse::Pressed)
      Press = Click{Current, mouse.x, mouse.y, target.Id};
    else if (down && down->View == Current && down->X == mouse.x &&
             down->Y == mouse.y && down->Id == target.Id) {
      auto run = target.Run;
      run();
    }
    return;
  }
}
} // namespace neverd::harness::terminal
