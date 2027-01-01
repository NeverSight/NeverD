//===- TerminalNavigation.cpp - Finding and revisiting context -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep links, search state and chat navigation local until explicitly
/// selected.

#include "TerminalScreen.h"
#include "platform/AppPaths.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTextBoundaryFinder>
#include <QUrl>
#include <algorithm>

namespace neverd::harness::terminal {
QStringList WorkspaceScreen::searchScopes() const {
  return {guiText("ChatFindBar", "All messages"),
          guiText("ChatFindBar", "Questions only"),
          guiText("ChatFindBar", "Replies only")};
}

void WorkspaceScreen::searchOptions() {
  const auto query = Filter;
  auto resume = [this, query] {
    search();
    Filter = query;
  };
  options({guiText("ChatFindBar", "Search options"),
           {{"scope", QString::number(SearchMode)}, {"case", MatchCase}},
           {{"scope",
             guiText("PromptSettings", "Scope"),
             {"0", "1", "2"},
             searchScopes()},
            {"case", guiText("ChatFindBar", "Match case")}},
           guiText("CodeEditor", "Find"),
           [this, resume](const QVariantMap &data) {
             SearchMode = data.value("scope").toInt();
             MatchCase = data.value("case").toBool();
             resume();
           },
           resume});
}

void WorkspaceScreen::readerSearch() {
  if (!ReaderFinding) {
    ReaderFinding = true;
    ReaderStart = ReaderTop;
    ReaderQuery.clear();
  }
  ReaderHits.clear();
  ReaderMatch = -1;
  if (ReaderQuery.isEmpty()) {
    ReaderTop = ReaderStart;
    return;
  }
  const auto body = plain(Body, true);
  // Body positions are UTF-16. The wrap cache uses UTF-8 byte positions.
  // Convert the disjoint intervals once, including matches across soft wraps.
  qsizetype pos = 0, bytes = 0;
  while (pos < body.size()) {
    const auto hit = body.indexOf(ReaderQuery, pos, Qt::CaseInsensitive);
    if (hit < 0)
      break;
    bytes += QStringView(body).sliced(pos, hit - pos).toUtf8().size();
    const auto start = bytes;
    pos = hit + ReaderQuery.size();
    bytes += QStringView(body).sliced(hit, ReaderQuery.size()).toUtf8().size();
    ReaderHits.emplaceBack(start, bytes);
  }
  if (!ReaderHits.isEmpty())
    findAgain(1);
}

void WorkspaceScreen::findAgain(int step) {
  if (ReaderHits.isEmpty())
    return;
  ReaderMatch = (ReaderMatch + step + ReaderHits.size()) % ReaderHits.size();
  // Ctrl-F can arrive with the key that opens the reader. Select the match
  // now and let the first layout position it using the new page's lines.
  if (!ReaderWidth || ReaderLines.empty())
    return;
  const auto hit = ReaderHits[ReaderMatch].first;
  const auto line =
      std::upper_bound(ReaderLines.begin(), ReaderLines.end(), hit,
                       [](qsizetype value, const Line &line) {
                         return value < line.SourceOffset;
                       });
  ReaderTop = std::max(0, static_cast<int>(line - ReaderLines.begin()) - 1 -
                              PageRows / 3);
}

bool WorkspaceScreen::handleReaderSearch(Event event) {
  if (event == Event::Escape) {
    ReaderFinding = false;
    ReaderHits.clear();
    ReaderMatch = -1;
    return true;
  }
  if (event == Event::CtrlF || event == Event::Return ||
      event == Event::ArrowDown || event == Event::Tab) {
    findAgain(1);
    return true;
  }
  if (event == Event::ArrowUp || event == Event::TabReverse) {
    findAgain(-1);
    return true;
  }
  if (event == Event::CtrlU)
    ReaderQuery.clear();
  else if (event == Event::Backspace) {
    QTextBoundaryFinder grapheme(QTextBoundaryFinder::Grapheme, ReaderQuery);
    grapheme.toEnd();
    const auto previous = grapheme.toPreviousBoundary();
    if (previous >= 0)
      ReaderQuery.truncate(previous);
  } else if (event.is_character())
    ReaderQuery += QString::fromStdString(event.character());
  else
    return false;
  if (!Pasting)
    readerSearch();
  return true;
}

void WorkspaceScreen::inactiveProject(QVariantMap project) {
  const auto name = field(project, "name"), path = field(project, "directory");
  picker(name);
  Back = [this] { workspace(); };
  choose(guiText("Main", "Try opening again") + "   ·   " + path, [this, path] {
    if (Client.openProject(path))
      switchChat(false);
  });
  choose(guiText("Main", "Remove project…"), [this, name, path] {
    confirm(
        guiText("Main", "Remove %1?").arg(name), path,
        [this, path] {
          if (Client.removeProject(path, false))
            workspace();
        },
        [this] { workspace(); });
  });
  if (project.value("records").toBool())
    choose(guiText("Main", "Remove and delete"), [this, path] {
      confirm(
          guiText("Main", "Remove and delete"),
          path + "\n\n" +
              guiText("Main", "Also delete the Harness's records of this "
                              "project (the .nd-harness folder)"),
          [this, path] {
            if (Client.removeProject(path, true))
              workspace();
          },
          [this] { workspace(); });
    });
  Feedback = field(project, "issue");
}

void WorkspaceScreen::messageSource(QVariantMap message) {
  messageLinks(field(message, "text"),
               [this, message] { messageActions(message); });
}

void WorkspaceScreen::messageLinks(QString text, Action back) {
  const auto title = TerminalText::tr("Links and file locations");
  picker(title);
  Back = std::move(back);
  // Keep a balanced pair in names such as "notes (2).md". An angle
  // destination may also have a Markdown title that is not part of the URL.
  static const QRegularExpression parse(
      R"rx(\[([^\[\]\r\n]+)\]\(((?:[^()\\\r\n]|\\[()]|\\(?![()])|\([^()\r\n]*\))+)\))rx"
      R"rx(|((?:nd-evidence|https?)://(?:[^\s<>()\]]|\([^\s()]*\))+))rx"
      R"rx(|(?:^|[\s\x60])([^\s\x60<>"\[\]]+\.[a-zA-Z0-9_]+:\d+(?::\d+)?))rx");
  auto iter = parse.globalMatch(text);
  QSet<QString> targets;
  while (iter.hasNext()) {
    const auto match = iter.next();
    auto link = (match.hasCaptured(2)   ? match.captured(2)
                 : match.hasCaptured(3) ? match.captured(3)
                                        : match.captured(4))
                    .trimmed();
    if (match.hasCaptured(2)) {
      static const QRegularExpression title(R"rx(\s+(?:"[^"]*"|'[^']*')$)rx");
      link.remove(title);
      if (link.startsWith('<') && link.endsWith('>'))
        link = link.mid(1, link.size() - 2);
      link.replace("\\(", "(").replace("\\)", ")");
    } else if (match.hasCaptured(3)) {
      while (!link.isEmpty() &&
             QStringLiteral(".,;!?。，；！？").contains(link.back()))
        link.chop(1);
    }
    if (link.isEmpty())
      continue;
    if (targets.contains(link))
      continue;
    targets.insert(link);
    auto label = match.captured(1);
    choose(label.isEmpty() ? link : label + "   ·   " + link,
           [this, link] { openLink(link); });
    const auto path = Client.fileLinkPath(link);
    if (!path.isEmpty()) {
      Choices.back().Details = [this, text, back = Back, link, path] {
        auto resume = [this, text, back, query = Filter, index = Selected] {
          messageLinks(text, back);
          Filter = query;
          Selected = index;
        };
        picker(path);
        Back = resume;
        const auto show = guiText("MarkdownView", "Show in folder");
        choose(show, [this, show, path, link, resume] {
          confirm(
              show, path,
              [this, path, link] {
                if (Client.fileLinkPath(link) != path) {
                  chat();
                  Feedback = guiText("neverd::harness::WorkspaceClient",
                                     "Could not show this file in its folder.");
                  return;
                }
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
                if (Client.revealFileLink(link, path))
                  chat();
#else
            // QDesktopServices needs a GUI application. Use the same
            // directory-only opener as the terminal project menu.
            openDesktop(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
#endif
              },
              resume);
        });
        choose(guiText("MarkdownView", "Copy file path"),
               [this, link, path, resume] {
                 if (Client.fileLinkPath(link) == path)
                   copyText(path, resume);
                 else
                   Feedback = guiText("neverd::harness::HarnessController",
                                      "The requested file changed.");
               });
      };
    }
  }
  choose(guiText("Main", "Search files or paste path:line:column"),
         [this, title] {
           ask(title, {}, [this](const QString &link) {
             if (!link.isEmpty())
               openLink(link);
             return false;
           });
         });
}

void WorkspaceScreen::openLink(const QString &href) {
  auto url = QUrl(href);
  if (url.scheme() == "nd-evidence") {
    readEvidence(href);
    return;
  }
  if (url.scheme() == "https" || url.scheme() == "http") {
    if (url.isValid() && !url.host().isEmpty() && url.userInfo().isEmpty())
      confirm(TerminalText::tr("Open in browser?"),
              url.toString(QUrl::FullyEncoded),
              [this, url] { openDesktop(url); });
    else
      Feedback = guiText("neverd::harness::HarnessController",
                         "Could not open the link.");
    return;
  }
  auto target = href;
  if (url.isLocalFile())
    target = url.toLocalFile();
  else if (url.isRelative())
    target = url.path();
  static const QRegularExpression line(R"(^L(\d+)(?:C(\d+))?$)");
  auto part = line.match(url.fragment());
  if (part.hasMatch()) {
    target += ":" + part.captured(1);
    if (part.hasCaptured(2))
      target += ":" + part.captured(2);
  }
  if (isRemotePath(href) || isRemotePath(target) || target.isEmpty()) {
    Feedback = guiText("neverd::harness::HarnessController",
                       "File links must point to an existing text file in the "
                       "current project.");
    return;
  }
  // ProjectText rejects links, paths outside the project, private data and
  // non-text files. A source link can never request creation or execution.
  openLocation(target, false);
}

void WorkspaceScreen::openDesktop(const QUrl &url) {
  const auto path = url.isLocalFile()
                        ? QDir::toNativeSeparators(url.toLocalFile())
                        : url.toString(QUrl::FullyEncoded);
  const bool local = url.isLocalFile();
  if (local && (isRemotePath(path) || !QFileInfo(path).isAbsolute() ||
                !QFileInfo(path).isDir()))
    return;
  if (!local && url.scheme() != "https" && url.scheme() != "http")
    return;
#ifdef Q_OS_WIN
  const auto root = qEnvironmentVariable("SystemRoot");
  const auto app = QDir::isAbsolutePath(root) && !isRemotePath(root)
                       ? QDir(root).absoluteFilePath("explorer.exe")
                       : QString{};
#elif defined(Q_OS_MACOS)
  const auto app = QStringLiteral("/usr/bin/open");
#else
  const auto app = QStandardPaths::findExecutable("xdg-open");
#endif
  QProcess open;
  open.setProgram(app);
  open.setArguments({path});
  open.setStandardOutputFile(QProcess::nullDevice());
  open.setStandardErrorFile(QProcess::nullDevice());
  open.setStandardInputFile(QProcess::nullDevice());
  if (!app.isEmpty() && open.startDetached()) {
    if (!CheckingSubscription)
      chat();
    return;
  }
  if (CheckingSubscription) {
    Feedback = guiText("neverd::harness::HarnessController",
                       "Could not open the link.");
    return;
  }
  details(
      guiText("neverd::harness::HarnessController", "Could not open the link."),
      path, guiText("ChatTranscript", "Copy"),
      [this, path] { copyText(path); });
}

void WorkspaceScreen::nextChat(int delta) {
  for (const auto &project : Client.projects()) {
    const auto row = project.toMap();
    if (field(row, "id") != ProjectId)
      continue;
    const auto list = row.value("sessions").toList();
    for (qsizetype i = 0; i < list.size(); ++i) {
      if (field(list[i].toMap(), "id") != SessionId)
        continue;
      const auto target = (i + delta + list.size()) % list.size();
      openSession(ProjectId, field(list[target].toMap(), "id"));
      return;
    }
  }
}

void WorkspaceScreen::saveLocation() {
  if (ProjectId.isEmpty() || Revisiting)
    return;
  if (PreviousChats.empty() || PreviousChats.last() != chatKey())
    PreviousChats.append(chatKey());
  if (PreviousChats.size() > 64)
    PreviousChats.removeFirst();
  NextChats.clear();
}

void WorkspaceScreen::revisitChat(bool next) {
  auto &from = next ? NextChats : PreviousChats;
  auto &to = next ? PreviousChats : NextChats;
  while (!from.empty()) {
    const auto target = from.takeLast();
    if (target == chatKey())
      continue;
    const auto [project, chatId, sideId] = target;
    const auto here = chatKey();
    if (!Client.selectSession(project, chatId))
      continue;
    to.append(here);
    Revisiting = true;
    switchChat(!sideId.isEmpty() && Client.selectSideChat(sideId));
    Revisiting = false;
    return;
  }
  chat();
}
} // namespace neverd::harness::terminal
