//===- Terminal.h - Interactive Harness terminal front end ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Run a terminal workspace for an initialized Harness client.

#ifndef NEVERD_TOOLS_HARNESS_TUI_TERMINAL_H
#define NEVERD_TOOLS_HARNESS_TUI_TERMINAL_H

#include "client/ProjectText.h"

#include <QMap>
#include <QStringList>
#include <QVariantMap>
#include <string>
#include <tuple>
#include <utility>

namespace neverd::harness {
class WorkspaceClient;
struct OpenFile {
  ProjectText Document;
  std::string Text, Saved;
  QList<std::pair<std::string, int>> Undo, Redo;
  QStringList Objects;
  int Cursor = 0;
  QString FindLines, DetectedMode, SelectedMode;
  const QString &codeMode() const {
    return SelectedMode.isEmpty() ? DetectedMode : SelectedMode;
  }
  bool Wrap = false;
  bool modified() const { return Document.newFile() || Text != Saved; }
};

struct TerminalState {
  struct PassageDraft {
    QString id, text, saved;
    QVariantMap anchor;
    bool operator==(const PassageDraft &) const = default;
  };
  using ChatKey = std::tuple<QString, QString, QString>;
  QMap<QString, OpenFile> files;
  bool reconnect = false;
  bool mouse = false;
  bool steerOnEnter = false;
  QString installUpdate, updateProgram;
  QString directory, project, session, side;
  QMap<ChatKey, QStringList> interruptedDrafts;
  QMap<ChatKey, QList<PassageDraft>> interruptedFollowUps;
};
int runTerminal(WorkspaceClient &client, TerminalState &state);

// Clipboard access requires Qt's window system integration. Start it only on
// an explicit paste, in an isolated process, never in the terminal event loop.
inline constexpr char ClipboardReader[] = "--clipboard-image-pipe";
int serveClipboardImage(int argc, char **argv);
QByteArray clipboardImage();
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_TUI_TERMINAL_H
