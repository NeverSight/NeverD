//===- main.cpp - NeverD Harness terminal workspace -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "Terminal.h"
#include "TerminalText.h"
#include "TerminalUpdates.h"
#include "client/WorkspaceClient.h"
#include "platform/AppPaths.h"
#include "platform/AppearanceSettings.h"
#include "platform/WorkbenchSettings.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QTextStream>
#include <cstdio>
#ifdef Q_OS_WIN
#include <QScopeGuard>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {
// Standalone installations may lack Qt's optional qtbase translations.
// Keep the parser's own help and diagnostics in the embedded catalogs.
[[maybe_unused]] constexpr const char *ParserMessages[] = {
    QT_TRANSLATE_NOOP("QCommandLineParser",
                      "Displays help on commandline options."),
    QT_TRANSLATE_NOOP("QCommandLineParser",
                      "Displays help, including generic Qt options."),
    QT_TRANSLATE_NOOP("QCommandLineParser", "Displays version information."),
    QT_TRANSLATE_NOOP("QCommandLineParser", "[options]"),
    QT_TRANSLATE_NOOP("QCommandLineParser", "Usage: %1"),
    QT_TRANSLATE_NOOP("QCommandLineParser", "Options:"),
    QT_TRANSLATE_NOOP("QCommandLineParser", "Unknown option '%1'."),
    QT_TRANSLATE_NOOP("QCommandLineParser", "Unknown options: %1."),
    QT_TRANSLATE_NOOP("QCommandLineParser", "Missing value after '%1'."),
    QT_TRANSLATE_NOOP("QCommandLineParser", "Unexpected value after '%1'."),
};

bool isTerminal(FILE *stream) {
#ifdef Q_OS_WIN
  return ::_isatty(::_fileno(stream));
#else
  return ::isatty(::fileno(stream));
#endif
}
void configureOptions(QCommandLineParser &parser) {
  using neverd::harness::TerminalText;
  parser.setApplicationDescription(
      TerminalText::tr("Open the NeverD Harness terminal workspace."));
  parser.addHelpOption();
  parser.addVersionOption();
  parser.addOption(
      {"mouse", TerminalText::tr("Enable mouse clicks and wheel scrolling.")});
  parser.addOption({"project",
                    TerminalText::tr("Open an existing Harness project."),
                    TerminalText::tr("directory")});
  parser.addOption({"data-dir",
                    TerminalText::tr("Use this Harness data directory."),
                    TerminalText::tr("directory")});
  parser.addOption({"language",
                    TerminalText::tr("Select the interface language.") + " (" +
                        neverd::harness::interfaceLanguages().join(", ") + ")",
                    TerminalText::tr("code")});
}
} // namespace

int main(int argc, char **argv) {
  using namespace neverd::harness;
  if (argc == 2 && QByteArrayView(argv[1]) == ClipboardReader) {
    if (isTerminal(stdin) || isTerminal(stdout))
      return 2;
    return serveClipboardImage(argc, argv);
  }
  QCoreApplication app(argc, argv);
  app.setApplicationName("neverd-harness-tui");
  app.setApplicationVersion("0.1.0");
  app.setOrganizationName("NeverSight");

  QCommandLineParser languageOptions;
  configureOptions(languageOptions);
  languageOptions.parse(app.arguments());
  const auto directory = harnessHome(languageOptions.value("data-dir"));
  const auto preferences = appearance::read(appearance::filePath(directory));
  TerminalText::installLanguage(languageOptions.isSet("language")
                                    ? languageOptions.value("language")
                                    : appearance::language(preferences));
  QCommandLineParser parser;
  configureOptions(parser);
#ifdef Q_OS_WIN
  // Qt prints help and parse errors before the FTXUI screen exists. Its
  // parser calls exit(), so the restoration guard needs static lifetime.
  static const auto inputCodePage = isTerminal(stdin) ? GetConsoleCP() : 0u;
  static const auto outputCodePage =
      isTerminal(stdout) || isTerminal(stderr) ? GetConsoleOutputCP() : 0u;
  if (inputCodePage && inputCodePage != CP_UTF8)
    SetConsoleCP(CP_UTF8);
  if (outputCodePage && outputCodePage != CP_UTF8)
    SetConsoleOutputCP(CP_UTF8);
  static const auto restoreCodePages = qScopeGuard([] {
    std::fflush(stdout);
    std::fflush(stderr);
    if (inputCodePage && inputCodePage != CP_UTF8)
      SetConsoleCP(inputCodePage);
    if (outputCodePage && outputCodePage != CP_UTF8)
      SetConsoleOutputCP(outputCodePage);
  });
#endif
  parser.process(app);
  if (!parser.positionalArguments().isEmpty())
    parser.showHelp(2);
  if (!isTerminal(stdin) || !isTerminal(stdout)) {
    QTextStream(stderr) << TerminalText::tr(
        "neverd-harness-tui requires an interactive terminal. "
        "Use neverd-harness run for headless prompts.\n");
    return 2;
  }
  QTextStream input(stdin);
  QTextStream errors(stderr);
  TerminalState state;
  state.mouse = parser.isSet("mouse");
  state.steerOnEnter = preferences.value("followUp") == "steer";
  for (;;) {
    WorkspaceClient workspace(directory);
    QString error;
    const auto project =
        state.reconnect ? state.directory : parser.value("project");
    if (workspace.initialize(project, error)) {
      workspace.captureDiagnostics();
      if (state.reconnect && !state.session.isEmpty() &&
          state.project == workspace.activeId() &&
          state.session !=
              workspace.activeProject().value("sessionId").toString())
        workspace.selectSession(state.project, state.session);
      state.reconnect = false;
      const int result = runTerminal(workspace, state);
      if (!state.reconnect) {
        if (result == 0 && !state.installUpdate.isEmpty())
          break;
        return result;
      }
      continue;
    }
    errors << error << TerminalText::tr("\n[r] Retry   [Enter] Exit\n")
           << Qt::flush;
    if (input.readLine().trimmed().compare("r", Qt::CaseInsensitive) != 0)
      return 1;
  }
  // The workspace and CLI process must be fully closed before updating.
  return terminal::runInstalledUpdate(state);
}
