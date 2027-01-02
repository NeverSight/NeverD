//===- Terminal.cpp - Interactive Harness terminal front end --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Project and session navigation, live conversation, and evidence inspection.

#include "TerminalActivity.h"
#include "TerminalEditor.h"
#include "TerminalLine.h"
#include "TerminalPalette.h"
#include "TerminalScreen.h"
#include "models/ModelProfile.h"
#include "platform/Translation.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QRegularExpression>
#include <QTextBoundaryFinder>
#include <QTimer>
#include <QTranslator>
#include <QVariantMap>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <ftxui/component/app.hpp>
#include <ftxui/component/component.hpp>
#include <ftxui/component/component_options.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/loop.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd::harness {
namespace terminal {
using namespace ftxui;
using namespace palette;

QString field(const QVariantMap &row, const char *key) {
  return row.value(QLatin1String(key)).toString();
}

QString localStamp(const QString &utc, bool compact) {
  const auto at = QDateTime::fromString(utc, Qt::ISODate).toLocalTime();
  if (!at.isValid())
    return utc;
  const QLocale locale(interfaceLanguage());
  if (!compact)
    return locale.toString(at, QLocale::ShortFormat);
  if (at.date() == QDate::currentDate())
    return locale.toString(at.time(), QLocale::ShortFormat);
  return locale.toString(at.date(), QLocale::ShortFormat);
}

// Only the renderer writes terminal controls. File names, evidence, tool
// output and saved chat text cross this boundary as display text.
QString plain(QString value, bool multiline) {
  value.replace("\r\n", "\n");
  value.replace('\t', "    ");
  for (auto &character : value) {
    if (character == '\n' && multiline)
      continue;
    if (character.category() == QChar::Other_Control)
      character = ' ';
  }
  return value;
}

// Return the UTF-8 offset of the next paragraph in a searchable document.
qsizetype appendLines(std::vector<Line> &lines, const QString &value, int width,
                      LineKind style = LineKind::Text, qsizetype offset = 0,
                      QString language = {}, bool compact = false,
                      int titleSuffixWidth = 0) {
  const bool conversation = language.isEmpty();
  MarkdownBlocks blocks;
  syntax::State state;
  int number = 0;
  for (const auto &paragraph : plain(value, true).split('\n')) {
    ++number;
    const auto kind =
        style == LineKind::Prose ? blocks.consume(paragraph) : style;
    if (kind == LineKind::Fence) {
      state = {};
      language = syntax::fence(blocks.language());
    }
    const auto ranges =
        kind == LineKind::Code
            ? codeRanges(paragraph, language, state)
            : proseRanges(paragraph, kind, compact && width >= 6);
    const bool wrapWords = kind == LineKind::Question ||
                           (conversation && (kind == LineKind::Prose ||
                                             kind == LineKind::Heading ||
                                             kind == LineKind::Quote));
    const auto bytes = paragraph.toStdString();
    const auto cells = Utf8ToGlyphs(bytes);
    // Reserve the whole trailing field of a title at its first cell. Wide
    // glyphs occupy two entries here. A field wider than the pane may wrap.
    const auto suffix = number == 1 && titleSuffixWidth <= width
                            ? static_cast<size_t>(titleSuffixWidth)
                            : 0;
    // FTXUI omits orphan combining marks at the start. Slice the original
    // bytes so even these marks keep their place in a search or a quote.
    size_t pos = cells.empty() ? 0 : bytes.find(cells.front());
    size_t start = 0;
    auto range = ranges.begin();
    int used = 0;
    size_t word = 0;
    int beforeWord = 0;
    const auto emitRow = [&](size_t end) {
      lines.push_back({bytes.substr(start, end - start), kind,
                       offset + static_cast<qsizetype>(start),
                       sliceRanges(ranges, start, end - start), number});
      start = end;
    };
    for (size_t i = 0; i < cells.size(); ++i) {
      const auto &cell = cells[i];
      if (cell.empty())
        continue;
      int count = (i + 1 < cells.size() && cells[i + 1].empty()) ? 2 : 1;
      // Keep each numbered citation on one line. Its destination occupies
      // no cells but is still part of the UTF-8 source used by search.
      if (compact) {
        while (range != ranges.end() && pos >= range->End)
          ++range;
        if (range != ranges.end() && pos >= range->Begin &&
            range->Style == Face::Citation) {
          count = 0;
          if (pos == range->Begin) {
            const auto token =
                std::string_view(bytes).substr(pos, range->End - pos);
            count = static_cast<int>(citation(token).Label.size());
          }
        }
      }
      const int needed = cells.size() - i == suffix ? titleSuffixWidth : count;
      if (used && used + needed > width) {
        if (word > start && cell != " " &&
            used - beforeWord + needed <= width) {
          emitRow(word);
          used -= beforeWord;
        } else {
          emitRow(pos);
          used = 0;
        }
      }
      pos += cell.size();
      used += count;
      // Break prose at spaces or between wide glyphs. Source, tables
      // and long tokens still wrap at the last available cell.
      if (wrapWords && (cell == " " || count == 2)) {
        word = pos;
        beforeWord = used;
      }
    }
    emitRow(bytes.size());
    offset += static_cast<qsizetype>(bytes.size()) + 1; // Paragraph break.
  }
  return offset;
}

Element label(const QString &value) {
  return terminalLine(plain(value).toStdString());
}

int columns(const QString &value) { return string_width(value.toStdString()); }

constexpr int WordmarkWidth = 60;
constexpr int WordmarkHeight = 7;

Element wordmark(bool full) {
  if (!full)
    return hbox(
        {text("NeverD") | bold | color(Accent), text(" Harness") | bold});

  auto moon = vbox({
      text("    ⠠⠤⠤⣦⣤⣤⣀") | color(Muted),
      text("        ⠉⠻⣿⣷⣄") | color(Color::RGB(208, 208, 208)),
      text("          ⢹⣿⣿⡆"),
      text("          ⢸⣿⣿⡇"),
      hbox({text(" ⢀     "), text("⡄ ") | color(Gold), text("⢀⣾⣿⣿⠃")}),
      hbox({text("  ⠳⣦⣄⣀⣠"), text("⣜⢶⣝⡻") | color(Gold), text("⠿⠃")}),
      hbox({text("    ⠉⠙⠛⠛⠓"), text("⠉⠛⠓⠒") | color(Gold)}),
  });
  auto name = vbox({
      text("██▄  ██"),
      text("███▄ ██ ▄█▀▀█▄ ██   ██ ▄█▀▀█▄ ██▄██"),
      text("██ █▄██ ██▄▄██ ██   ██ ██▄▄██ ██▀"),
      text("██  ███ ██      ██ ██  ██     ██"),
      text("██   ██ ▀█▄▄█▀   ███   ▀█▄▄█▀ ██"),
  });
  auto suffix = vbox({text("█████▄"), text("██   ██"), text("██   ██"),
                      text("██   ██"), text("█████▀")}) |
                color(Accent);
  return hbox({moon, text("   "),
               vbox({hbox({name, text(" "), suffix}), text(""),
                     text("H A R N E S S") | color(Muted)})});
}

Element editStyle(InputState state) { return state.element; }

// FTXUI posts on_change after other keys from the same read. Apply edits
// synchronously so a following F5 can validate or submit the current value.
// A typed character may also overwrite one of the same byte length.
bool editInput(const Component &input, const std::string &value, Event event) {
  const auto length = value.size();
  const bool typed = event.is_character();
  input->OnEvent(std::move(event));
  return typed || length != value.size();
}

Element inputView(const Component &input, const std::string &value,
                  const QString &placeholder = {}, Color hintColor = Muted) {
  if (!value.empty())
    return input->Render();
  auto hint = label(placeholder) | color(hintColor);
  if (!input->Focused())
    return hint;
  // Anchor IME popups to the first cell. The narrow mark stays visible
  // even when a light terminal supplies a dark cursor. It is never input.
  return hbox({text("▎") | color(Accent) | focusCursorBarBlinking, hint});
}

// Keep editing in FTXUI, but wrap multiline fields into display cells. A
// horizontal frame would scroll every short line as the last line grows.
static Elements inputLines(const Component &input, const std::string &value,
                           int cursor, int width, int height,
                           const QString &placeholder = {}) {
  if (value.empty())
    return {inputView(input, value, placeholder)};
  const auto visible = inputWindow(value, cursor, width, height);
  Elements content;
  content.reserve(visible.size());
  for (const auto &row : visible) {
    if (row.Cursor.empty()) {
      content.push_back(text(row.Before));
      continue;
    }
    auto caret = text(row.Cursor);
    if (input->Focused())
      caret |= focusCursorBarBlinking;
    content.push_back(hbox({text(row.Before), caret, text(row.After)}));
  }
  return content;
}

// Ellipsize in terminal cells. Cropping a UTF-16 string by character count
// can cut a wide glyph in half or spill into the command column.
enum class Ellipsis { Start, Middle, End };

std::string clipped(const QString &caption, int width,
                    Ellipsis where = Ellipsis::End) {
  if (width <= 0)
    return caption.toStdString();
  auto text = caption.toStdString();
  if (string_width(text) <= width)
    return text;
  const auto cells = Utf8ToGlyphs(text);
  const auto limit = std::min(cells.size(), static_cast<size_t>(width - 1));
  auto suffix = where == Ellipsis::Start    ? limit
                : where == Ellipsis::Middle ? limit / 2
                                            : 0;
  // Spend the space before a trailing word on the visible prefix.
  if (where == Ellipsis::Middle && suffix > 1 &&
      cells[cells.size() - suffix] == " ")
    --suffix;
  auto end = limit - suffix;
  if (end < cells.size() && cells[end].empty() && end > 0)
    --end;
  std::string result;
  for (size_t i = 0; i < end; ++i)
    result += cells[i];
  result += "…";
  for (auto i = cells.size() - suffix; i < cells.size(); ++i)
    result += cells[i];
  return result;
}

// Keep the active conversation readable when its project name would
// consume the header. Build numbers often distinguish otherwise similar
// titles, so keep both ends of a title that cannot fit on its own.
QString chatHeading(const QString &parent, const QString &title, int width,
                    const QString &marker = {}) {
  if (title.isEmpty())
    return QString::fromStdString(clipped(parent, width, Ellipsis::Middle));
  if (!parent.isEmpty()) {
    const auto gap = width - columns(parent) - columns(title);
    if (gap >= 3)
      return parent + (gap >= 5 ? "  /  " : " / ") + title;
  }
  const auto prefix = columns(marker) < width ? marker : QString{};
  return prefix + QString::fromStdString(clipped(title, width - columns(prefix),
                                                 Ellipsis::Middle));
}

Elements feedbackRows(const QString &message, int width, int limit) {
  if (message.isEmpty())
    return {};
  const auto indent = width >= 60 ? "  " : "";
  const auto row = [indent](Element content) {
    return hbox({text(indent), std::move(content) | color(Gold)});
  };
  if (limit == 1)
    return {row(label(message))};

  const int column = width - string_width(indent);
  const auto visible = clipped(plain(message), column * limit);
  std::vector<Line> lines;
  appendLines(lines, QString::fromStdString(visible), column,
              LineKind::Question);
  if (lines.size() > static_cast<size_t>(limit)) {
    lines.resize(limit);
    auto &last = lines.back().Text;
    last = clipped(QString::fromStdString(last).trimmed() + "…", column);
  }
  Elements rows;
  for (const auto &line : lines)
    rows.push_back(row(terminalLine(line.Text)));
  return rows;
}

// Long conversation names often differ only at the end. Keep the suffix
// when filtering, even if the search term is in the middle of the name.
QString chatChoice(const Choice &choice, const QString &query, int width) {
  const auto name = plain(choice.Label.left(choice.ChatTitleEnd));
  if (width < 3 || columns(name) <= width)
    return choice.Label;

  auto compact = QString::fromStdString(clipped(name, width, Ellipsis::Middle));
  if (query.isEmpty() || compact.contains(query, Qt::CaseInsensitive))
    return compact;

  const auto match = name.indexOf(query, 0, Qt::CaseInsensitive);
  if (match > 0) {
    compact = "…" + QString::fromStdString(
                        clipped(name.mid(match), width - 1, Ellipsis::Middle));
    if (compact.contains(query, Qt::CaseInsensitive))
      return compact;
  }
  // The query can also match the project, metadata or several fields.
  return choice.Label;
}

Element pickerLabel(const QString &value, const QString &query, int width) {
  auto caption = plain(value);
  for (const auto &word : query.simplified().split(' ', Qt::SkipEmptyParts)) {
    auto at = caption.indexOf(word, 0, Qt::CaseInsensitive);
    if (at < 0)
      continue;
    if (width > 9 && columns(caption.left(at + word.size())) >= width &&
        columns(caption) > width) {
      auto start = std::max<qsizetype>(0, at - width / 5);
      if (start && caption[start].isLowSurrogate())
        --start;
      caption = "…" + caption.mid(start);
      at = at - start + 1;
    }
    const auto begin = caption.left(at).toUtf8().size();
    const auto match = caption.mid(at, word.size()).toStdString();
    const auto shown = clipped(caption, width);
    // A clipped match can point into the three-byte ellipsis. Only invert
    // bytes that still belong to the displayed match.
    if (static_cast<size_t>(begin) <= shown.size() &&
        shown.compare(begin, match.size(), match) == 0)
      return terminalLine(shown, begin, begin + match.size());
    return terminalLine(shown);
  }
  return terminalLine(clipped(caption, width));
}

Element menuRow(const QString &value, bool selected, const QString &query = {},
                int width = 0, bool alignKeys = false) {
  Element name;
  if (alignKeys && width >= 44) {
    const auto first = value.section(' ', 0, 0);
    const bool key = first.startsWith("Ctrl-") || first.startsWith("Alt-") ||
                     (first.startsWith('F') && first.mid(1).toInt() > 0);
    const auto shortcut = key && columns(first) <= 7 ? first : QString{};
    const auto caption =
        shortcut.isEmpty() ? value : value.mid(first.size()).trimmed();
    name = hbox({pickerLabel(shortcut, query, 9) |
                     color(selected ? Accent : Muted) | size(WIDTH, EQUAL, 9),
                 pickerLabel(caption, query, width - 12)});
  } else {
    name = pickerLabel(value, query, width - 3);
  }
  if (selected)
    return hbox({text(" › ") | bold | color(Accent), name | bold}) |
           bgcolor(Selection);
  return hbox({text("   "), name});
}

Element WorkspaceScreen::shortcuts(const QString &hint, int width) {
  // The translations separate actions with two or more spaces. Keep keys
  // with their actions when a narrower window cannot fit the entire row.
  auto parts = hint.split("  ", Qt::SkipEmptyParts);
  if (hint.contains("Esc") && columns(hint) > width) {
    // Long translations must leave a way back. Tighten the gaps first,
    // then drop secondary hints before shortening the primary actions.
    int needed = -2;
    for (auto &part : parts) {
      part = part.trimmed();
      needed += columns(part) + 2;
    }
    for (auto i = parts.size() - 1; needed > width && i > 0; --i) {
      const auto key = parts[i].section(' ', 0, 0);
      if (key == "Esc" || key == "Enter" || key == "N" || key == "F4" ||
          key == "F5" || key == "F6")
        continue;
      needed -= columns(parts.takeAt(i)) + 2;
    }
    for (auto i = parts.size(); needed > width && i > 0; --i) {
      auto &part = parts[i - 1];
      const auto key = part.section(' ', 0, 0);
      needed -= columns(part) - columns(key);
      part = key;
    }
  }
  Elements keys;
  int used = 0;
  for (const auto &part : parts) {
    const auto entry = part.trimmed();
    const int gap = keys.empty() ? 0 : 2 + part.startsWith(' ');
    used += gap + columns(entry);
    if (used > width && !keys.empty())
      break;
    const auto split = entry.indexOf(' ');
    keys.push_back(text(std::string(gap, ' ')));
    const auto key = entry.left(split);
    auto content = label(key) | bold;
    if (split >= 0)
      content = hbox({content, label(entry.mid(split)) | color(Muted)});
    keys.push_back(shortcut(std::move(content), key));
  }
  return hbox(std::move(keys));
}

QString speakerLabel(const QString &role) {
  if (role == "user")
    return TerminalText::tr("You");
  return role == "assistant" ? QStringLiteral("NeverD") : role;
}

QString statusLabel(const QString &status) {
  if (status == "running")
    return TerminalText::tr("running");
  if (status == "failed")
    return TerminalText::tr("failed");
  if (status == "cancelled")
    return TerminalText::tr("cancelled");
  if (status == "partial")
    return TerminalText::tr("partial");
  if (status == "interrupted")
    return TerminalText::tr("interrupted");
  return status;
}

QString accessLabel(const QString &mode) {
  if (mode == "chat-only")
    return TerminalText::tr("chat-only");
  if (mode == "read-only")
    return TerminalText::tr("read-only");
  if (mode == "full")
    return TerminalText::tr("full");
  return mode;
}

WorkspaceScreen::WorkspaceScreen(WorkspaceClient &client, App &screen,
                                 TerminalState &state)
    : Client(client), Screen(screen), State(state) {
  InputOption editor;
  editor.transform = editStyle;
  editor.cursor_position = &DraftCursor;
  editor.multiline = true;
  editor.on_change = {};
  Composer = Input(&Draft, "", editor);

  editor.cursor_position = &FileCursor;
  FileInput = Input(&FileText, "", editor);

  InputOption dialog;
  dialog.transform = editStyle;
  dialog.password = &SecretField;
  dialog.multiline = &Multiline;
  dialog.cursor_position = &FieldCursor;
  dialog.on_change = [this] {
    if (!FollowUp.isEmpty())
      SaveFollowUp.start();
  };
  Entry = Input(&FieldValue, "", dialog);

  Components providerFields;
  for (size_t i = 0; i < ProviderValues.size(); ++i) {
    InputOption option;
    option.multiline = false;
    option.password = i == 3;
    option.cursor_position = &ProviderCursors[i];
    option.transform = editStyle;
    option.on_change = {};
    ProviderInputs[i] = Input(&ProviderValues[i], "", option);
    providerFields.push_back(ProviderInputs[i]);
  }
  ProviderForm = Container::Vertical(std::move(providerFields));

  // Collapse a pasted block into a single draft edit. Commands that depend
  // on the draft flush it before sending or switching sessions.
  SaveDraft.setSingleShot(true);
  SaveDraft.setInterval(120);
  connect(&SaveDraft, &QTimer::timeout, this, [this] { saveDraft(); });
  SaveFollowUp.setSingleShot(true);
  SaveFollowUp.setInterval(SaveDraft.interval());
  connect(&SaveFollowUp, &QTimer::timeout, this, [this] {
    if (!saveFollowUp())
      Screen.PostEvent(Event::Custom);
  });
  FinishClose.setInterval(250);
  connect(&FinishClose, &QTimer::timeout, this, [this] {
    if (!Client.connected() || Client.prepareClose())
      Screen.Exit();
  });
  auto repaint = [this] {
    if (Current == Page::Activity)
      activity();
    Screen.PostEvent(Event::Custom);
  };
  connect(&client, &WorkspaceClient::passageUpdated, this,
          [this, repaint](const QVariantMap &thread) {
            if (Current == Page::Reader && FollowUp.value("busy").toBool() &&
                thread.value("id") == FollowUp.value("id")) {
              updateFollowUp(thread);
              repaint();
            }
          });
  connect(&client, &WorkspaceClient::messagesChanged, this, [this, repaint] {
    if (!isSide())
      refreshMessages();
    repaint();
  });
  connect(&client, &WorkspaceClient::workspaceChanged, this, [this, repaint] {
    syncSession();
    repaint();
  });
  connect(&client, &WorkspaceClient::workspaceChanged, this,
          &WorkspaceScreen::refreshSharing, Qt::QueuedConnection);
  connect(&client, &WorkspaceClient::sideChatChanged, this, [this, repaint] {
    watchSide();
    syncSession();
    repaint();
  });
  connect(
      &client, &WorkspaceClient::conversationChanged, this, [this, repaint] {
        if (!isSide() && !Ticket && !SaveDraft.isActive() && Client.connected())
          restoreDraft();
        repaint();
      });
  for (auto signal :
       {&WorkspaceClient::runChanged, &WorkspaceClient::objectChanged,
        &WorkspaceClient::settingsChanged,
        &WorkspaceClient::sessionModelChanged,
        &WorkspaceClient::analysisObjectApprovalsChanged,
        &WorkspaceClient::credentialChanged, &WorkspaceClient::goalChanged,
        &WorkspaceClient::sideChatsChanged, &WorkspaceClient::filesChanged,
        &WorkspaceClient::reviewChanged, &WorkspaceClient::memoryChanged,
        &WorkspaceClient::connectionChanged})
    connect(&client, signal, this, repaint);
  connect(&client, &WorkspaceClient::inputSettled, this,
          [this, repaint](qint64 ticket, bool accepted) {
            if (Ticket != ticket)
              return;
            Ticket = 0;
            if (accepted || Client.connected())
              restoreDraft();
            else
              Feedback = TerminalText::tr(
                  "Connection lost before the receipt. Review the saved "
                  "conversation after reconnecting.");
            repaint();
          });
  auto message = [this, repaint](const QString &value) {
    Feedback = value;
    repaint();
  };
  connect(&client, &WorkspaceClient::operationError, this,
          [this, message](const QString &error) {
            FinishClose.stop();
            State.installUpdate.clear();
            if (!PendingInspection.isEmpty() && !Client.evidenceBusy()) {
              reader(guiText("Main", "Function evidence"), error);
              Back = [this] { inspect(); };
              Feedback.clear();
              Screen.PostEvent(Event::Custom);
              return;
            }
            message(error);
          });
  connect(&Directory, &PathDirectory::loadingChanged, this, [this] {
    if (Browsing && !Directory.loading()) {
      showDirectory();
      Screen.PostEvent(Event::Custom);
    }
  });
  connect(&Git, &ProjectGit::statusChanged, this,
          [this] { FileMatchesPatch = false; });
  connect(&Git, &ProjectGit::busyChanged, this, [this] {
    if (!Git.busy() && GitReady) {
      auto action = std::exchange(GitReady, {});
      action();
    }
  });
  auxiliarySignals();
  toolSignals();
  updateSignals();
  connect(&client, &WorkspaceClient::notice, this,
          [this, message](const QString &text) {
            // Attaching evidence can post its notice after F5 opens setup.
            // Keep setup guidance visible. Errors use operationError.
            if (Current != Page::Provider || SetupHint == ProviderHint::None)
              message(text);
          });
  connect(&client, &WorkspaceClient::modelSettingsSaved, this,
          [message] { message(TerminalText::tr("Model settings saved.")); });
  connect(&client, &WorkspaceClient::modelListResolved, this,
          [this, repaint](int id, const QVariantList &models,
                          const QString &error) {
            if (Current != Page::ProviderModels || id != ModelListRequest)
              return;
            FetchingModels = false;
            if (!error.isEmpty()) {
              returnToProvider();
              Feedback = error;
            } else {
              for (const auto &item : models) {
                const auto row = item.toMap();
                const auto model = field(row, "id");
                const auto name = field(row, "displayName");
                choose(name.isEmpty() || name == model ? model
                                                       : model + "  ·  " + name,
                       [this, row, model] {
                         if (SelectingModel) {
                           SelectingModel = false;
                           setChatOverride("model", model);
                           return;
                         }
                         if (SelectingAdvisor) {
                           SelectingAdvisor = false;
                           configureAdvisor(model);
                           return;
                         }
                         setProviderValue(2, model);
                         PickedModel = row;
                         returnToProvider();
                       });
              }
            }
            repaint();
          });
  connect(&client, &WorkspaceClient::functionModesChanged, this,
          [this, repaint] {
            if (!PendingModes.isEmpty() &&
                PendingModes == field(Client.functionModes(), "objectId"))
              showModes();
            repaint();
          });
  connect(&client, &WorkspaceClient::evidenceOpened, this,
          [this, repaint](const QString &id, const QString &) {
            if (!PendingInspection.isEmpty() &&
                PendingInspection == field(Client.evidence(), "objectId") &&
                id == field(Client.evidence(), "id"))
              showEvidencePage();
            repaint();
          });
  connect(&client, &WorkspaceClient::reviewChanged, this, [this, repaint] {
    if (PendingReview) {
      auto filter = Filter;
      int at = Selected;
      review();
      Filter = std::move(filter);
      Selected = at;
      repaint();
    }
  });
  connect(&client, &WorkspaceClient::runChanged, this,
          [this] { usageAlert(); });
  syncSession();
  if (!State.side.isEmpty() && State.project == ProjectId &&
      State.session == SessionId && Client.selectSideChat(State.side))
    switchChat(true);
  State.side.clear();
  watchSide();
  refreshMessages();
  restoreDraft();
  if (Client.activeId().isEmpty())
    workspace();
}

Component WorkspaceScreen::component() {
  // Forward events only to the input visible on the current page. This
  // keeps project paths and credentials out of the chat draft.
  auto view =
      Renderer([this] { return render() | color(Ink) | bgcolor(Background); });
  return CatchEvent(view, [this](Event event) { return handle(event); });
}

void WorkspaceScreen::restoreDraft() {
  const auto saved =
      (isSide() ? side()->draft() : Client.draft()).toStdString();
  if (Draft != saved) {
    Draft = saved;
    DraftCursor = static_cast<int>(Draft.size());
  }
}
void WorkspaceScreen::editDraft(Event event) {
  if (DraftWidth && (event == Event::ArrowUp || event == Event::ArrowDown)) {
    moveInputCursor(Draft, DraftCursor, DraftWidth, event == Event::ArrowDown);
    return;
  }
  if (editInput(Composer, Draft, std::move(event)))
    SaveDraft.start();
}
void WorkspaceScreen::saveDraft() {
  SaveDraft.stop();
  if (!Client.connected() || Ticket || Client.activeId().isEmpty())
    return;
  const auto value = QString::fromStdString(Draft);
  if (SideId.isEmpty())
    Client.setDraft(value);
  else if (auto *target = side())
    target->setDraft(value);
}
void WorkspaceScreen::syncSession() {
  const auto id = field(Client.activeProject(), "sessionId");
  if (ProjectId == Client.activeId() && SessionId == id &&
      (SideId.isEmpty() || isSide()))
    return;
  SideId.clear();
  LastOutputRate.clear();
  ProjectId = Client.activeId();
  SessionId = id;
  Outgoing.reset();
  // Previews and sharing actions belong to the previous destination.
  // In particular, never carry a channel confirmation into another chat.
  if (Picture || PasteImage || InSharing || !FollowUp.isEmpty()) {
    resetActions();
    InSharing = false;
    Sheet = {};
    Current = Page::Chat;
    FieldValue.clear();
  }
  DocumentHistory.clear();
  DocumentHeader.clear();
  Located.reset();
  SaveDraft.stop();
  Follow = true;
  restoreDraft();
  Feedback.clear();
  const auto key = chatKey();
  auto drafts = State.interruptedDrafts.find(key);
  if (drafts != State.interruptedDrafts.end()) {
    drafts.value().removeAll(QString::fromStdString(Draft));
    if (drafts.value().isEmpty())
      State.interruptedDrafts.erase(drafts);
  }
  if (State.interruptedDrafts.contains(key) ||
      State.interruptedFollowUps.contains(key))
    Feedback = TerminalText::tr("Reconnected. Review the conversation and "
                                "recover interrupted input in Ctrl-P.");
  refreshMessages();
}
void WorkspaceScreen::chat() {
  InSharing = false;
  ProviderPassage.clear();
  stopModelList();
  syncSession();
  if (Current == Page::Search) {
    SearchBodies.clear();
    SearchHits.clear();
  }
  resetActions();
  Current = Page::Chat;
  Sheet = {};
  RestorePath = {};
  FieldValue.clear();
  setProviderValue(3, {});
  if (ProviderConfig.take("subscriptionDraft").toBool() && Client.connected())
    Client.cancelSubscriptionLogin();
  SelectingModel = SelectingAdvisor = false;
  if (ProjectId.isEmpty() && Client.connected())
    workspace();
}
void WorkspaceScreen::picker(QString title) {
  resetActions();
  Title = std::move(title);
  Current = Page::Picker;
  Selected = 0;
  Filter.clear();
  Choices.clear();
}
void WorkspaceScreen::choose(QString caption, std::function<void()> action) {
  Choices.push_back({std::move(caption), std::move(action), {}, {}});
}
void WorkspaceScreen::setProviderValue(size_t index, const QString &value) {
  ProviderValues[index] = value.toStdString();
  // FTXUI edits by UTF-8 byte offset. An offset valid for the previous
  // value can fall inside a multibyte character in the replacement.
  ProviderCursors[index] = static_cast<int>(ProviderValues[index].size());
}
void WorkspaceScreen::ask(QString title, QString initial,
                          std::function<bool(QString)> action) {
  resetActions();
  Multiline = false;
  Current = Page::Field;
  Title = std::move(title);
  FieldValue = initial.toStdString();
  FieldCursor = static_cast<int>(FieldValue.size());
  AcceptField = std::move(action);
}
void WorkspaceScreen::reader(QString title, QString body) {
  resetActions();
  Current = Page::Reader;
  Title = std::move(title);
  Body = std::move(body);
  ReaderTop = 0;
}

void WorkspaceScreen::reconnect() {
  State.installUpdate.clear();
  snapshotFile();
  State.directory = field(Client.activeProject(), "directory");
  State.project = ProjectId;
  State.session = SessionId;
  State.side = SideId;
  State.reconnect = true;
  const auto input = QString::fromStdString(Draft);
  if (!input.isEmpty()) {
    auto &drafts = State.interruptedDrafts[chatKey()];
    if (!drafts.contains(input))
      drafts.append(input);
  }
  Screen.Exit();
}
void WorkspaceScreen::workspace() {
  saveDraft();
  picker(TerminalText::tr("Workspace"));
  const auto project = Client.activeProject();
  const auto active = Client.activeId();
  Current = active.isEmpty() ? Page::Home : Page::Workspace;
  const auto projects = Client.projects();
  QVariantList sessions;
  for (const auto &item : projects) {
    const auto itemProject = item.toMap();
    if (field(itemProject, "id") == active) {
      sessions = itemProject.value("sessions").toList();
      break;
    }
  }
  for (const auto &item : sessions) {
    const auto session = item.toMap();
    const auto id = field(session, "id");
    QString name = field(session, "title");
    if (name.isEmpty())
      name = TerminalText::tr("Conversation ") + field(session, "number");
    choose((id == SessionId ? "• " : "  ") + name,
           [this, active, id] { openSession(active, id); });
  }
  if (!active.isEmpty())
    choose(TerminalText::tr("+ New conversation"), [this, active] {
      if (Client.createSession(active))
        switchChat(false);
    });
  if (!active.isEmpty())
    choose(TerminalText::tr("Object   Whole project"), [this] {
      Client.selectObject({});
      chat();
    });
  for (const auto &item : project.value("objects").toList()) {
    const auto object = item.toMap();
    const auto id = field(object, "id");
    choose(TerminalText::tr("Object   ") + field(object, "name"), [this, id] {
      Client.selectObject(id);
      chat();
    });
  }
  if (!active.isEmpty())
    choose(TerminalText::tr("+ Add analysis object…"), [this] {
      askPath(PathKind::File, TerminalText::tr("Analysis object path"), {},
              [this](const QString &path) {
                if (path.isEmpty()) {
                  Feedback = TerminalText::tr("Enter a file path.");
                  return false;
                }
                Client.addObject(QFileInfo(path).absoluteFilePath());
                return true;
              });
    });
  for (const auto &item : projects) {
    const auto row = item.toMap();
    const auto id = field(row, "id");
    choose(TerminalText::tr("Project  ") + field(row, "name"), [this, id] {
      if (Client.selectProject(id))
        switchChat(false);
    });
  }
  for (const auto &entry : Client.unavailableProjects()) {
    const auto row = entry.toMap();
    choose("!  " + field(row, "name") + "   ·   " + field(row, "issue"),
           [this, row] { inactiveProject(row); });
  }
  // The home screen also uses the searchable desktop names as short
  // captions. Keep the full labels for matching and mouse activation.
  choose(TerminalText::tr("Open project directory…"), [this] {
    askPath(PathKind::Directory, TerminalText::tr("Existing project directory"),
            {}, [this](const QString &path) {
              if (path.isEmpty()) {
                Feedback = TerminalText::tr("Enter a project directory.");
                return false;
              }
              return Client.openProject(QFileInfo(path).absoluteFilePath());
            });
  });
  Choices.back().Aliases = guiText("ProjectSidebar", "Open project…");
  choose(TerminalText::tr("Create project in directory…"), [this] {
    askPath(PathKind::Directory, TerminalText::tr("Directory for new project"),
            {}, [this](const QString &path) {
              if (path.isEmpty()) {
                Feedback = TerminalText::tr("Enter a project directory.");
                return false;
              }
              const QFileInfo info(QDir::cleanPath(path));
              return Client.createProject(info.fileName(),
                                          info.absoluteFilePath());
            });
  });
  Choices.back().Aliases = guiText("ProjectSidebar", "New project");
  choose(TerminalText::tr("Configure model provider…"), [this] { provider(); });
  Choices.back().Aliases = TerminalText::tr("Model provider");
  choose(TerminalText::tr("Interface language…") + "  ·  Ctrl-L",
         [this] { languages(); });
  Choices.back().Aliases =
      guiText("AppearanceSettings", "Language") + "  ·  Ctrl-L";
  if (!active.isEmpty() && !isSide() && Client.modelConfigured())
    choose(TerminalText::tr("Change model for this conversation…"), [this] {
      const auto state = sessionModel();
      ask(TerminalText::tr(
              "Conversation model ID (empty inherits provider default)"),
          field(state, "model"), [this, state](const QString &model) {
            auto overrides = state.value("overrides").toMap();
            if (model.isEmpty())
              overrides.remove("model");
            else
              overrides["model"] = model;
            return Client.updateSessionModel(
                {{"projectId", state.value("projectId")},
                 {"sessionId", state.value("sessionId")},
                 {"side", false},
                 {"overrides", overrides}});
          });
    });
}

bool WorkspaceScreen::needsSetup() const {
  const auto settings = Client.modelSettings();
  return field(settings, "url").trimmed().isEmpty() ||
         field(settings, "model").trimmed().isEmpty();
}

void WorkspaceScreen::configureDraftModel() {
  QVariantMap passage;
  if (Current == Page::Field && !FollowUp.isEmpty())
    passage = {{"action", "open"},
               {"id", FollowUp.value("id")},
               {"anchor", FollowUp.value("anchor")}};
  chat();
  saveDraft();
  provider();
  ProviderPassage = std::move(passage);
}

void WorkspaceScreen::closeProvider() {
  // Return to the same editor after saving or cancelling setup. Ask the
  // runtime to resolve the original conversation and answer version again.
  const auto request = ProviderPassage;
  chat();
  if (request.isEmpty() || !Client.connected())
    return;
  const auto thread = Client.passageThread(request);
  if (thread.value("id") != request.value("id"))
    Feedback = field(thread, "error");
  else if (thread.value("busy").toBool())
    showFollowUp(thread);
  else
    editFollowUp(thread);
}

void WorkspaceScreen::provider(QVariantMap settings) {
  resetActions();
  Current = Page::Provider;
  Feedback.clear();
  SetupHint = ProviderHint::None;
  PickedModel.clear();
  if (settings.isEmpty())
    settings = Client.modelSettings();
  ProviderConfig = settings;
  ProviderMcp = Client.mcpPath();
  ClearKey = SelectingModel = SelectingAdvisor = false;
  setProviderValue(0, field(settings, "protocol"));
  setProviderValue(1, field(settings, "url"));
  setProviderValue(2, field(settings, "model"));
  setProviderValue(3, {});
  // A fresh store includes a suggested URL. Typing or pasting an endpoint
  // replaces that selection. Tab accepts it without changing the profile.
  ReplaceDefaultUrl = !Client.modelConfigured() &&
                      !settings.value("hasKey").toBool() &&
                      field(settings, "url") == ModelProfile{}.BaseUrl;
  const auto first = !field(settings, "subscription").isEmpty()       ? 2
                     : ReplaceDefaultUrl || ProviderValues[1].empty() ? 1
                     : ProviderValues[2].empty()                      ? 2
                                                                      : 0;
  ProviderInputs[first]->TakeFocus();
}

void WorkspaceScreen::editProvider(Event event) {
  if (event == Event::ArrowUp)
    event = Event::TabReverse;
  else if (event == Event::Return || event == Event::ArrowDown)
    event = Event::Tab;
  if (event == Event::Tab || event == Event::TabReverse) {
    if (field(ProviderConfig, "subscription").isEmpty())
      ProviderForm->OnEvent(event);
    return;
  }
  const auto index = static_cast<size_t>(ProviderForm->ActiveChild()->Index());
  const bool replace = index == 1 && std::exchange(ReplaceDefaultUrl, false);
  if (event == Event::CtrlU ||
      (replace && (event.is_character() || event == Event::Backspace ||
                   event == Event::Delete))) {
    setProviderValue(index, {});
    if (event.is_character())
      ProviderForm->OnEvent(event);
  } else if (index == 0 &&
             (event == Event::ArrowLeft || event == Event::ArrowRight)) {
    static const QStringList protocols{"responses", "chat-completions",
                                       "messages"};
    const auto current =
        protocols.indexOf(QString::fromStdString(ProviderValues[0]));
    const auto step = event == Event::ArrowRight ? 1 : -1;
    setProviderValue(
        0, protocols[(current + step + protocols.size()) % protocols.size()]);
  } else if (!editInput(ProviderForm, ProviderValues[index],
                        std::move(event))) {
    return;
  }
  if (index != 3)
    PickedModel.clear();
  else if (!ProviderValues[3].empty())
    ClearKey = false;
  Feedback.clear();
  SetupHint = ProviderHint::None;
}

void WorkspaceScreen::browseModels() {
  SetupHint = ProviderHint::None;
  if (QString::fromStdString(ProviderValues[1]).trimmed().isEmpty()) {
    Feedback.clear();
    SetupHint = ProviderHint::Browse;
    ProviderInputs[1]->TakeFocus();
    return;
  }
  picker(TerminalText::tr("Provider models"));
  Current = Page::ProviderModels;
  Feedback.clear();
  FetchingModels = true;
  Client.requestModelList(++ModelListRequest, providerValues(),
                          QString::fromStdString(ProviderValues[3]), ClearKey);
}

void WorkspaceScreen::stopModelList() {
  if (FetchingModels && Client.connected())
    Client.cancelModelList();
  FetchingModels = false;
}

void WorkspaceScreen::returnToProvider() {
  stopModelList();
  if (std::exchange(SelectingModel, false)) {
    chatModel();
    return;
  }
  if (std::exchange(SelectingAdvisor, false)) {
    advisor();
    return;
  }
  resetActions();
  Current = Page::Provider;
  ProviderInputs[2]->TakeFocus();
}

void WorkspaceScreen::saveProvider() {
  // Keep advanced settings and route the key through the existing keyring path.
  auto settings = ProviderConfig;
  const auto protocol = QString::fromStdString(ProviderValues[0]).trimmed();
  const auto endpoint = QString::fromStdString(ProviderValues[1]).trimmed();
  const auto model = QString::fromStdString(ProviderValues[2]).trimmed();
  SetupHint = ProviderHint::None;
  if (endpoint.isEmpty() || model.isEmpty()) {
    Feedback.clear();
    SetupHint = endpoint.isEmpty() && model.isEmpty() ? ProviderHint::Both
                : endpoint.isEmpty()                  ? ProviderHint::Url
                                                      : ProviderHint::Model;
    ProviderInputs[endpoint.isEmpty() ? 1 : 2]->TakeFocus();
    return;
  }
  const bool changed =
      settings.value("autoProtocol").toBool() !=
          Client.modelSettings().value("autoProtocol").toBool() ||
      field(settings, "protocol") != protocol ||
      field(settings, "url") != endpoint || field(settings, "model") != model;
  if (changed)
    settings.remove("capabilities");
  const auto capabilities = PickedModel.value("capabilities").toMap();
  if (!PickedModel.isEmpty())
    settings["capabilities"] = capabilities;
  const int advertised = PickedModel.value("contextTokens").toInt();
  if (settings.value("useModelDefaults").toBool() &&
      (changed || !PickedModel.isEmpty() ||
       !Client.modelSettings().value("useModelDefaults").toBool())) {
    const auto defaults =
        Client.modelDefaults(model, QUrl(endpoint), advertised,
                             capabilities.value("max_output_tokens").toInt());
    settings["useModelDefaults"] = defaults.value("known");
    settings["contextTokens"] = defaults.value("contextTokens");
    settings["outputTokens"] = defaults.value("outputTokens");
  } else if (settings.value("followModelContext").toBool() && advertised > 0) {
    settings["contextTokens"] = advertised;
  }
  settings["protocol"] = protocol;
  settings["url"] = endpoint;
  settings["model"] = model;
  if (Client.updateModelSettings(settings,
                                 QString::fromStdString(ProviderValues[3]),
                                 ClearKey, ProviderMcp)) {
    Feedback = Client.credentialBusy()
                   ? TerminalText::tr("Saving credential…")
                   : TerminalText::tr("Model settings saved.");
    closeProvider();
  }
}

// Match OutputRateLabel. For a completed reply only the model time is counted,
// excluding approval and tool waits. A side chat cannot borrow an inherited
// rate.
QString WorkspaceScreen::outputRate(const QVariantMap &run) {
  const auto format = [](double value, bool estimated) {
    if (value <= 0 || !std::isfinite(value))
      return QString{};
    const auto amount = value < 0.1 ? QStringLiteral("<0.1")
                                    : QLocale().toString(value, 'f', 1);
    return (estimated ? "~" : "") + amount + " TPS";
  };
  if (running()) {
    const auto live = format(run.value("liveTps").toDouble(), true);
    if (!live.isEmpty())
      LastOutputRate = live;
    // A quiet interval does not invalidate the last live sample.
    if (!LastOutputRate.isEmpty())
      return LastOutputRate;
  }
  if (!OutputRateDirty)
    return LastOutputRate;
  OutputRateDirty = false;
  for (auto it = Messages.crbegin(); it != Messages.crend(); ++it) {
    const auto &entry = *it;
    const auto sample = entry.value(QLatin1String("turnUsage"));
    if (!sample.isObject() && LastOutputRate.isEmpty())
      continue;
    if (entry["role"] != "assistant" || entry.value("inherited").toBool())
      continue;
    const auto status = entry["status"];
    const auto totals = sample.toObject();
    const auto elapsed = totals.value("modelMs").toDouble();
    if ((status == "succeeded" || status == "partial") && elapsed > 0 &&
        !totals.value("incomplete").toBool()) {
      const auto rate =
          format(1000. * totals.value("output").toDouble() / elapsed,
                 totals.value("estimated").toBool());
      if (!rate.isEmpty())
        LastOutputRate = rate;
    }
    // An earlier answer can fill a blank meter when reopening a chat, but
    // must not replace a newer reading after cancellation.
    if (!LastOutputRate.isEmpty())
      break;
  }
  return LastOutputRate;
}

namespace {
QString runBudget(const QVariantMap &run) {
  const auto limit = run.value("limit").toLongLong();
  const auto tokens = run.value("tokens").toLongLong();
  if (limit <= 0 && tokens <= 0)
    return {};
  const auto used =
      (run.value("estimated").toBool() ? "~" : "") + QLocale().toString(tokens);
  if (limit > 0)
    return guiText("RunBudgetLabel",
                   "Goal budget · %1 / %2 tokens, including cached input")
        .arg(used, QLocale().toString(limit));
  return (run.value("goal").toBool()
              ? guiText("RunBudgetLabel",
                        "Goal usage · %1 tokens, including cached input")
              : guiText("RunBudgetLabel",
                        "Question usage · %1 tokens, including cached input"))
      .arg(used);
}
} // namespace

void WorkspaceScreen::activity() {
  QStringList rows;
  const auto run = usage().value("run").toMap();
  if (!isSide()) {
    const auto goal = Client.goal();
    const auto summary = goalProgress(goal);
    if (!summary.isEmpty())
      rows << summary + "\n" + field(goal, "objective");
  }
  if (!field(run, "id").isEmpty()) {
    rows << TerminalText::tr("Run %1   %2 steps   %3 tokens")
                .arg(field(run, "id"), field(run, "steps"),
                     field(run, "tokens"));
    const auto budget = runBudget(run);
    if (!budget.isEmpty())
      rows << budget;
    const auto rate = outputRate(run);
    if (!rate.isEmpty())
      rows << rate;
    if (!field(run, "waitingForExpert").isEmpty())
      rows << guiText("ExecutionView", "Waiting for expert %1…")
                  .arg(field(run, "waitingForExpert"));
    else if (!field(run, "tool").isEmpty())
      rows << TerminalText::tr("Tool  %1   %2 active   %3 finished   %4 failed")
                  .arg(field(run, "tool"), field(run, "activeTools"),
                       field(run, "finishedTools"), field(run, "failedTools"));
  }
  for (const auto &item : (isSide() ? side()->progress() : Client.progress())) {
    const auto row = item.toMap();
    rows << field(row, "label") + "  " + statusLabel(field(row, "state")) +
                "\n" + field(row, "activity");
  }
  for (const auto &item : pending()) {
    const auto row = item.toMap();
    rows << TerminalText::tr("Queued\n") + inputSummary(row);
  }
  if (Current != Page::Activity)
    ReaderTop = 0;
  Current = Page::Activity;
  Title = TerminalText::tr("Activity");
  Body = rows.isEmpty()
             ? TerminalText::tr("No active tasks or queued messages.")
             : rows.join("\n\n");
}

void WorkspaceScreen::wrapReader(int width) {
  const bool sameBody = WrappedReaderBody == Body;
  if (width == ReaderWidth && sameBody && !ReaderAnchor)
    return;
  qsizetype anchor = std::exchange(ReaderAnchor, std::nullopt).value_or(-1);
  if (anchor < 0 && sameBody && ReaderTop >= 0 &&
      static_cast<size_t>(ReaderTop) < ReaderLines.size())
    anchor = ReaderLines[ReaderTop].SourceOffset;
  ReaderLines.clear();
  const bool unwrapped = Preview && !WrapPreview;
  if (!FollowUpSections.empty()) {
    // Each reply starts a new Markdown document. Search spans the whole thread.
    qsizetype offset = 0;
    for (const auto &section : FollowUpSections)
      offset =
          appendLines(ReaderLines, section.Text, width, section.Kind, offset);
  } else {
    const auto kind = ReaderLanguage == "markdown" ? LineKind::Prose
                      : ReaderLanguage.isEmpty()   ? LineKind::Text
                                                   : LineKind::Code;
    appendLines(ReaderLines, Body,
                unwrapped ? std::numeric_limits<int>::max() : width, kind, 0,
                ReaderLanguage, /*compact=*/false,
                EvidenceId.isEmpty() ? 0 : EvidenceRevisionWidth);
  }
  if (Preview)
    Preview->Longest = 0;
  if (Passage || unwrapped)
    for (auto &line : ReaderLines) {
      if (unwrapped)
        Preview->Longest = std::max(Preview->Longest, string_width(line.Text));
      // In Details the pointer, search result and stored passage must all
      // refer to the same characters. Keep original Markdown signs dim.
      if (line.Kind == LineKind::Fence)
        line.Kind = LineKind::Code;
      for (auto &part : line.Colors)
        if (part.Style == Face::Marker) {
          part.Style = Face::Normal;
          part.Ink = Muted;
        }
    }
  WrappedReaderBody = Body;
  ReaderWidth = width;
  if (anchor >= 0) {
    const auto end =
        std::upper_bound(ReaderLines.begin(), ReaderLines.end(), anchor,
                         [](qsizetype offset, const Line &line) {
                           return offset < line.SourceOffset;
                         });
    ReaderTop = static_cast<int>(end - ReaderLines.begin()) - 1;
  }
}

void WorkspaceScreen::approvals() {
  picker(TerminalText::tr("Analysis object approvals"));
  for (const auto &item : Client.analysisObjectApprovals()) {
    const auto row = item.toMap();
    const auto path = field(row, "path");
    const auto name = QFileInfo(path).fileName();
    const auto project = field(row, "project");
    auto caption = name.isEmpty() ? path : name;
    if (!project.isEmpty())
      caption += "  ·  " + project;
    choose(caption, [this, row] { approval(row); });
    Choices.back().Aliases = path;
    if (caption != path)
      Choices.back().Summary = plain(path);
  }
}

void WorkspaceScreen::approval(QVariantMap request) {
  const auto directory = field(request, "projectPath");
  const auto detail =
      field(request, "path") + TerminalText::tr("\n\nProject  ") +
      field(request, "project") + "\n" + directory +
      TerminalText::tr("\nFrom     ") + field(request, "source") + "\n\n" +
      field(request, "reason");
  reader(TerminalText::tr("Allow adding this analysis object?"), detail);
  Current = Page::Approval;
  ApprovalId = field(request, "id");
  if (directory.isEmpty() ||
      !Client.activeProject().contains("objectApprovalMode"))
    return;
  MoreLabel = guiText("ObjectApprovalCard", "More approval options");
  More = [this, request, detail, title = MoreLabel] {
    picker(title);
    Back = [this, request] { approval(request); };
    for (bool allow : {true, false}) {
      const auto label =
          allow ? guiText("ObjectApprovalCard", "Always allow for this project")
                : guiText("ObjectApprovalCard",
                          "Always decline for this project");
      choose(label, [this, request, detail, label, allow] {
        confirm(
            label,
            guiText("ObjectApprovalCard",
                    "Applies to future requests in this project. "
                    "Change it in Settings → General.") +
                "\n\n" + detail,
            [this, id = field(request, "id"), allow] {
              const auto decided =
                  Client.rememberAnalysisObjectApproval(id, allow);
              approvals();
              if (!decided)
                Feedback = guiText("Main", "Operation not completed");
            },
            [this, request] { approval(request); });
      });
    }
  };
}

void WorkspaceScreen::languages() {
  picker(TerminalText::tr("Language for this session"));
  const auto current = interfaceLanguage();
  const auto add = [this, &current](const QString &code, const QString &name) {
    if (code == current)
      Selected = static_cast<int>(Choices.size());
    const auto caption =
        (code == current ? "• " : "  ") + name + "  ·  " + code;
    choose(caption, [this, code] {
      TerminalText::installLanguage(code);
      Client.setLanguage(interfaceLanguage());
      TranscriptWidth = 0; // Rewrap the translated speaker and status labels.
      Feedback.clear();
      chat();
    });
  };
#define NEVERD_LANGUAGE(Code, SelfName)                                        \
  add(QStringLiteral(Code), QStringLiteral(SelfName));
#include "Languages.def"
}

void WorkspaceScreen::actions() {
  picker(TerminalText::tr("Commands"));
  Current = Page::Commands;
  const auto key = chatKey();
  recoverFollowUps();
  const auto interrupted = State.interruptedDrafts.value(key);
  for (const auto &input : interrupted) {
    const QString excerpt = interrupted.size() > 1
                                ? "  ·  " + input.simplified().left(64)
                                : QString{};
    choose(TerminalText::tr("View interrupted input") + excerpt, [this, input] {
      reader(TerminalText::tr("Interrupted input"), input);
    });
    if (Draft.empty() && !Ticket)
      choose(TerminalText::tr("Restore interrupted input to empty draft") +
                 excerpt,
             [this, key, input] {
               if (key != chatKey() || !Draft.empty() || Ticket)
                 return;
               Draft = input.toStdString();
               DraftCursor = static_cast<int>(Draft.size());
               auto &drafts = State.interruptedDrafts[key];
               drafts.removeAll(input);
               if (drafts.isEmpty())
                 State.interruptedDrafts.remove(key);
               saveDraft();
               Feedback.clear();
               chat();
             });
  }
  command("find", TerminalText::tr("Ctrl-F   Find in conversation"),
          [this] { search(); });
  command("workspace", TerminalText::tr("F2   Workspace"),
          [this] { workspace(); });
  command("progress", TerminalText::tr("F3   Activity and queue"),
          [this] { activity(); });
  command("evidence", TerminalText::tr("F4   Evidence"),
          [this] { evidence(); });
  choose(TerminalText::tr("F5   Send or queue message"), [this] {
    chat();
    send(false);
  });
  choose(TerminalText::tr("F6   Steer current run"), [this] {
    chat();
    send(true);
  });
  command("stop", TerminalText::tr("F7   Stop current run"), [this] {
    stop();
    chat();
  });
  if (paused() && !pending().isEmpty())
    chooseResume(TerminalText::tr("Resume paused queue"));
  if (!attachments().isEmpty()) {
    command("attachments", TerminalText::tr("View draft attachments"), [this] {
      if (imageCount(attachments())) {
        attachmentPicker();
        return;
      }
      QStringList entries;
      for (const auto &item : attachments()) {
        const auto row = item.toMap();
        QStringList lines{field(row, "kind") + "  " + field(row, "title"),
                          field(row, "path"), field(row, "evidenceId"),
                          field(row, "text")};
        lines.removeAll({});
        entries << lines.join("\n");
      }
      reader(TerminalText::tr("Draft attachments"), entries.join("\n\n"));
    });
    command("detach", TerminalText::tr("Remove a draft attachment…"), [this] {
      picker(TerminalText::tr("Choose the attachment to remove"));
      for (const auto &item : attachments()) {
        const auto row = item.toMap();
        const QString name =
            field(row, "title") + "  " + field(row, "evidenceId");
        choose(name.trimmed().isEmpty() ? field(row, "kind") : name,
               [this, item] {
                 const auto index = attachments().indexOf(item);
                 if (index >= 0)
                   Client.removeContext(static_cast<int>(index), isSide());
                 chat();
               });
      }
    });
  }
  command("approvals", TerminalText::tr("F8   Analysis object approvals"),
          [this] { approvals(); });
  command("model", TerminalText::tr("F9   Configure model provider…"),
          [this] { provider(); });
  command("access", TerminalText::tr("Tool access for all chats…"),
          [this] { toolAccess(); });
  command("language", "Ctrl-L  " + TerminalText::tr("Interface language…"),
          [this] { languages(); });
  command(
      "help", TerminalText::tr("F1   Keyboard help"),
      [this] {
        chat();
        help();
      },
      "shortcuts");
  command("quit", TerminalText::tr("F10  Quit"), [this] { quit(); });
  addCommands();
  buildSections();
}

QString WorkspaceScreen::steeringIssue(const QVariantMap &run) const {
  if (!running() || field(run, "id").isEmpty() ||
      !run.value("canSteer").toBool() || imageCount(attachments()))
    return TerminalText::tr(
        "This turn cannot accept steering now. F5 queues the draft.");
  if (!isSide() && field(run, "objectId") != Client.selectedObjectId())
    return TerminalText::tr(
        "The current run uses another object scope. F5 queues the draft.");
  return {};
}

void WorkspaceScreen::send(bool steer) {
  const bool images = imageCount(attachments()) > 0;
  if (Ticket || (!images && QString::fromStdString(Draft).trimmed().isEmpty()))
    return;
  if (!Client.connected() || Client.activeId().isEmpty()) {
    Feedback =
        TerminalText::tr("Open a project in Workspace to send a message.");
    return;
  }
  if (needsSetup()) {
    saveDraft();
    provider();
    SetupHint = ProviderHint::Draft;
    return;
  }
  if (images && !sessionModel().value("supportsImages", true).toBool()) {
    saveDraft();
    Feedback = "Ctrl-P   /advanced   ·   /attachments";
    return;
  }
  QString target;
  if (steer) {
    const auto run = usage().value("run").toMap();
    Feedback = steeringIssue(run);
    if (!Feedback.isEmpty())
      return;
    target = field(run, "id");
  }
  saveDraft();
  Ticket = Client.postInput(isSide() ? QString{} : Client.selectedObjectId(),
                            target, isSide());
  if (Ticket) {
    Feedback.clear();
    Located.reset();
    Follow = true;
  }
}

void WorkspaceScreen::quit() {
  if (Ticket) {
    Feedback =
        TerminalText::tr("Waiting for the submitted input to be acknowledged.");
    return;
  }
  saveDraft();
  bool busy = Client.running() || running() || FollowUp.value("busy").toBool();
  for (const auto &item : Client.sideChats())
    busy = busy || item.toMap().value("running").toBool();
  const auto projects = Client.projects();
  for (const auto &project : projects)
    for (const auto &session : project.toMap().value("sessions").toList())
      busy = busy || session.toMap().value("running").toBool();
  if (!busy && Current != Page::Quit && Client.connected() &&
      Client.supportsPassageThreads())
    busy =
        Client.passageThread({{"action", "anyRunning"}}).value("busy").toBool();
  const bool unrecovered = !State.interruptedDrafts.isEmpty() ||
                           !State.interruptedFollowUps.isEmpty() ||
                           (!Client.connected() && !Draft.empty());
  snapshotFile();
  if (Current != Page::Quit && (busy || unrecovered || dirtyFiles())) {
    Title = busy ? TerminalText::tr("Quit and stop active work?")
                 : TerminalText::tr("Quit the workspace?");
    Body = unrecovered
               ? TerminalText::tr("Interrupted input will be discarded.")
               : QString{};
    if (dirtyFiles())
      Body = TerminalText::tr("Unsaved file edits will be discarded.") + "  " +
             Body;
    Current = Page::Quit;
    return;
  }
  if (!Client.connected() || Client.prepareClose()) {
    Screen.Exit();
    return;
  }
  // The runtime cancels active jobs first and retains the writer lock until
  // their final records and pending credential writes have been saved.
  FinishClose.start();
}

void WorkspaceScreen::search() {
  auto heading = TerminalText::tr("Find in conversation");
  if (SearchMode)
    heading += "  ·  " + searchScopes().value(SearchMode);
  if (MatchCase)
    heading += "  ·  Aa";
  picker(heading);
  Current = Page::Search;
  SearchDirty = true;
  SearchedFor.clear();
}

void WorkspaceScreen::updateSearch() {
  if (!SearchDirty && SearchedFor == Filter)
    return;
  std::optional<SearchHit> keep;
  if (Filter == SearchedFor && Selected >= 0 &&
      static_cast<size_t>(Selected) < SearchHits.size())
    keep = SearchHits[Selected];
  if (SearchDirty) {
    SearchBodies.clear();
    SearchBodies.reserve(Messages.size());
    for (const auto &item : std::as_const(Messages))
      SearchBodies.append(plain(item["text"].toString(), true));
    SearchDirty = false;
  }
  SearchedFor = Filter;
  SearchHits.clear();
  Selected = 0;
  if (Filter.isEmpty())
    return;
  // Newer messages first, occurrences in reading order within each message.
  for (qsizetype message = SearchBodies.size(); message-- > 0;) {
    const auto role = Messages.at(message)["role"];
    if ((SearchMode == 1 && role != "user") ||
        (SearchMode == 2 && role != "assistant"))
      continue;
    const auto &body = SearchBodies[message];
    qsizetype from = 0;
    for (;;) {
      const auto position = body.indexOf(
          Filter, from, MatchCase ? Qt::CaseSensitive : Qt::CaseInsensitive);
      if (position < 0)
        break;
      const SearchHit hit{message, position};
      if (keep && hit == *keep)
        Selected = static_cast<int>(SearchHits.size());
      SearchHits.push_back(hit);
      from = position + Filter.size();
    }
  }
}

QString WorkspaceScreen::searchLabel(int index, int width) const {
  const auto hit = SearchHits[index];
  const auto &body = SearchBodies[hit.Message];
  // Leave room for the match in narrow terminals, including double-width text.
  qsizetype begin = hit.Position;
  for (int i = 0; i < 8 && begin > 0 && body[begin - 1] != '\n'; ++i) {
    --begin;
    if (body[begin].isLowSurrogate() && begin > 0)
      --begin;
  }
  const auto role = Messages.at(hit.Message)["role"].toString();
  return speakerLabel(role) + "  " +
         (begin && body[begin - 1] != '\n' ? QStringLiteral("…") : QString{}) +
         body.mid(begin, 8 + Filter.size() + width).simplified();
}

void WorkspaceScreen::stepMatch(int direction) {
  if (!Located || SearchedFor.isEmpty()) {
    search();
    return;
  }
  // Rebuild against the current transcript. New streaming rows may have
  // shifted the previous match's index since the search results closed.
  const auto query = SearchedFor;
  search();
  Filter = query;
  updateSearch();
  if (SearchHits.empty())
    return;
  const auto count = static_cast<int>(SearchHits.size());
  int previous = -1;
  const auto index = Located->Message;
  if (index >= 0 && index < SearchBodies.size() &&
      Messages.at(index)["id"] == Located->Id) {
    const auto utf8 = SearchBodies.at(index).toUtf8();
    const SearchHit here{index,
                         QString::fromUtf8(utf8.left(Located->Begin)).size()};
    const auto it = std::find(SearchHits.cbegin(), SearchHits.cend(), here);
    if (it != SearchHits.cend())
      previous = static_cast<int>(it - SearchHits.cbegin());
  }
  const int next = previous < 0 ? (direction > 0 ? 0 : count - 1)
                                : (previous + direction + count) % count;
  locate(next);
}

void WorkspaceScreen::locate(int index) {
  const auto hit = SearchHits[index];
  const auto &row = Messages.at(hit.Message);
  const auto run = messageRun(hit.Message);
  const QStringView body(SearchBodies[hit.Message]);
  const auto begin = body.left(hit.Position).toUtf8().size();
  const auto end =
      begin + body.mid(hit.Position, Filter.size()).toUtf8().size();
  Located =
      LocatedPassage{hit.Message, row["id"].toString(), run, begin, end, true};
  Follow = false;
  chat();
}

// Keep the source row intact. A search or quote can still reveal the
// exact Markdown, even when a delimiter is hidden in the reading view.
static Element readingRow(const Line &line, qsizetype begin = 0,
                          qsizetype end = 0, const CitationLink &link = {}) {
  if (begin < end)
    return terminalLine(line.Text, begin, end);
  if (line.Kind == LineKind::Fence) {
    MarkdownBlocks marker;
    marker.consume(QString::fromStdString(line.Text));
    const auto id = syntax::fence(marker.language());
    return label(id.isEmpty() ? marker.language() : codeModeName(id)) |
           color(Muted);
  }
  auto row = line.Colors.empty() ? terminalLine(line.Text)
                                 : styledRow(line.Text, line.Colors, 0, link);
  if (line.Kind == LineKind::Heading)
    row |= bold;
  else if (line.Kind == LineKind::Quote)
    row |= color(Muted);
  return row;
}

static Element conversationRow(Element row, LineKind kind, int index,
                               int margin = 0) {
  if (kind == LineKind::ReplyHeading)
    row |= bold | color(warm(Accent));
  else if (kind == LineKind::UserHeading)
    row |= bold | color(Muted);
  const bool code = kind == LineKind::Code || kind == LineKind::Fence;
  if (margin) {
    auto edge = code ? text("▎ ") | color(Rule) : text("  ");
    row = hbox({edge, row | xflex, text("  ")});
  }
  if (kind == LineKind::UserHeading || kind == LineKind::Question)
    row |= bgcolor(Question);
  else if (code || (kind == LineKind::Table && index % 2 == 0))
    row |= bgcolor(Color::RGB(32, 32, 32));
  return row;
}

// Every rendered transcript row belongs to the message whose first row
// is at or immediately before it.
size_t WorkspaceScreen::TranscriptLayout::messageAt(size_t row) const {
  return static_cast<size_t>(
             std::upper_bound(Offsets.begin(), Offsets.end(), row) -
             Offsets.begin()) -
         1;
}

const Line &WorkspaceScreen::TranscriptLayout::operator[](size_t row) const {
  const auto message = messageAt(row);
  return Blocks[message][row - Offsets[message]];
}

Element WorkspaceScreen::transcript(int width, int rows) {
  const int margin = width >= 60 || Current == Page::Reader ? 2 : 0;
  width -= 2 * margin;
  // A search hit or a quoted passage must expose the source Markdown.
  const auto expanded =
      Located && Located->Begin < Located->End ? Located->Message : -1;
  const bool reflow = TranscriptWidth != width || ExpandedMessage != expanded;
  if (TranscriptDirty || reflow) {
    // Preserve the first visible passage when resizing or opening split
    // evidence.
    int anchorMessage = -1;
    qsizetype anchorOffset = -1;
    LineKind anchorKind = LineKind::Text;
    if (!Follow && reflow && Top >= 0 &&
        static_cast<size_t>(Top) < Transcript.size()) {
      anchorMessage = static_cast<int>(Transcript.messageAt(Top));
      anchorOffset = Transcript[Top].SourceOffset;
      anchorKind = Transcript[Top].Kind;
    }
    // Expanding a citation near the start of a long conversation changes
    // the offsets of later messages, but not the way their text wraps.
    Transcript.Blocks.resize(Messages.size());
    Transcript.Offsets.resize(Messages.size());
    Transcript.Rows = 0;
    for (qsizetype i = 0; i < Messages.size(); ++i) {
      const auto &row = Messages.at(i);
      auto &lines = Transcript.Blocks[i];
      Transcript.Offsets[i] = Transcript.Rows;
      if (TranscriptWidth == width && i < WrappedMessages.size() &&
          (i == ExpandedMessage) == (i == expanded) &&
          row == WrappedMessages.at(i)) {
        Transcript.Rows += lines.size();
        continue;
      }
      lines.clear();
      const auto role = row["role"].toString();
      const auto state = row["status"].toString();
      auto by = speakerLabel(role);
      const auto versions = row["replyVersionCount"].toInt();
      if (versions > 1)
        by += "  ·  " + guiText("ChatTranscript", "Answer %1 of %2")
                            .arg(row["replyVersion"].toInt())
                            .arg(versions);
      if (!state.isEmpty() && state != "saved" && state != "succeeded")
        by += "  ·  " + statusLabel(state);
      if (row.contains("followUpCount") && Client.supportsPassageThreads() &&
          !isSide()) {
        const auto label = followUpLabel(row);
        if (!label.isEmpty())
          by += "  ·  " + label;
      }
      const bool user = role == "user";
      if (user) {
        if (row["inputKind"] == "steer" && state == "saved")
          by +=
              "  ·  " + guiText("ChatTranscript", "Added to the current task");
        const auto photos =
            imageSummary(imageCount(row["context"].toArray().toVariantList()));
        if (!photos.isEmpty())
          by += "  ·  " + photos;
      }
      appendLines(lines, by, width,
                  user ? LineKind::UserHeading : LineKind::ReplyHeading);
      appendLines(lines, row["text"].toString(), width,
                  user                  ? LineKind::Question
                  : role == "assistant" ? LineKind::Prose
                                        : LineKind::Text,
                  0, {}, role == "assistant" && i != expanded);
      lines.push_back({});
      Transcript.Rows += lines.size();
    }
    if (anchorMessage >= 0 && anchorMessage < Messages.size() &&
        Messages.at(anchorMessage) == WrappedMessages.at(anchorMessage)) {
      const auto begin = Transcript.Offsets[anchorMessage];
      const auto &block = Transcript.Blocks[anchorMessage];
      Top =
          static_cast<int>(anchorOffset < 0 ? begin + block.size() - 1 : begin);
      for (size_t i = 0; anchorOffset >= 0 && i < block.size(); ++i) {
        const auto &line = block[i];
        if (line.Kind == anchorKind && line.SourceOffset >= 0 &&
            line.SourceOffset <= anchorOffset)
          Top = static_cast<int>(begin + i);
      }
    }
    WrappedMessages = Messages;
    TranscriptDirty = false;
    TranscriptWidth = width;
    ExpandedMessage = expanded;
  }
  size_t locatedBegin = 0, locatedEnd = 0;
  if (Located) {
    const auto index = Located->Message;
    if (index >= Messages.size() || Messages.at(index)["id"] != Located->Id) {
      Located.reset();
    } else {
      locatedBegin = Transcript.Offsets[index];
      const auto &block = Transcript.Blocks[index];
      locatedEnd = locatedBegin + block.size();
      if (Located->Jump) {
        Located->Jump = false;
        for (size_t i = 0; i < block.size(); ++i) {
          const auto &line = block[i];
          if (line.isBody() && line.SourceOffset >= 0 &&
              line.SourceOffset <= Located->Begin)
            Top = static_cast<int>(locatedBegin + i);
        }
      }
    }
  }
  int end = std::max(0, static_cast<int>(Transcript.size()) - rows);
  Top = Follow ? end : std::clamp(Top, 0, end);
  Elements body;
  for (int i = Top; i < static_cast<int>(Transcript.size()) && i < Top + rows;
       ++i) {
    const auto &line = Transcript[i];
    qsizetype begin = 0, end = 0;
    if (Located && static_cast<size_t>(i) >= locatedBegin &&
        static_cast<size_t>(i) < locatedEnd && line.isBody() &&
        line.SourceOffset >= 0) {
      const auto length = static_cast<qsizetype>(line.Text.size());
      begin =
          std::clamp(Located->Begin - line.SourceOffset, qsizetype{0}, length);
      end = std::clamp(Located->End - line.SourceOffset, qsizetype{0}, length);
    }
    const CitationLink link = [this, i](Element part, const QString &target) {
      if (!State.mouse || Current != Page::Chat)
        return part;
      const auto message = static_cast<qsizetype>(Transcript.messageAt(i));
      return clickable(std::move(part), target,
                       [this, message, target, origin = chatKey(),
                        reply = WrappedMessages.at(message)] {
                         // A draft edit can invalidate the transcript between
                         // frames. Follow the reference only if the same reply
                         // is still there.
                         if (!Client.connected() || chatKey() != origin ||
                             message >= Messages.size() ||
                             Messages.at(message) != reply)
                           return;
                         readEvidence(target);
                       });
    };
    auto row = readingRow(line, begin, end, link);
    body.push_back(conversationRow(std::move(row), line.Kind, i, margin));
  }
  return vbox(std::move(body)) | flex;
}

Element WorkspaceScreen::setupHint(int width) const {
  const auto settings = Client.modelSettings();
  QString hint;
  if (field(settings, "model").trimmed().isEmpty()) {
    if (field(settings, "url").trimmed().isEmpty())
      hint = TerminalText::tr("Enter the API URL and model ID.");
    else
      hint = TerminalText::tr("Check the API URL and choose a model");
    if (width < 44 || columns(hint) + 3 > width)
      hint = TerminalText::tr("Set API URL and model");
  } else {
    hint = TerminalText::tr("Enter the API URL.");
  }
  return hbox({text("F9 ") | bold | color(Gold), label(hint)});
}

Element WorkspaceScreen::home(int width, int height) {
  const int column = std::clamp(width - 2, 1, 68);
  const auto matching = matches();
  const int count = static_cast<int>(matching.size());
  const bool large = column >= WordmarkWidth && height >= 19;
  Elements items;
  if (height >= 9) {
    items.push_back(wordmark(large) | hcenter);
    if (height >= 11)
      items.push_back(text(""));
    if (large)
      items.push_back(text(""));
  }
  auto filter = Filter.isEmpty() ? TerminalText::tr("Type to filter")
                                 : TerminalText::tr("Filter  ") + Filter;
  const int room = std::max(1, column - columns(Title) - 2);
  if (columns(filter) > room)
    filter = Filter.isEmpty() ? TerminalText::tr("Filter  ").trimmed() : Filter;
  items.push_back(
      hbox({label(Title) | bold, text("  "),
            terminalLine(clipped(plain(filter), room, Ellipsis::Start)) |
                color(Muted) | align_right | xflex}));
  if (height >= 9)
    items.push_back(separator() | color(Rule));
  const int above =
      static_cast<int>(items.size()) + (large ? WordmarkHeight - 1 : 0);
  const int below = 2 + (height >= 11) + !Feedback.isEmpty();
  PageRows = std::max(1, height - above - below);
  if (matching.empty())
    items.push_back(label(TerminalText::tr("No matches.")) | color(Muted));
  const int start = std::max(0, Selected - PageRows + 1);
  for (int i = start; i < count && i < start + PageRows; ++i) {
    const auto &choice = Choices[matching[i]];
    const bool compact = !choice.Aliases.isEmpty() &&
                         (column < 32 || columns(choice.Label) + 3 > column);
    const auto &name = compact ? choice.Aliases : choice.Label;
    items.push_back(listItem(menuRow(name, i == Selected, Filter, column), i,
                             choice.Label));
  }
  if (height >= 11)
    items.push_back(text(""));
  if (needsSetup())
    items.push_back(setupHint(column));
  else
    items.push_back(hbox({text("F9 ") | color(Accent) | bold,
                          label(field(Client.modelSettings(), "model"))}));
  items.back() = shortcut(std::move(items.back()), "F9");
  if (!Feedback.isEmpty())
    items.push_back(label(Feedback) | color(Gold));
  auto keys = TerminalText::tr("↑↓ Choose   Enter Select   F1 Help   F10 Quit");
  if (columns(keys) > width)
    keys = TerminalText::tr("↑↓ Choose  Enter Select  F10 Quit");
  // In a narrow split the arrows can stand alone. Keep the translated
  // actions for Enter and F10 visible beside them.
  if (columns(keys) > width)
    keys = keys.section(' ', 0, 0) + "  " + keys.section("  ", 1);
  return vbox(
      {vbox(std::move(items)) | size(WIDTH, EQUAL, column) | center | flex,
       shortcuts(keys, width) | hcenter});
}

// A provider notice shares one row with the footer rule. Choose the text
// at render time so resizing never moves a field or loses the focused input.
QString WorkspaceScreen::providerNotice(int width) const {
  const auto fit = [width](const QString &full, const QString &compact) {
    return columns(full) <= width ? full : compact;
  };
  switch (SetupHint) {
  case ProviderHint::Draft:
    return fit(TerminalText::tr(
                   "Draft kept. Save your settings, then send when ready."),
               TerminalText::tr("Draft kept. Not sent."));
  case ProviderHint::Browse:
    return fit(TerminalText::tr("Enter the API URL before browsing models."),
               TerminalText::tr("Enter the API URL."));
  case ProviderHint::Both:
    return fit(TerminalText::tr("Enter the API URL and model ID."),
               TerminalText::tr("Set API URL and model"));
  case ProviderHint::Url:
    return TerminalText::tr("Enter the API URL.");
  case ProviderHint::Model:
    return fit(TerminalText::tr("Enter a model ID or press F3 to choose one."),
               TerminalText::tr("ID or F3"));
  case ProviderHint::None:
    return {};
  }
  return {};
}

Element WorkspaceScreen::providerView(int width, int height) {
  const bool automatic = ProviderConfig.value("autoProtocol").toBool();
  const std::array names{
      automatic ? guiText("ModelSettings", "Fallback protocol")
                : TerminalText::tr("Protocol"),
      TerminalText::tr("API URL"), TerminalText::tr("Model ID"),
      TerminalText::tr("API key")};
  // Give up the outer margins before clipping a translated field label,
  // the URL caret or the first eight cells of a short address.
  static const int suggestedWidth = columns(ModelProfile{}.BaseUrl) + 1;
  int captionWidth = 0;
  for (const auto &name : names)
    captionWidth = std::max(captionWidth, columns(name) + 4);
  // Keep the key hint and the caret visible even if the stacked URL
  // has a wider caption. Reserve the same space when clearing a saved key.
  const auto keep = TerminalText::tr("Blank keeps key");
  const auto optional = TerminalText::tr("If required");
  const auto remove = TerminalText::tr("F5 removes key");
  const int keyHint =
      std::max({columns(keep), columns(optional), columns(remove)}) + 1;
  const int keyLabel = columns(names.back()) + 4;
  const int minWidth =
      std::max({suggestedWidth, captionWidth + 8, keyLabel + keyHint});
  const int column = std::min({width, 66, std::max(width - 4, minWidth)});
  const int inset = std::clamp(column - suggestedWidth, 0, 3);
  captionWidth = std::min(captionWidth, std::max(1, column - 8));
  const int keyCaption =
      std::min(captionWidth, std::max(keyLabel, column - keyHint));
  const bool spacious = height >= 10;
  // Keep the compact layout stable when switching fields or accepting
  // a suggestion. Field labels vary in width with the interface language.
  const int beside = column - captionWidth;
  const bool stackUrl = !spacious && height >= 5 && beside < suggestedWidth;
  static const int protocolWidth = columns("chat-completions") + 1;
  const bool stackProtocol = !spacious && height >= 6 && beside < protocolWidth;
  const int fieldRows = 4 + stackUrl + stackProtocol;
  const bool savedKey = ProviderConfig.value("hasKey").toBool() && !ClearKey;
  std::array hints{
      TerminalText::tr("← → Switch"), QString("https://…/v1"),
      TerminalText::tr("Type an ID or press F3 to browse"),
      savedKey ? TerminalText::tr("Leave blank to keep the saved key")
               : TerminalText::tr("Only if your provider requires one")};
  const int hintWidth = column - (spacious ? inset : captionWidth) - 1;
  if (columns(hints[2]) > hintWidth)
    hints[2] = TerminalText::tr("ID or F3");
  if (columns(hints[2]) > hintWidth)
    hints[2] = "F3";
  const int keySpace = column - (spacious ? inset : keyCaption) - 1;
  // Show a pending removal in the field itself. An extra row can push
  // the protocol out of a short form or disappear when focus moves.
  if (ClearKey)
    hints[3] = remove;
  else if (columns(hints[3]) > keySpace)
    hints[3] = savedKey ? keep : optional;
  if (columns(hints[3]) > keySpace)
    hints[3] = QString::fromStdString(clipped(hints[3], keySpace));
  const auto editHint = ReplaceDefaultUrl && ProviderInputs[1]->Active()
                            ? TerminalText::tr("Type to replace")
                            : TerminalText::tr("Ctrl-U Clear");
  Elements form;
  const auto plan = subscriptionFor(field(ProviderConfig, "subscription"));
  if (plan != Subscription::None && height > 1)
    form.push_back(
        label(guiText("SubscriptionConnection", "%1 subscription · %2")
                  .arg(subscriptionName(plan), plan == Subscription::Grok
                                                   ? "api.x.ai"
                                                   : "opencode.ai")) |
        bold);
  else if (height > fieldRows)
    form.push_back(label(automatic
                             ? guiText("ModelSettings", "Automatic (by model)")
                             : TerminalText::tr("Model provider")) |
                   bold);
  if (height >= fieldRows + 2)
    form.push_back(separator() | color(Rule));
  for (size_t i = 0; i < names.size(); ++i) {
    if (plan != Subscription::None && i != 2)
      continue;
    const bool active = ProviderInputs[i]->Active();
    if (height < 4 && !active)
      continue;
    auto caption = hbox({text(active ? " › " : "   "), label(names[i])});
    auto focus = [this, i] { ProviderInputs[i]->TakeFocus(); };
    if (active)
      caption |= color(Accent) | bold;
    auto input = i == 1 && active && ReplaceDefaultUrl
                     ? hbox({text(ProviderValues[i]) |
                                 bgcolor(Color::RGB(88, 88, 88)) | bold,
                             filler()})
                     : inputView(ProviderInputs[i], ProviderValues[i], hints[i],
                                 i == 3 && ClearKey ? Gold : Muted);
    input |= xflex;
    if (active)
      input |= bgcolor(Panel);
    if (spacious || (i == 0 && stackProtocol) || (i == 1 && stackUrl) ||
        (height >= 2 && height < 4)) {
      if (height >= 14)
        form.push_back(text(""));
      auto detail = i == 0   ? TerminalText::tr("← → Switch")
                    : active ? editHint
                             : QString{};
      if (columns(names[i]) + columns(detail) + 4 > column)
        detail.clear();
      form.push_back(
          clickable(hbox({caption, filler(), label(detail) | color(Muted)}),
                    names[i], focus));
      form.push_back(clickable(hbox({text(std::string(inset, ' ')), input}),
                               names[i], focus));
    } else {
      const int labelWidth = i == 3 ? keyCaption : captionWidth;
      form.push_back(
          clickable(hbox({caption | size(WIDTH, EQUAL, labelWidth), input}),
                    names[i], focus));
    }
  }
  if (!spacious && height >= fieldRows + 3 &&
      !(stackUrl && ProviderInputs[1]->Active()) &&
      !(stackProtocol && ProviderInputs[0]->Active()))
    form.push_back(label(ProviderInputs[0]->Active()
                             ? TerminalText::tr("← → Switch")
                             : editHint) |
                   color(Muted));
  if (!ClearKey && height >= 15 && !Client.credentialStatus().isEmpty())
    form.push_back(label(Client.credentialStatus()) | color(Muted));
  return vbox(std::move(form)) | size(WIDTH, EQUAL, column) | yframe | center |
         flex;
}

Element WorkspaceScreen::conversation(int width, int height, bool setup) {
  const auto attachments = this->attachments();
  const auto photos = imageCount(attachments);
  const auto access = Client.toolAccess();
  const auto profile = sessionModel();
  const bool blocked =
      !setup && photos && !profile.value("supportsImages", true).toBool();
  const bool needsReadAccess =
      access == "chat-only" &&
      std::any_of(attachments.begin(), attachments.end(),
                  [](const QVariant &item) {
                    return field(item.toMap(), "kind") == "evidence";
                  });
  const int available = height - 4 - setup - needsReadAccess - blocked;
  const bool welcome = Messages.empty() && Client.connected() && !running() &&
                       !Ticket && available > 0;
  const int column = welcome ? std::clamp(width - 4, 1, 72) : width;
  const bool padded = welcome || height >= 15;
  DraftWidth = std::max(1, column - 3 - (padded ? 2 : 0));
  const int limit = height < 11 ? 2 : std::clamp(height / 3, 4, 9);
  const auto placeholder = Messages.empty()
                               ? TerminalText::tr("Ask about this project…")
                               : TerminalText::tr("Ask a follow-up…");
  auto input =
      inputLines(Composer, Draft, DraftCursor, DraftWidth,
                 welcome ? std::min(limit, available) : limit, placeholder);
  const int editorRows = static_cast<int>(input.size());
  auto editor = hbox({text(" › ") | color(Accent) | bold,
                      vbox(std::move(input)) | xflex}) |
                size(HEIGHT, EQUAL, editorRows);

  // Keep attachment counts and tool access visible even with a long model ID.
  struct Badge {
    QString Label, Command;
    QString Value{};
  };
  QList<Badge> scope, badges;
  const auto model = field(profile, "model");
  const auto object = field(Client.selectedObject(), "name");
  if (!model.isEmpty())
    scope.append({model, "chatmodel"});
  if (!object.isEmpty())
    scope.append({object, "objects"});
  if (!attachments.isEmpty()) {
    auto summary = imageSummary(photos);
    if (photos != attachments.size()) {
      const auto total =
          TerminalText::tr("%1 attached").arg(attachments.size());
      summary = photos ? total + " · " + summary : total;
    }
    badges.append({summary, "attachments"});
  }
  const auto queued = pending().size();
  if (queued)
    badges.append({TerminalText::tr("%1 queued").arg(queued), "queue"});
  if (paused() && !stopping())
    badges.append({TerminalText::tr("queue paused"), "queue"});
  const auto inset = !welcome && width >= 60 ? "  " : "";
  if (stashed() >= 0)
    badges.append(
        {"Ctrl-S " + guiText("ChatComposer", "Restore draft"), "stash"});
  const auto joined = [](const QList<Badge> &items) {
    QStringList labels;
    for (const auto &item : items)
      labels << item.Label + item.Value;
    return labels.join("  ·  ");
  };
  const auto fits = [&](const QString &extra) {
    return columns(joined(scope) + extra + joined(badges) +
                   accessLabel(access)) +
               14 <=
           column;
  };
  if (!isSide()) {
    const auto project = Client.activeProject();
    const auto work = project.value("coordination").toMap();
    const auto room = project.value("collaboration").toMap();
    const auto agent = room.value("agent").toMap();
    if (!room.isEmpty()) {
      QString name = "#" + field(room, "channel");
      const bool alert =
          room.value("unread").toBool() || !field(room, "issue").isEmpty();
      if (alert)
        name.prepend("● ");
      if (agent.value("enabled").toBool())
        name += " ↔ " + field(agent, "peer");
      if (fits(name))
        badges.append({name, "collab"});
      else if (alert && column >= 42)
        badges.append(Badge{"●", "collab"});
    }
    auto peer = field(work, "peer");
    for (const auto &entry : work.value("peers").toList()) {
      const auto card = entry.toMap();
      if (!field(card, "signal").isEmpty() ||
          (card.value("related").toBool() &&
           (field(card, "phase") == "running" ||
            field(card.value("batch").toMap(), "status") == "running"))) {
        peer.prepend("● ");
        break;
      }
    }
    if (!peer.isEmpty() && fits(peer))
      badges.append({peer, "coordination"});
  }
  // Match the desktop meter: the denominator is the compaction threshold,
  // not the total model window. Never crowd out attachment or queue status.
  const auto meter = usage();
  const auto trigger = meter.value("trigger").toDouble();
  if (!welcome && meter.contains("tokens") && trigger > 0) {
    const auto fraction = meter.value("tokens").toDouble() / trigger;
    const auto percent = fraction > 0 && fraction < .01
                             ? QStringLiteral("<1")
                             : QString::number(fraction * 100, 'f', 0);
    const auto context = guiText("ContextMeter", "Context");
    const auto detail =
        (meter.value("estimated").toBool() && fraction >= .01 ? " ~" : " ") +
        percent + "%";
    if (fits(context + detail))
      scope.append({context, "preview", detail});
  }
  if (!welcome && column >= 68) {
    const auto rate = outputRate(meter.value("run").toMap());
    if (!rate.isEmpty() && fits(rate))
      scope.append({rate, "usage"});
  }
  const auto goal =
      isSide() || welcome || height < 13 ? QVariantMap{} : Client.goal();
  const bool showGoal =
      !field(goal, "id").isEmpty() && field(goal, "status") != "completed";
  auto badgeRow = [&](const QList<Badge> &items) {
    // Shape each label independently. An RTL label must not reverse "<1%"
    // or pull the next badge's number away from its unit.
    Elements row;
    for (const auto &item : items) {
      if (!row.empty())
        row.push_back(text("  ·  "));
      auto content = label(item.Label);
      if (!item.Value.isEmpty())
        content = hbox({std::move(content), label(item.Value)});
      row.push_back(commandLink(std::move(content), item.Command));
    }
    return hbox(std::move(row));
  };
  auto status =
      hbox({text(inset), badgeRow(scope) | color(Muted) | xflex,
            text(badges.isEmpty() ? "" : "  "),
            badgeRow(badges) | color(Accent), text("  "),
            commandLink(label(accessLabel(access)), "access") | color(Muted),
            text(inset)});

  Elements view;
  if (welcome) {
    if (column >= WordmarkWidth &&
        height >= WordmarkHeight + editorRows + 6 + setup + needsReadAccess) {
      view.push_back(wordmark(true) | hcenter);
      view.push_back(text(""));
    }
  } else {
    const int padding = height >= 15 ? 2 : 0;
    PageRows = std::max(1, height - editorRows - padding - 1 - setup -
                               needsReadAccess - blocked - showGoal);
    view.push_back(transcript(width, PageRows));
    if (showGoal) {
      const auto progress = goalProgress(goal);
      const auto state =
          columns(progress) + 10 <= column ? progress : goalStatus(goal);
      view.push_back(hbox(
          {text(inset),
           commandLink(text("/goal  ") | color(Accent) | bold, "goal"),
           label(state) | color(Muted),
           label("    " + field(goal, "objective").simplified()) | xflex}));
    }
  }
  if (padded)
    editor |= borderEmpty;
  view.push_back(editor | bgcolor(Panel));
  if (setup)
    view.push_back(hbox({text(inset), shortcut(setupHint(column), "F9")}));
  if (blocked) {
    auto hint =
        guiText("Conversation",
                "Choose a model with image input or remove the images.");
    if (columns(hint) + 3 + string_width(inset) > column)
      hint = guiText("ModelSettings", "Image input") + " · " +
             guiText("ModelSettings", "Disabled");
    view.push_back(
        hbox({text(inset), shortcut(text("F9 ") | bold | color(Gold), "F9"),
              label(hint) | color(Gold)}));
  }
  if (needsReadAccess) {
    auto hint = TerminalText::tr(
        "Read-only access lets the model read attached evidence");
    if (columns(hint) + 7 + string_width(inset) > column)
      hint = TerminalText::tr("Read-only access for evidence");
    view.push_back(hbox(
        {text(inset),
         shortcut(hbox({text("Ctrl-P ") | bold | color(Gold), label(hint)}),
                  "Ctrl-P")}));
  }
  if (welcome && Draft.empty() &&
      height >=
          WordmarkHeight + editorRows + 8 + setup + needsReadAccess + blocked) {
    const auto available = column - 3;
    auto hint = "/ " + guiText("ChatComposer", "Search commands") +
                "   Ctrl-K " + guiText("ProjectSidebar", "Conversations") +
                "   Ctrl-B " + guiText("Main", "Side chat");
    view.push_back(hbox({text("   "), shortcuts(hint, available)}));
  }
  view.push_back(status);
  auto panel = vbox(std::move(view));
  if (welcome)
    panel |= size(WIDTH, EQUAL, column) | center;
  return panel | flex;
}

Element WorkspaceScreen::sectionTabs(int width) {
  int need = 6;
  for (const auto &tab : Sections)
    need += columns(tab.Label) + 2;
  Elements tabs{shortcut(text("‹  ") | color(Muted), "←")};
  for (size_t i = 0; i < Sections.size(); ++i) {
    if (need > width && i != Section)
      continue;
    auto name = label(" " + Sections[i].Label + " ");
    if (i == Section)
      name |= bold | bgcolor(Selection) | color(Accent);
    else
      name |= color(Muted);
    tabs.push_back(
        clickable(std::move(name), "tab-" + Sections[i].Label, [this, i] {
          if (i < Sections.size() && Section != i) {
            Section = i;
            Selected = 0;
          }
        }));
  }
  tabs.push_back(shortcut(text("  ›") | color(Muted), "→"));
  if (need > width) {
    tabs.push_back(filler());
    tabs.push_back(
        label(QString("%1/%2").arg(Section + 1).arg(Sections.size())) |
        color(Muted));
  }
  return hbox(std::move(tabs));
}

Element WorkspaceScreen::pickerView(int width, int height, bool &hasDetails) {
  const bool finding = Current == Page::Search;
  if (finding)
    updateSearch();
  QString prompt;
  if (finding) {
    if (Filter.isEmpty())
      prompt = TerminalText::tr("Type a word or phrase");
    else if (SearchHits.size() == 1)
      prompt = TerminalText::tr("1 match  ·  %1").arg(Filter);
    else
      prompt = TerminalText::tr("%1 matches  ·  %2")
                   .arg(SearchHits.size())
                   .arg(Filter);
  } else {
    prompt = Filter.isEmpty() ? TerminalText::tr("Type to filter")
                              : TerminalText::tr("Filter  ") + Filter;
  }
  // Keep workspace controls near the center. Long evidence IDs and search
  // excerpts can use the entire terminal.
  if (Current == Page::Commands && Slash)
    prompt = "/" + Filter + "▎";
  else if (!Filter.isEmpty())
    prompt += "▎";
  const bool compact =
      !finding && Current != Page::Options && EvidenceId.isEmpty();
  const int available = width >= 60 ? width - 4 : width;
  const int column =
      compact ? std::min(available, Current == Page::Commands ? 88 : 96)
              : available;
  // Leave room for the marker, an eleven-column option name and the gap.
  const int maxOptionValue = std::max(1, column - 17);
  Elements rows;
  const bool pathTitle =
      Browsing || (Current == Page::Picker && QDir::isAbsolutePath(Title));
  const auto title =
      terminalLine(clipped(plain(Title), column,
                           pathTitle ? Ellipsis::Start : Ellipsis::End)) |
      bold | color(Accent);
  auto filter = terminalLine(clipped(plain(prompt), column, Ellipsis::Start)) |
                color(Muted);
  if (string_width((Title + "  " + prompt).toStdString()) <= column) {
    rows.push_back(hbox({title, filler(), filter}));
    rows.push_back(separator() | color(Rule));
  } else {
    rows.push_back(title);
    rows.push_back(filter);
  }
  if (height >= 5 && Section < Sections.size() &&
      (Current == Page::Sessions ||
       (Current == Page::Commands && (Filter.isEmpty() || Filter == "/"))))
    rows.insert(rows.begin() + 1, sectionTabs(column));
  const auto matching = finding ? std::vector<size_t>{} : matches();
  const int count =
      static_cast<int>(finding ? SearchHits.size() : matching.size());
  Selected = std::clamp(Selected, 0, std::max(0, count - 1));
  hasDetails = !finding && count && Choices[matching[Selected]].Details;
  QStringList notes;
  if (!finding && count && height >= 10) {
    const auto &choice = Choices[matching[Selected]];
    notes = choice.Summary.split('\n', Qt::SkipEmptyParts);
    if (Current == Page::Options && !choice.Trailing.isEmpty()) {
      const int valueWidth = std::min(columns(choice.Trailing), maxOptionValue);
      if (columns(choice.Label) + valueWidth + 6 > column)
        notes << choice.Label;
      if (columns(choice.Trailing) > valueWidth)
        notes << choice.Trailing;
    }
    // Keep the distinguishing suffix of a long chat title visible even
    // when two conversations have the same prefix.
    if (Current != Page::Options && !choice.FullTitle.isEmpty() &&
        columns(choice.FullTitle) + columns(choice.Trailing) + 5 > column)
      notes.prepend(choice.FullTitle);
    if (Current == Page::Commands && count == 1 &&
        columns(choice.Label) + columns(choice.Command) + 6 > column)
      notes.prepend(choice.Label);
  }
  const int reserve = notes.isEmpty() ? 0 : static_cast<int>(notes.size()) + 1;
  PageRows = std::max(1, height - static_cast<int>(rows.size()) - reserve);
  const auto [term, location] = fileQuery();
  if (count == 0 && (!finding || !Filter.isEmpty()))
    rows.push_back(
        label(ListedFiles
                  ? guiText("Main",
                            "No matches. Expand folders in Project files.")
              : FetchingModels          ? TerminalText::tr("Fetching models…")
              : !EmptyChoices.isEmpty() ? EmptyChoices
              : finding || Current == Page::ProviderModels || !Choices.empty()
                  ? TerminalText::tr("No matches.")
                  : TerminalText::tr("No pending items.")) |
        color(Muted));
  if (Current == Page::Workspace && !count && PageRows >= 2 && !Ticket) {
    auto action =
        "Ctrl-K " + guiText("Main", "Search projects and conversations");
    if (columns(action) > column)
      action = "Ctrl-K " + guiText("ProjectSidebar", "Conversations");
    rows.push_back(shortcuts(action, column));
  }
  const int start =
      std::clamp(Selected - PageRows / 2, 0, std::max(0, count - PageRows));
  for (int i = start; i < count && i < start + PageRows; ++i) {
    const auto *choice = finding ? nullptr : &Choices[matching[i]];
    const auto command =
        Current == Page::Commands ? choice->Command : QString{};
    auto token = command.isEmpty() ? QString{} : " /" + command + " ";
    if (choice && !choice->Trailing.isEmpty()) {
      const auto value = Current == Page::Options
                             ? QString::fromStdString(clipped(
                                   plain(choice->Trailing), maxOptionValue))
                             : choice->Trailing;
      token = "  " + value + " ";
    }
    const auto space = std::max(5, column - columns(token));
    const auto query = Current == Page::Commands && Filter.startsWith('/')
                           ? Filter.mid(1)
                           : term;
    const bool argument = !command.isEmpty() &&
                          (Slash || Filter.startsWith('/')) &&
                          query.startsWith(command + " ", Qt::CaseInsensitive);
    auto caption = finding ? searchLabel(i, column) : choice->Label;
    if (choice && choice->ChatTitleEnd > 0)
      caption = chatChoice(*choice, query, space - 3);
    // Keep the entered value visible even when a translated label fills
    // the row. A path keeps its filename. Filtering uses the full caption.
    if (Current == Page::Options && !choice->FullTitle.isEmpty() &&
        query.isEmpty()) {
      const auto value = plain(choice->FullTitle);
      auto prefix = caption.chopped(choice->FullTitle.size());
      const int cells = space - 3; // Selection marker.
      const int reserved = std::min(cells / 3, columns(value));
      if (cells >= 12 && columns(prefix) + reserved > cells)
        prefix = QString::fromStdString(
                     clipped(prefix.simplified(), cells - reserved - 1)) +
                 " ";
      const int room = cells - columns(prefix);
      if (room > 0)
        caption = prefix +
                  QString::fromStdString(clipped(value, room, Ellipsis::Start));
    }
    if (!location.isEmpty())
      caption += ":" + location;
    auto row = menuRow(caption, Selected == i, argument ? QString{} : query,
                       space, Current == Page::Commands);
    if (!token.isEmpty()) {
      const auto key = pickerLabel(token, argument ? command : query, 0);
      row = hbox({row | xflex, key | color(Selected == i ? Accent : Muted)});
      if (Selected == i)
        row |= bgcolor(Selection);
    }
    // Mouse activation checks the stable label of the underlying choice.
    // A typed line number is a suffix for display, not part of its name.
    rows.push_back(
        listItem(std::move(row), i, choice ? choice->Label : caption));
  }
  if (count > PageRows) {
    const auto position =
        label(QString("  %1/%2").arg(Selected + 1).arg(count)) | color(Muted);
    const auto needed = columns(Title) + QString::number(count).size() * 2 + 3;
    if (needed + 2 + columns(prompt) <= column)
      rows[0] = hbox({rows[0] | xflex, position});
    else if (Current == Page::Options && needed <= column) {
      // A long hint may leave just one field visible. Keep its position
      // beside the title and use the second heading row for the filter.
      rows[0] = hbox({title, filler(), position});
      rows[1] = filter;
    }
  }
  if (!notes.isEmpty()) {
    rows.push_back(separator() | color(Rule));
    for (const auto &line : notes)
      rows.push_back(
          terminalLine(clipped(plain(line), column, Ellipsis::Start)) |
          color(Muted));
  }
  auto list = vbox(std::move(rows)) | size(WIDTH, EQUAL, column);
  if (compact) {
    // Keep short pickers in the upper middle, and keep the heading steady
    // as filtering reduces the number of rows.
    list |= size(HEIGHT, GREATER_THAN, std::min(14, height));
    return list | center | flex;
  }
  return list | hcenter | flex;
}

Element WorkspaceScreen::readerView(int width, int height) {
  const bool evidence = Current == Page::Reader && !EvidenceId.isEmpty();
  const bool split = evidence && width >= 100;
  const int margin = width >= 60 ? 2 : 0;
  const int paneWidth = (split ? width - width / 2 - 1 : width) - 2 * margin;
  const int numbers =
      Preview && paneWidth >= Preview->Digits + 20 ? Preview->Digits + 2 : 0;
  const int bodyWidth = paneWidth - numbers;
  // Measure against the old viewport. Keep the latest answer in view on
  // a resize or a streaming update unless the reader scrolled up or searched.
  const bool followEnd =
      !FollowUp.isEmpty() && !ReaderFinding &&
      (!ReaderWidth ||
       ReaderTop + PageRows >= static_cast<int>(ReaderLines.size()));
  PageRows = std::max(1, height - 2);
  const bool resized = ReaderWidth != bodyWidth;
  const bool reflow = ReaderLayout && LayoutWidth != bodyWidth;
  const bool newAnswer = !FollowUp.isEmpty() && WrappedReaderBody != Body;
  if (reflow) {
    LayoutWidth = bodyWidth;
    auto layout = ReaderLayout(bodyWidth);
    Body = std::move(layout.Text);
    wrapReader(bodyWidth);
    for (auto &line : ReaderLines)
      line.Colors =
          sliceRanges(layout.Colors, line.SourceOffset, line.Text.size());
  } else {
    wrapReader(bodyWidth);
  }
  if (ReaderFinding && (resized || newAnswer)) {
    const auto previous = ReaderMatch;
    if (reflow || newAnswer)
      readerSearch();
    if (previous >= 0 && !ReaderHits.isEmpty()) {
      ReaderMatch = std::min<qsizetype>(previous, ReaderHits.size() - 1);
      findAgain(0);
    }
  }
  const int last = std::max(0, static_cast<int>(ReaderLines.size()) - PageRows);
  ReaderTop = followEnd ? last : std::clamp(ReaderTop, 0, last);
  Elements rows{label(Title) | bold | color(Accent), text("")};
  if (ReaderFinding) {
    const auto hits =
        QString("%1/%2").arg(ReaderMatch + 1).arg(ReaderHits.size());
    rows[1] =
        hbox({label(guiText("CodeEditor", "Find") + "  " + ReaderQuery) | xflex,
              label("  " + hits) | color(Gold)});
  } else if (static_cast<int>(ReaderLines.size()) > PageRows &&
             columns(Title) + 13 <= bodyWidth) {
    rows[0] = hbox(
        {rows[0] | xflex, label(QString(" %1%").arg((ReaderTop + PageRows) *
                                                    100 / ReaderLines.size())) |
                              color(Muted)});
  }
  // Keep the selection off a file that changed while confirmation was open.
  if (Mark && Mark->Body != Body)
    Mark.reset();
  if (Preview)
    positionPreview(bodyWidth);
  auto selection = ReaderSelection;
  if (Mark) {
    selection = Mark->range();
    rows[1] = shortcuts("←→↑↓ " + TerminalText::tr("Extend selection") +
                            "  Space " + TerminalText::tr("Set start"),
                        bodyWidth);
  } else if (ReaderFinding) {
    selection.reset();
    if (ReaderMatch >= 0 && ReaderMatch < ReaderHits.size())
      selection = ReaderHits[ReaderMatch];
  } else if (Passage || Preview) {
    QStringList tools{TerminalText::tr("Ctrl-F Find")};
    if (Passage)
      tools << "F6 " + TerminalText::tr("Select text");
    if (Preview) {
      if (!WrapPreview && Preview->Longest > bodyWidth)
        tools.prepend(QString("← → %1–%2/%3")
                          .arg(Preview->Left + 1)
                          .arg(Preview->Left + bodyWidth)
                          .arg(Preview->Longest));
      tools << "Alt-Z " + guiText("SourceBar", "Word wrap") +
                   (WrapPreview ? " [✓]" : " [ ]")
            << "Ctrl-Y " + guiText("SourceBar", "Copy file location");
    }
    rows[1] = shortcuts(tools.join("  "), paneWidth);
  }
  ReaderBoxes.clear();
  for (int i = ReaderTop;
       i < static_cast<int>(ReaderLines.size()) && i < ReaderTop + PageRows;
       ++i) {
    const auto &line = ReaderLines[i];
    qsizetype begin = 0, end = 0;
    if (selection) {
      const auto [start, finish] = *selection;
      const auto length = static_cast<qsizetype>(line.Text.size());
      begin = std::clamp(start - line.SourceOffset, qsizetype{0}, length);
      end = std::clamp(finish - line.SourceOffset, qsizetype{0}, length);
    }
    const bool sourceOrder = readerSourceOrder(line);
    Element row;
    if (begin < end) {
      // Keep selections in the same visual order as the unselected text.
      Decorator highlight = inverted;
      if (!ReaderFinding &&
          Terminal::ColorSupport() >= Terminal::Color::Palette256)
        highlight = color(Accent) | bgcolor(Selection);
      row = sourceOrder ? sourceLine(line.Text, begin, end, highlight)
                        : terminalLine(line.Text, begin, end, highlight);
    } else {
      row = sourceOrder && line.Colors.empty() ? sourceLine(line.Text, 0, 0)
                                               : readingRow(line);
    }
    if (!FollowUpSections.empty())
      row = conversationRow(std::move(row), line.Kind, i);
    if (evidence && i == 0)
      row |= bold;
    if (Preview && !WrapPreview && Preview->Longest > bodyWidth) {
      // Use a common horizontal origin, including for short lines. Keep
      // clipping outside the source bytes used for selection and search.
      row = row | size(WIDTH, EQUAL, Preview->Longest) |
            focusPosition(Preview->Left + (bodyWidth - 1) / 2, 0) | xframe |
            size(WIDTH, EQUAL, bodyWidth);
    }
    if (Passage && State.mouse)
      row = row | xflex | reflect(ReaderBoxes.emplace_back());
    if (numbers) {
      const bool first =
          i == ReaderTop || ReaderLines[i - 1].Number != line.Number;
      const auto number = first ? QString::number(line.Number) : QString{};
      rows.push_back(hbox({label(number.rightJustified(numbers - 2) + "  ") |
                               color(begin < end ? Accent : Muted),
                           row | xflex}));
    } else
      rows.push_back(std::move(row));
  }
  const std::string gutter(margin, ' ');
  auto pane =
      hbox({text(gutter), vbox(std::move(rows)) | flex, text(gutter)}) | flex;
  if (!split)
    return pane;
  auto heading = label(TerminalText::tr("Conversation")) | bold | color(Accent);
  auto history = vbox({hbox({text(gutter), heading}), text(""),
                       transcript(width / 2, PageRows)});
  return hbox({history | size(WIDTH, EQUAL, width / 2),
               separator() | color(Rule), pane}) |
         flex;
}

Element WorkspaceScreen::fileView(int width, int height) {
  const auto &file = Buffers[BufferPath];
  const bool dirty = file.Document.newFile() || FileText != file.Saved;
  const auto [start, line, column] = editorPosition(FileText, FileCursor);
  PageRows = std::max(1, height - 2);
  auto info = guiText("CodeEditor", "Ln %1, Col %2").arg(line).arg(column);
  if (width >= 74)
    info = file.Document.encoding() + "   " + info;
  const auto mode = codeModeName(file.codeMode());
  if (width >= columns(info) + columns(mode) + 27)
    info = mode + "   " + info;
  auto title = hbox({text(dirty ? " * " : "   ") | color(Gold),
                     label(file.Document.relativePath()) | bold | xflex,
                     label(info + "  ") | color(Muted)});
  const int digits =
      width < 32
          ? 0
          : std::max(3,
                     static_cast<int>(QString::number(line + PageRows).size()));
  const int gutter = digits ? digits + 3 : 0;
  const bool reviewed = reviewingFile();
  auto visible = editorWindow(FileText, start, FileCursor, line, width - gutter,
                              PageRows, file.Wrap);
  Elements rows;
  auto state = FileSyntax.at(FileText, file.codeMode(),
                             visible.empty() ? 0 : visible.front().LineStart);
  TextRanges ranges;
  for (const auto &source : visible) {
    if (!source.Continuation || &source == &visible.front()) {
      const auto start = source.LineStart;
      const auto end = std::min(FileText.size(), FileText.find('\n', start));
      ranges =
          editorRanges(std::string_view(FileText).substr(start, end - start),
                       file.codeMode(), state);
    }
    const bool active = !source.Cursor.empty();
    Elements cells;
    if (digits) {
      auto number = source.Continuation ? QStringLiteral("·")
                                        : QString::number(source.Number);
      const auto mark = reviewed && !source.Continuation
                            ? Git.changeAt(source.Number)
                            : QPoint{};
      auto prefix = text(" ");
      if (mark.x()) {
        prefix = text(mark.y() > 0   ? "+"
                      : mark.y() < 0 ? "-"
                                     : "~") |
                 bold |
                 color(mark.y() > 0   ? Ready
                       : mark.y() < 0 ? Color::RGB(233, 151, 128)
                                      : Gold);
        prefix =
            clickable(std::move(prefix), QString::number(mark.x()),
                      [this, row = Git.workingHunk(source.Number, false)] {
                        if (reviewingFile())
                          gitBlock(row, [this] { openBuffer(BufferPath); });
                      });
      }
      cells.push_back(std::move(prefix));
      cells.push_back(label(number.rightJustified(digits) + "  ") |
                      color(active ? Accent : Muted));
    }
    cells.push_back(styledRow(source.Before, ranges, source.Offset));
    if (active) {
      cells.push_back(text(source.Cursor) | inverted | focusCursorBarBlinking);
      cells.push_back(styledRow(source.After, ranges,
                                source.Offset + source.Before.size() +
                                    source.Cursor.size()));
    }
    cells.push_back(filler());
    auto row = hbox(std::move(cells));
    if (active)
      row |= bgcolor(Panel);
    rows.push_back(std::move(row));
  }
  rows.push_back(filler());
  return vbox(
             {title, separator() | color(Rule), vbox(std::move(rows)) | flex}) |
         flex;
}

Element WorkspaceScreen::guideView(int width, int height) {
  auto &guide = *Guide;
  guide.Rows = std::max(1, height - 4);
  const int column = std::min(96, std::max(1, width - (width >= 50 ? 4 : 0)));
  const auto title = TerminalText::tr("Keyboard");
  const auto filter = guide.Filter.isEmpty()
                          ? TerminalText::tr("Type to filter")
                          : guide.Filter + "▎";
  static const QRegularExpression modifier(
      R"(\b(Ctrl|Alt) *[-+] *)", QRegularExpression::CaseInsensitiveOption);
  static const QRegularExpression key(
      R"(^(?:F[0-9]+|(?:Ctrl|Alt)-[a-z])$)",
      QRegularExpression::CaseInsensitiveOption);
  auto words = guide.Filter.simplified()
                   .replace(modifier, "\\1-")
                   .split(' ', Qt::SkipEmptyParts);
  for (auto &word : words) {
    if (word.compare("Return", Qt::CaseInsensitive) == 0 || word == "↩" ||
        word == "↵")
      word = "Enter";
    // Shortcut labels are space-delimited. A complete F1 must not match
    // F10, even when a second term scopes the query to a group.
    if (key.match(word).hasMatch())
      word = " " + word + " ";
  }
  const auto query = words.join(' ').simplified();
  const int room = std::max(1, column - columns(title) - 1);
  Elements rows{hbox({label(title) | color(Accent) | bold, filler(),
                      terminalLine(clipped(filter, room, Ellipsis::Start)) |
                          color(Muted)}),
                separator() | color(Rule)};
  Elements lines;
  for (const auto &[name, entries] : guide.Groups) {
    bool first = true;
    for (const auto &entry : entries) {
      const auto match = " " + name + " " + entry + " ";
      if (!std::all_of(words.begin(), words.end(), [&](const auto &word) {
            return match.contains(word, Qt::CaseInsensitive);
          }))
        continue;
      if (first) {
        if (!lines.empty())
          lines.push_back(text(""));
        lines.push_back(label(name) | color(Accent) | bold);
        first = false;
      }
      std::vector<Line> wrapped;
      appendLines(wrapped, entry, column);
      for (const auto &line : wrapped)
        lines.push_back(
            pickerLabel(QString::fromStdString(line.Text), query, column));
    }
  }
  if (lines.empty())
    lines.push_back(label(TerminalText::tr("No matches.")) | color(Muted));
  const int count = static_cast<int>(lines.size());
  guide.Last = std::max(0, count - guide.Rows);
  guide.Top = std::clamp(guide.Top, 0, guide.Last);
  for (int i = guide.Top; i < std::min(count, guide.Top + guide.Rows); ++i)
    rows.push_back(std::move(lines[i]));
  rows.push_back(filler());
  rows.push_back(separator() | color(Rule));
  auto hint = TerminalText::tr("Esc Back   PgUp/PgDn Scroll");
  if (!guide.Filter.isEmpty())
    hint += "   " + TerminalText::tr("Ctrl-U Clear");
  rows.push_back(shortcuts(hint, column) | hcenter);
  return vbox(std::move(rows)) | size(WIDTH, EQUAL, column) | hcenter;
}

Element WorkspaceScreen::render() {
  ClickTargets.clear();
  const auto dims = ftxui::Terminal::Size();
  const int width = std::max(1, dims.dimx);
  if (Guide)
    return guideView(width, dims.dimy);
  if (Current == Page::Home && Client.connected())
    return home(width, dims.dimy);
  bool hasDetails = false;
  const bool answering = FollowUp.value("busy").toBool();
  const bool setup = Client.connected() && needsSetup();
  QString state = !Client.connected()      ? TerminalText::tr("DISCONNECTED")
                  : stopping()             ? guiText("ExpertTeam", "Stopping")
                  : answering || running() ? TerminalText::tr("RUNNING")
                  : setup                  ? TerminalText::tr("SETUP")
                                           : TerminalText::tr("READY");
  if (Client.busy() && width >= 85)
    state = guiText("Main", "Reading file fingerprints…");
  if (Ticket)
    state = TerminalText::tr("SENDING");
  if (!Client.analysisObjectApprovals().isEmpty())
    state += TerminalText::tr("  F8 APPROVAL");
  const auto statusColor = setup || !Client.connected()       ? Gold
                           : answering || running() || Ticket ? Accent
                                                              : Ready;
  // A short split needs the two heading rows for the protocol and URL.
  Elements view;
  if (Current != Page::Provider || dims.dimy >= 10) {
    const auto brand = width < 54 ? " ND  " : "  NeverD Harness  ";
    const int room =
        std::max(1, width - string_width(brand) - columns(state) - 3);
    const auto project = Client.activeProject();
    auto heading = chatHeading(plain(field(project, "name")),
                               plain(field(project, "sessionTitle")), room);
    if (auto *target = side()) {
      auto active = chatHeading(guiText("Main", "Side chat"),
                                plain(target->title()), room, "↳ ");
      if (!heading.isEmpty() && columns(active) + 5 + columns(heading) <= room)
        active += "  ·  " + heading;
      heading = std::move(active);
    }
    if (Current == Page::Chat && width >= 85) {
      const auto experts = expertStatus();
      if (!experts.isEmpty())
        heading += "  ·  /experts  " + experts;
    }
    view.push_back(hbox({text(brand) | bold, label(heading) | xflex, text("  "),
                         label(state) | bold | color(statusColor), text(" ")}));
    view.push_back(separator() | color(Rule));
  }
  // A delayed notice replaces the footer rule to keep the composer, the
  // setup fields and their click targets in place.
  const auto feedback = Current == Page::Provider && Feedback.isEmpty()
                            ? providerNotice(width - (width >= 60 ? 2 : 0))
                            : Feedback;
  const bool showRule = feedback.isEmpty() ||
                        (Current != Page::Chat && Current != Page::Provider);
  const int availableRows =
      dims.dimy - static_cast<int>(view.size()) - 1 - showRule;
  // Keep the form title, filter and selected field visible as hints wrap.
  const int noticeLimit =
      Current == Page::Options ? std::clamp(availableRows - 3, 1, 5) : 1;
  auto notices = feedbackRows(feedback, width, noticeLimit);
  const int height = availableRows - static_cast<int>(notices.size());
  if (Current == Page::Chat) {
    view.push_back(conversation(width, height, setup));
  } else if (Current == Page::Image) {
    view.push_back(imageView(width, height));
  } else if (Current == Page::File) {
    view.push_back(fileView(width, height));
  } else if (Current == Page::Provider) {
    view.push_back(providerView(width, height));
  } else if (Current == Page::Field) {
    const int column = std::clamp(width - 4, 1, 72);
    const bool padded = dims.dimy >= 10;
    FieldWidth = std::max(1, column - 3 - (padded ? 2 : 0));
    Elements header{label(Title) | bold};
    if (!FollowUp.isEmpty()) {
      const auto anchor = FollowUp.value("anchor").toMap();
      const auto excerpt = field(anchor, "text").simplified();
      header.push_back(terminalLine(clipped("› " + plain(excerpt), column)) |
                       color(Accent));
      if (setup)
        header.push_back(shortcut(setupHint(column), "F9"));
      if (height >= 9) {
        // Keep the scope of the request legible in a narrow split and in
        // longer translations. Leave room to read and edit the draft.
        std::vector<Line> scope;
        appendLines(
            scope,
            guiText("PassageThread",
                    "Only this quote and its follow-ups are sent. No tools."),
            column, LineKind::Question);
        if (static_cast<int>(header.size() + scope.size()) <= height - 5)
          for (const auto &line : scope)
            header.push_back(terminalLine(line.Text) | color(Muted));
      }
    }
    const int limit =
        std::clamp(height - 3 - static_cast<int>(header.size()), 1, 14);
    auto body = Multiline ? vbox(inputLines(Entry, FieldValue, FieldCursor,
                                            FieldWidth, limit))
                          : inputView(Entry, FieldValue);
    auto input = hbox({text(" › ") | color(Accent) | bold, body | xflex});
    if (Multiline)
      input |= size(HEIGHT, EQUAL, limit);
    if (padded)
      input |= borderEmpty;
    input |= bgcolor(Panel);
    header.push_back(input);
    view.push_back(vbox(std::move(header)) | size(WIDTH, EQUAL, column) |
                   center | flex);
  } else if (Current == Page::Quit) {
    view.push_back(label(Title) | bold);
    if (!Body.isEmpty())
      view.push_back(label(Body));
    view.push_back(filler());
  } else if (listPage()) {
    view.push_back(pickerView(width, height, hasDetails));
  } else {
    view.push_back(readerView(width, height));
  }
  for (auto &notice : notices)
    view.push_back(std::move(notice));
  if (showRule)
    view.push_back(separator() | color(Rule));
  QString hint = TerminalText::tr("Esc Back   PgUp/PgDn Scroll");
  switch (Current) {
  case Page::Home:
    break;
  case Page::Chat: {
    QStringList keys;
    if (running() || !pending().isEmpty()) {
      const bool canSteer =
          running() && steeringIssue(usage().value("run").toMap()).isEmpty();
      const auto enter =
          BracketedPasteConfirmed ? QStringLiteral(" (Enter)") : QString{};
      const bool steer = State.steerOnEnter && canSteer;
      keys << "F5 " + guiText("InputQueue", "Queue") +
                  (steer ? QString{} : enter);
      if (canSteer)
        keys << "F6 " + guiText("InputQueue", "Add now") +
                    (steer ? enter : QString{});
    } else {
      keys << (BracketedPasteConfirmed ? "Enter " : "F5 ") +
                  TerminalText::tr("Send");
    }
    if (running())
      keys << TerminalText::tr("F7 Stop");
    if (Located) {
      hint = Located->Run.isEmpty()
                 ? TerminalText::tr("Ctrl-F Find   Esc Latest")
                 : TerminalText::tr(
                       "F4 Evidence for this turn   Ctrl-F Find   Esc Latest");
      // A follow-up can be sent directly from the selected passage. Keep
      // its send or queue shortcut visible alongside that turn's evidence.
      if (!Draft.empty() || !attachments().isEmpty())
        hint.prepend(keys.join("  ") + "  ");
      if (!SearchedFor.isEmpty())
        hint += "   Ctrl-G " + guiText("ChatFindBar", "Next match") +
                "   Alt-G " + guiText("ChatFindBar", "Previous match");
      break;
    }
    if (isSide())
      keys << "Esc " + guiText("ResearchView", "Main conversation");
    keys << TerminalText::tr("F4 Evidence");
    if (BracketedPasteConfirmed)
      keys << TerminalText::tr("%1 New line").arg("Ctrl-N");
    keys << TerminalText::tr("Ctrl-P Commands")
         << TerminalText::tr("F2 Workspace");
    if (!Ticket && !running() && !Messages.empty()) {
      const auto map =
          "Ctrl-T " + guiText("ChatTranscript", "Conversation map");
      if (columns(keys.join("  ") + "  " + map) <= width)
        keys << map;
    }
    keys << TerminalText::tr("Ctrl-F Find") << TerminalText::tr("F3 Activity");
    hint = keys.join("  ");
    break;
  }
  case Page::Search:
    hint = width < 64
               ? TerminalText::tr("↑↓ Choose  Enter Jump  Esc Back")
               : TerminalText::tr("↑↓ Choose   Enter Go to match   Esc Chat");
    hint += "   F6 " + guiText("ChatFindBar", "Search options");
    break;
  case Page::File:
    hint = "Ctrl-S " + guiText("FunctionModesEditor", "Save") + "   Ctrl-O " +
           guiText("EditorWorkspace", "Code editor") + "   Ctrl-F " +
           guiText("CodeEditor", "Find") + "   Ctrl-G " +
           guiText("EditorWorkspace", "Line %1").arg("…") + "   Ctrl-T " +
           guiText("Main", "Project files") + "   " +
           (Back ? "Esc " + guiText("PathDialog", "Back")
                 : TerminalText::tr("Esc Chat"));
    if (reviewingFile())
      hint = "F7 " + guiText("CodeEditor", "Next change") + "   F8 " +
             guiText("CodeEditor", "Previous change") + "   " + hint;
    break;
  case Page::Options:
    hint = "F5 " + Sheet.ApplyLabel + "   " +
           TerminalText::tr("↑↓ Choose   Enter Select   Esc Back");
    break;
  case Page::Sessions:
    hint = "F6 " + guiText("ProjectSidebar", "Conversation menu") + "   " +
           TerminalText::tr("↑↓ Choose   Enter Select   Esc Back");
    break;
  case Page::Commands:
    hint = TerminalText::tr("↑↓ Choose   Enter Select   Esc Back");
    if (width >= 65)
      hint += "   Tab /…";
    break;
  case Page::Confirm:
    hint = TerminalText::tr("Y Confirm   Esc Cancel   PgUp/PgDn Scroll");
    break;
  case Page::Image:
    hint = imageHint(width);
    break;
  case Page::Workspace:
  case Page::Picker:
  case Page::Queue:
    hint = TerminalText::tr("↑↓ Choose   Enter Select   Esc Back");
    if (Current == Page::Queue && hasDetails)
      hint = "F6 " + guiText("InputQueue", "Steer") + "   " + hint;
    if (Current == Page::Workspace && Filter.isEmpty())
      hint += "   Ctrl-K " + guiText("ProjectSidebar", "Conversations");
    if (Browsing)
      hint = "F6 " + guiText("PathDialog", "Locations") + "   " + hint;
    if (Current == Page::Picker && hasDetails)
      hint = "F6 " + guiText("ExecutionView", "Details") + "   " + hint;
    break;
  case Page::ProviderModels:
    hint = TerminalText::tr("↑↓ Choose   Enter Select   Esc Model settings");
    break;
  case Page::Field:
    if (!FollowUp.isEmpty()) {
      hint = followUpEditorKeys().join("   ");
      break;
    }
    if (PasteImage) {
      // Reserve the keys first so long translations cannot hide preview,
      // paste or cancel. Spend any remaining width on the most useful labels.
      const bool empty = FieldValue.empty();
      QStringList keys{"F3", "F5"};
      if (empty)
        keys << "F6";
      keys << "Esc";
      const QString gap = width < 64 ? "  " : "   ";
      int room = width - columns(keys.join(gap));
      auto describe = [&](int i, const QString &description) {
        const int needed = columns(description) + 1;
        if (needed <= room) {
          keys[i] += " " + description;
          room -= needed;
        }
      };
      if (empty)
        describe(2, TerminalText::tr("Paste image"));
      describe(1, guiText("ImageStrip", "View image"));
      describe(0, guiText("Main", "Browse…"));
      describe(empty ? 3 : 2, guiText("ImageStrip", "Close"));
      hint = keys.join(gap);
      break;
    }
    hint = Multiline
               ? TerminalText::tr(
                     "F5 Save   Enter New line   Ctrl-U Clear   Esc Cancel")
               : TerminalText::tr("Enter Apply   Esc Cancel");
    if (FilterPaste)
      hint += "   " + TerminalText::tr("Ctrl-U Clear");
    if (FieldPath != PathKind::None)
      hint = "F3 " + guiText("Main", "Browse…") + "   " + hint;
    break;
  case Page::Approval:
    if (More)
      hint = "Y " + guiText("ObjectApprovalCard", "Allow once") + "   N " +
             guiText("ObjectApprovalCard", "Decline this time") + "   F6 " +
             MoreLabel + "   " + TerminalText::tr("Esc Chat");
    else
      hint =
          TerminalText::tr("Y Allow   N Decline   PgUp/PgDn Scroll   Esc Chat");
    break;
  case Page::Quit:
    hint = Client.connected()
               ? TerminalText::tr("Y Quit   Esc Back")
               : TerminalText::tr("Ctrl-R Reconnect   Y Quit   Esc Back");
    break;
  case Page::Provider: {
    hint = TerminalText::tr(
        "Tab Next field   F3 Browse models   F5 Save   Esc Cancel");
    const auto more =
        "   F6 " + guiText("ModelSettings", "Advanced run settings");
    if (columns(hint + more) <= width)
      hint += more;
    if (columns(hint) > width)
      hint = TerminalText::tr("F3 Models  F5 Save  Tab Next  Esc Back");
    if (columns(hint) > width)
      hint = TerminalText::tr("F3 Models  F5 Save  Esc Back");
    if (columns(hint) > width)
      hint = "F3  F5 " + guiText("FunctionModesEditor", "Save") + "  Esc";
    break;
  }
  case Page::Activity:
    if (!pending().isEmpty())
      hint = "Enter " + guiText("InputQueue", "Queue") + "   " + hint;
    break;
  case Page::Reader: {
    if (Mark) {
      QStringList marked{"Enter " + guiText("SelectionActions", "Quote")};
      if (Passage && canAskSeparately(Passage->Message))
        marked << "F5 " + (width < 40
                               ? guiText("ChatTranscript", "Follow-ups")
                               : guiText("SelectionActions", "Ask separately"));
      if (!isSide())
        marked << "Ctrl-B " + guiText("SelectionActions", "Ask in side chat");
      marked << "Ctrl-Y " + guiText("ChatTranscript", "Copy")
             << "Esc " + guiText("Main", "Cancel");
      hint = marked.join("  ");
      break;
    }
    if (ReaderFinding) {
      hint = "Enter " + guiText("ChatFindBar", "Next match") + "   ↑ " +
             guiText("ChatFindBar", "Previous match") + "   Esc " +
             guiText("ChatFindBar", "Close search");
      if (Passage && ReaderMatch >= 0)
        hint = "F6 " + TerminalText::tr("Select text") + "   " + hint;
      if (FollowUp.value("busy").toBool())
        hint = ReaderKeys.front().Hint + "   " + hint;
      break;
    }
    if (EvidenceId.isEmpty()) {
      if (!Passage)
        hint += "   " + TerminalText::tr("Ctrl-F Find");
      QStringList extra;
      if (More)
        extra << "Enter " + (!FollowUp.isEmpty() && width < 56
                                 ? TerminalText::tr("Ask a follow-up…")
                                 : MoreLabel);
      for (const auto &key : ReaderKeys)
        if (key.enabled())
          extra << key.Hint;
      extra << hint;
      hint = extra.join("   ");
    } else {
      QStringList keys;
      QStringList secondary;
      const bool document =
          field(Client.evidence(), "representation").startsWith("script-");
      if (document && More)
        keys << "Enter " + MoreLabel;
      if (EvidenceOffsets.size() > 1)
        keys << (width < 64 ? TerminalText::tr("P Prev")
                            : TerminalText::tr("P Previous"))
             << TerminalText::tr("R First");
      if (EvidenceNext >= 0)
        keys << TerminalText::tr("N Next");
      keys << TerminalText::tr("A Attach");
      for (const auto &key : ReaderKeys) {
        if (!key.enabled())
          continue;
        if (key.Key == Event::r || key.Key == Event::CtrlY)
          secondary << key.Hint;
        else
          keys << key.Hint;
      }
      if (!Passage)
        secondary << TerminalText::tr("Ctrl-F Find");
      if (width >= 80) {
        if (!document)
          secondary << "Enter " + guiText("Main", "Function evidence");
        secondary << TerminalText::tr("PgUp/PgDn Scroll");
      }
      // Keep a visible path back to the draft. Long translations of raw
      // data and copy must not displace document navigation or search.
      auto back = TerminalText::tr("Esc Chat");
      const int needed = columns(keys.join("  ") + "  " + back);
      const int gap = width < 64 || needed + keys.size() > width ? 2 : 3;
      if (needed > width)
        back = "Esc";
      int remaining = width - columns(back);
      keys << secondary;
      hint.clear();
      const QString spaces(gap, ' ');
      for (const auto &key : keys) {
        remaining -= columns(key) + gap;
        if (remaining < 0)
          break;
        hint += key + spaces;
      }
      hint += back;
    }
    break;
  }
  }
  view.push_back(shortcuts(hint, width) | hcenter);
  if (Current == Page::Workspace && Ticket)
    view.back() = label(TerminalText::tr(
                      "Waiting for the submitted input to be acknowledged.")) |
                  color(Muted) | hcenter;
  if (!Client.connected() && Current != Page::Quit && Current != Page::Search)
    view.back() = label(TerminalText::tr(
                      "Ctrl-R Reconnect   PgUp/PgDn History   F10 Exit")) |
                  bold;
  return vbox(std::move(view));
}

static bool editFilter(QString &filter, const Event &event,
                       bool commands = false) {
  if (event == Event::CtrlU || event == Event::CtrlW) {
    if (event == Event::CtrlU)
      filter.clear();
    else {
      auto pos = filter.size();
      while (pos > 0 && filter[pos - 1].isSpace())
        --pos;
      while (pos > 0 && !filter[pos - 1].isSpace())
        --pos;
      filter.truncate(pos);
    }
    return true;
  }
  if (event.is_character()) {
    auto input = QString::fromStdString(event.character());
    if (commands && filter.isEmpty() && input == "／")
      input = "/";
    filter += input;
    return true;
  }
  if (event == Event::Backspace) {
    QTextBoundaryFinder grapheme(QTextBoundaryFinder::Grapheme, filter);
    grapheme.toEnd();
    const auto previous = grapheme.toPreviousBoundary();
    if (previous >= 0)
      filter.truncate(previous);
    return true;
  }
  return false;
}

bool WorkspaceScreen::handleGuide(const Event &event) {
  auto &guide = *Guide;
  if (event.input() == "\x1b[200~")
    guide.Paste = true;
  else if (event.input() == "\x1b[201~")
    guide.Paste = false;
  else if (guide.Paste && !event.is_character())
    return true;
  else if (event == Event::Escape || event == Event::F1) {
    Guide.reset();
    ClickTargets.clear();
  } else if (event == Event::F10 || event == Event::CtrlQ ||
             event == Event::CtrlC) {
    Guide.reset();
    ClickTargets.clear();
    quit();
  } else if (editFilter(guide.Filter, event))
    guide.Top = 0;
  else if (event == Event::ArrowUp)
    --guide.Top;
  else if (event == Event::ArrowDown)
    ++guide.Top;
  else if (event == Event::PageUp)
    guide.Top -= guide.Rows;
  else if (event == Event::PageDown)
    guide.Top += guide.Rows;
  else if (event == Event::Home)
    guide.Top = 0;
  else if (event == Event::End)
    guide.Top = guide.Last;
  return true;
}

bool WorkspaceScreen::handleList(Event event) {
  if (Browsing && event == Event::F6) {
    directoryActions();
    return true;
  }
  if (editFilter(Filter, event, Current == Page::Commands)) {
    if (ListedFiles)
      Feedback.clear();
    Selected = 0;
    return true;
  }
  const bool finding = Current == Page::Search;
  if (finding)
    updateSearch();
  const auto matching = finding ? std::vector<size_t>{} : matches();
  const int count =
      static_cast<int>(finding ? SearchHits.size() : matching.size());
  if (count == 0)
    return true;
  Selected = std::clamp(Selected, 0, count - 1);
  if ((Current == Page::Picker || Current == Page::Queue) &&
      event == Event::F6 && !Ticket) {
    auto show = Choices[matching[Selected]].Details;
    if (show)
      show();
    return true;
  }
  if (event == Event::ArrowUp)
    --Selected;
  else if (event == Event::ArrowDown)
    ++Selected;
  else if (event == Event::PageUp)
    Selected -= PageRows;
  else if (event == Event::PageDown)
    Selected += PageRows;
  else if (event == Event::Home)
    Selected = 0;
  else if (event == Event::End)
    Selected = count - 1;
  else if (event == Event::Return) {
    // A queue update can reach the screen before its receipt. Let F2 open
    // and filter immediately, but settle the draft in its original chat.
    if (Ticket && Current != Page::Search)
      return true;
    if (finding)
      locate(Selected);
    else
      executeChoice(matching[Selected]);
    return true;
  }
  Selected = std::clamp(Selected, 0, count - 1);
  return true;
}

bool WorkspaceScreen::handle(Event event) {
  if (event == Event::Custom) {
    if (ResumeAfterStop && !stopping()) {
      auto resume = std::exchange(ResumeAfterStop, {});
      if (!running() && !Ticket)
        resume();
    }
    return true;
  }
  if (event.is_mouse()) {
    if (State.mouse && !Pasting && !(Guide && Guide->Paste))
      handleMouse(event.mouse());
    return true;
  }
  Press.reset();
  if (Guide)
    return handleGuide(event);
  if (event == Event::CtrlZ && Current != Page::File && !Pasting)
    return false;
  if (!Pasting && (event.input() == "\x1b[?2004;1$y" ||
                   event.input() == "\x1b[?2004;3$y")) {
    BracketedPasteConfirmed = true;
    return true;
  }
  if (event.input() == "\x1b[200~") {
    if (Current == Page::File && !Pasting)
      rememberFile();
    if (FilterPaste)
      FilterPaste->clear();
    Pasting = true;
    PasteAfterCR = false;
    return true;
  }
  if (event.input() == "\x1b[201~") {
    Pasting = false;
    if (FilterPaste && !FilterPaste->empty()) {
      auto pasted = std::exchange(*FilterPaste, std::string{});
      Feedback = documentFilterError(QString::fromStdString(pasted));
      if (Feedback.isEmpty())
        Entry->OnEvent(Event::Character(std::move(pasted)));
    }
    if (ReaderFinding)
      readerSearch();
    return true;
  }
  if (Pasting) {
    const bool carriageReturn = event.input() == "\r";
    if (std::exchange(PasteAfterCR, carriageReturn) && event == Event::Return)
      return true; // CR already inserted the newline of this CRLF pair.
    if (ReaderFinding) {
      if (event.is_character())
        handleReaderSearch(event);
      return true;
    }
    if (Slash && Current == Page::Commands)
      restoreSlashDraft();
    if (listPage() && event.is_character()) {
      Filter += QString::fromStdString(event.character());
      Selected = 0;
      return true;
    }
    if (!Client.connected())
      return true;
    if (Current == Page::File) {
      if (event.is_character() || event == Event::Tab ||
          event == Event::Return || carriageReturn)
        handleFile(carriageReturn ? Event::Return : event);
    } else if (Current == Page::Provider && event.is_character()) {
      editProvider(event);
    } else if (Current == Page::Field) {
      if (FilterPaste) {
        if (carriageReturn || event == Event::Return)
          *FilterPaste += '\n';
        else if (event == Event::Tab)
          *FilterPaste += '\t';
        else if (event.is_character())
          *FilterPaste += event.character();
      } else if (event.is_character())
        Entry->OnEvent(event);
      else if (Multiline && (carriageReturn || event == Event::Return))
        Entry->OnEvent(Event::Return);
      else if (Multiline && event == Event::Tab)
        Entry->OnEvent(Event::Character("\t"));
    } else if (Current == Page::Chat && !Ticket && !ProjectId.isEmpty()) {
      if (event.is_character())
        editDraft(std::move(event));
      else if (carriageReturn || event == Event::Return)
        editDraft(Event::Return);
      else if (event == Event::Tab)
        editDraft(Event::Character("\t"));
    }
    return true;
  }
  const bool quitting =
      event == Event::F10 || event == Event::CtrlQ || event == Event::CtrlC;
  if (Current == Page::Field && !FollowUp.isEmpty()) {
    if (!Client.connected()) {
      rememberFollowUp();
    } else if (quitting || event == Event::Escape || event == Event::CtrlP ||
               event == Event::F2 || event == Event::F3 || event == Event::F4 ||
               event == Event::F6 || event == Event::F8 || event == Event::F9) {
      // A shortcut can switch pages before the draft timer fires. A failed
      // save should leave the editor available and still allow a warned exit.
      if (!saveFollowUp()) {
        if (!quitting)
          return true;
        rememberFollowUp();
      }
    }
  }
  if (!Client.connected() && event == Event::CtrlR) {
    reconnect();
    return true;
  }
  if (quitting) {
    if (Current != Page::Quit)
      quit();
    return true;
  }
  if (Current == Page::Reader && Preview && !ReaderFinding &&
      event == Event::CtrlL)
    event = Event::CtrlG;
  if (Current == Page::Reader && handlePassage(event))
    return true;
  if (ReaderFinding && handleReaderSearch(event))
    return true;
  if (Current == Page::Reader && Client.connected() &&
      (!ReaderFinding || (event == Event::F7 && !FollowUp.isEmpty()))) {
    for (const auto &key : ReaderKeys) {
      if (!key.enabled())
        continue;
      if (event == key.Key || (event == Event::R && key.Key == Event::r) ||
          (event == Event::F && key.Key == Event::f) ||
          (event == Event::A && key.Key == Event::a) ||
          (event == Event::S && key.Key == Event::s) ||
          (event == Event::N && key.Key == Event::n) ||
          (event == Event::P && key.Key == Event::p)) {
        auto action = key.Run;
        action();
        return true;
      }
    }
  }
  if (Current == Page::Reader && event == Event::CtrlF) {
    readerSearch();
    return true;
  }
  if (Current == Page::Search && event == Event::F6 && Client.connected()) {
    searchOptions();
    return true;
  }
  // A search starting with Y or N must not confirm a post, answer an
  // approval or discard unsaved edits. Cancel a pending update on exit too.
  const bool searchFromPrompt =
      event == Event::CtrlK &&
      (Current == Page::Confirm || Current == Page::Approval ||
       Current == Page::Quit);
  if (event == Event::Escape || searchFromPrompt) {
    State.installUpdate.clear();
    FinishClose.stop();
  }
  if (searchFromPrompt)
    chat();
  if (event == Event::Escape) {
    if (Current == Page::ProviderModels) {
      returnToProvider();
      return true;
    }
    if (Current == Page::Provider && !ProviderPassage.isEmpty()) {
      Feedback.clear();
      closeProvider();
      return true;
    }
    if (Current == Page::Chat && Located) {
      Located.reset();
      Follow = true;
    } else if (Current == Page::Chat && isSide() && !Ticket &&
               Client.connected()) {
      saveDraft();
      switchChat(false);
      return true;
    }
    if (Back && Client.connected() && Current != Page::Quit) {
      auto back = Back;
      Feedback.clear();
      back();
      return true;
    }
    if (Current == Page::Provider || Current == Page::Field)
      Feedback.clear();
    chat();
    return true;
  }
  if (Current == Page::Quit) {
    if (event == Event::y || event == Event::Y)
      quit();
    return true;
  }
  if (event == Event::F1) {
    help();
    return true;
  }
  if (Current == Page::Image) {
    handleImage(event);
    return true;
  }
  if (Current == Page::File && Client.connected())
    return handleFile(event);
  if (event == Event::CtrlP) {
    if (!Client.connected())
      return true;
    chat();
    saveDraft();
    actions();
    return true;
  }
  if ((event == Event::CtrlG || event == Event::AltG) &&
      Current == Page::Chat) {
    stepMatch(event == Event::CtrlG ? 1 : -1);
    return true;
  }
  if (event == Event::CtrlF && Current == Page::Chat) {
    search();
    return true;
  }
  if (!Client.connected()) {
    if (Current == Page::Search)
      return handleList(event);
    if (Current == Page::Chat && event == Event::PageUp) {
      Follow = false;
      Top = std::max(0, Top - PageRows);
    } else if (Current == Page::Chat && event == Event::PageDown) {
      Top += PageRows;
    }
    return true;
  }
  if (event == Event::CtrlO && Current == Page::Chat && !Ticket &&
      !ProjectId.isEmpty()) {
    saveDraft();
    fileTabs();
    return true;
  }
  if (event == Event::CtrlR && Current == Page::Chat && !Ticket) {
    saveDraft();
    prompts();
    return true;
  }
  if (event == Event::CtrlT && Current == Page::Chat && !Ticket &&
      !Messages.empty()) {
    saveDraft();
    conversationMap({});
    return true;
  }
  if (event == Event::CtrlK && !Ticket) {
    if (InSharing && (Current == Page::Picker || Current == Page::Reader))
      chat();
    if (Current == Page::Chat) {
      saveDraft();
      sessions();
      return true;
    }
    if (Current == Page::Workspace || Current == Page::Home) {
      // F2 lists conversations for the active project only. Let the
      // same query search the other projects and keep Esc reversible.
      auto restore = [this, query = Filter, index = Selected] {
        workspace();
        Filter = query;
        Selected = index;
      };
      sessions(Filter);
      Back = std::move(restore);
      return true;
    }
  }
  if (event == Event::F2) {
    chat();
    workspace();
    return true;
  }
  if (event == Event::CtrlL && Current != Page::Provider &&
      Current != Page::ProviderModels && Current != Page::Field) {
    chat();
    languages();
    return true;
  }
  if (event == Event::F9 && Current != Page::Provider &&
      Current != Page::ProviderModels) {
    if (!Ticket)
      configureDraftModel();
    return true;
  }
  if (event == Event::F3) {
    if (Current == Page::Field && FieldPath != PathKind::None) {
      browsePath();
      return true;
    }
    if (Current == Page::Provider) {
      browseModels();
      return true;
    }
    chat();
    activity();
    return true;
  }
  if (event == Event::F4) {
    const QString run =
        Current == Page::Chat && Located ? Located->Run : QString{};
    chat();
    evidence(run);
    return true;
  }
  if (event == Event::F8) {
    chat();
    approvals();
    return true;
  }
  if (event == Event::F7 && !FollowUp.isEmpty())
    return true; // A follow-up cannot stop the main conversation.
  if (event == Event::F7 && (running() || ResumeAfterStop)) {
    stop();
    return true;
  }
  if (Current == Page::Approval && event == Event::F6 && More) {
    auto action = More;
    action();
    return true;
  }
  if (Current == Page::Approval && (event == Event::y || event == Event::Y ||
                                    event == Event::n || event == Event::N)) {
    if (Client.resolveAnalysisObjectApproval(ApprovalId, event == Event::y ||
                                                             event == Event::Y))
      approvals();
    return true;
  }
  if (Current == Page::Confirm && (event == Event::y || event == Event::Y) &&
      Accept) {
    auto action = Accept;
    action();
    return true;
  }
  if (Current == Page::Reader || Current == Page::Activity ||
      Current == Page::Confirm || Current == Page::Approval) {
    if (event == Event::Return && Current == Page::Activity &&
        !pending().isEmpty())
      queue();
    else if (event == Event::Return && More && Current == Page::Reader) {
      auto action = More;
      action();
    } else if (event == Event::Home)
      ReaderTop = 0;
    else if (event == Event::End)
      ReaderTop = static_cast<int>(ReaderLines.size());
    else if (event == Event::ArrowUp)
      --ReaderTop;
    else if (event == Event::ArrowDown)
      ++ReaderTop;
    else if (event == Event::PageUp)
      ReaderTop -= PageRows;
    else if (event == Event::PageDown)
      ReaderTop += PageRows;
    else if (!EvidenceId.isEmpty() && EvidenceNext >= 0 &&
             (event == Event::n || event == Event::N))
      readEvidence(EvidenceId, EvidenceNext);
    else if (!EvidenceId.isEmpty() && EvidenceOffsets.size() > 1 &&
             (event == Event::p || event == Event::P))
      readEvidence(EvidenceId, EvidenceOffsets.at(EvidenceOffsets.size() - 2));
    else if (!EvidenceId.isEmpty() && EvidenceOffsets.size() > 1 &&
             (event == Event::r || event == Event::R))
      readEvidence(EvidenceId);
    else if (!EvidenceId.isEmpty() &&
             (event == Event::a || event == Event::A)) {
      Client.attachEvidence(EvidenceId, isSide());
      chat();
    }
    return true;
  }
  if (Current == Page::Options && event == Event::F5) {
    applyOptions();
    return true;
  }
  if ((Current == Page::Commands || Current == Page::Sessions) &&
      handleCommand(event))
    return true;
  if (listPage())
    return handleList(event);
  if (Current == Page::Provider) {
    if (event == Event::F5)
      saveProvider();
    else if (event == Event::F6)
      providerOptions();
    else
      editProvider(event);
    return true;
  }
  if (Current == Page::Field) {
    if (event == Event::F6 && !FollowUp.isEmpty()) {
      showFollowUp(FollowUp);
    } else if (event == Event::F6 && PasteImage && FieldValue.empty()) {
      auto paste = PasteImage;
      paste();
    } else if ((!Multiline && event == Event::Return) || event == Event::F5) {
      auto action = AcceptField;
      const auto text = QString::fromStdString(FieldValue);
      if (action && action(Multiline || FilterPaste ? text : text.trimmed()) &&
          Current == Page::Field)
        chat();
    } else if (event == Event::CtrlU) {
      FieldValue.clear();
      FieldCursor = 0;
      if (!FollowUp.isEmpty())
        SaveFollowUp.start();
      if (FilterPaste)
        Feedback.clear();
    } else if (Multiline && FieldWidth &&
               (event == Event::ArrowUp || event == Event::ArrowDown))
      moveInputCursor(FieldValue, FieldCursor, FieldWidth,
                      event == Event::ArrowDown);
    else if (Multiline && event == Event::Tab)
      Entry->OnEvent(Event::Character("\t"));
    else
      Entry->OnEvent(event);
    return true;
  }
  if (!Ticket && !ProjectId.isEmpty() && event == Event::CtrlS) {
    swapDraft();
  } else if (!Ticket && !ProjectId.isEmpty() && event == Event::CtrlB) {
    saveDraft();
    sideChats();
  } else if (!Ticket && !ProjectId.isEmpty() && event.is_character() &&
             event.character() == "@" &&
             DraftCursor == static_cast<int>(Draft.size()) &&
             (Draft.empty() || Draft.back() == ' ' || Draft.back() == '\n' ||
              Draft.back() == '\t')) {
    // A typed @ at a word boundary invokes context. An email address, a
    // restored draft and a bracketed paste always remain literal.
    saveDraft();
    contextMenu();
  } else if (!Ticket && Draft.empty() && !ProjectId.isEmpty() &&
             event.is_character() &&
             (event.character() == "/" || event.character() == "／")) {
    slashInput({});
  } else if (!Ticket && Draft.empty() && !Messages.empty() &&
             event == Event::ArrowUp) {
    prompts();
  } else if (!Ticket && Draft.empty() && event == Event::ArrowUpCtrl) {
    for (auto it = Messages.crbegin(); it != Messages.crend(); ++it) {
      if (it->value("role") == "user") {
        insertPrompt(it->value("text").toString());
        break;
      }
    }
  } else if (Draft.empty() && (event == Event::Home || event == Event::End)) {
    Located.reset();
    Follow = event == Event::End;
    Top = 0;
  } else if (event == Event::PageUp || event == Event::PageDown) {
    scrollTranscript(event == Event::PageUp ? -PageRows : PageRows);
  } else if (event == Event::F5 || event == Event::F6 ||
             (BracketedPasteConfirmed && event == Event::Return)) {
    send(event == Event::F6 ||
         (event == Event::Return && State.steerOnEnter && running() &&
          steeringIssue(usage().value("run").toMap()).isEmpty()));
  } else if (!Ticket && !ProjectId.isEmpty()) {
    editDraft(event == Event::CtrlN ? Event::Return : event);
  }
  return true;
}

} // namespace terminal

void TerminalText::installLanguage(const QString &code) {
  static QTranslator translator;
  QCoreApplication::removeTranslator(&translator);
  auto language = installTranslations(code);
  if (language != "en" && translator.load(":/i18n/neverd-harness-tui_" +
                                          language.replace('-', '_') + ".qm"))
    QCoreApplication::installTranslator(&translator);
}

int runTerminal(WorkspaceClient &client, TerminalState &state) {
  auto screen = ftxui::App::FullscreenAlternateScreen();
  screen.TrackMouse(state.mouse);
  screen.TrackMouseHover(false);
  screen.ForceHandleCtrlC(false);
  // Undo in the editor consumes Ctrl-Z, everywhere else the shell can suspend.
  screen.ForceHandleCtrlZ(false);
  terminal::WorkspaceScreen workspace(client, screen, state);
  ftxui::Loop loop(&screen, workspace.component());
  // Treat Return as submit only when the terminal confirms bracketed paste.
  // Unmarked multi-line pastes on older terminals remain edits to the draft.
  std::fputs("\x1b[?2004h\x1b[?2004$p", stdout);
  std::fflush(stdout);
  QTimer input;
  QObject::connect(&input, &QTimer::timeout, &workspace, [&] {
    loop.RunOnce();
    if (loop.HasQuitted())
      QCoreApplication::quit();
  });
  input.start(16);
  const int result = QCoreApplication::exec();
  std::fputs("\x1b[?2004l", stdout);
  std::fflush(stdout);
  return client.connected() ? result : 1;
}
} // namespace neverd::harness
