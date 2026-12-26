//===- main.cpp - NeverD Harness terminal workspace -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "Terminal.h"
#include "TerminalText.h"
#include "client/WorkspaceClient.h"
#include "platform/AppPaths.h"
#include "platform/Translation.h"
#include "platform/WorkbenchSettings.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QTextStream>
#include <QTranslator>
#include <cstdio>
#ifdef Q_OS_WIN
#include <QScopeGuard>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {
bool terminal(FILE *stream) {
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
  parser.addOption({"project",
                    TerminalText::tr("Open an existing Harness project."),
                    "directory"});
  parser.addOption({"data-dir",
                    TerminalText::tr("Use this Harness data directory."),
                    "directory"});
  parser.addOption(
      {"language", TerminalText::tr("Select the interface language."), "code"});
}
} // namespace

int main(int argc, char **argv) {
  using namespace neverd::harness;
  QCoreApplication app(argc, argv);
  app.setApplicationName("neverd-harness-tui");
  app.setApplicationVersion("0.1.0");
  app.setOrganizationName("NeverSight");

  QCommandLineParser languageOptions;
  configureOptions(languageOptions);
  languageOptions.parse(app.arguments());
  const auto language = installTranslations(
      languageOptions.isSet("language") ? languageOptions.value("language")
                                        : workbenchLanguage());
  QTranslator terminalTranslator;
  if (language == "zh-CN" &&
      terminalTranslator.load(":/i18n/neverd-harness-tui_zh_CN.qm"))
    app.installTranslator(&terminalTranslator);
  QCommandLineParser parser;
  configureOptions(parser);
  parser.process(app);
  if (!parser.positionalArguments().isEmpty())
    parser.showHelp(2);
  if (!terminal(stdin) || !terminal(stdout)) {
    QTextStream(stderr) << TerminalText::tr(
        "neverd-harness-tui requires an interactive terminal. "
        "Use neverd-harness run for headless prompts.\n");
    return 2;
  }
#ifdef Q_OS_WIN
  // Startup diagnostics and the lock retry prompt precede FTXUI's screen.
  // FTXUI also sets both console code pages while drawing the conversation.
  const auto inputCodePage = GetConsoleCP();
  const auto outputCodePage = GetConsoleOutputCP();
  if (inputCodePage && inputCodePage != CP_UTF8)
    SetConsoleCP(CP_UTF8);
  if (outputCodePage && outputCodePage != CP_UTF8)
    SetConsoleOutputCP(CP_UTF8);
  const auto restoreCodePages = qScopeGuard([=] {
    if (inputCodePage && inputCodePage != CP_UTF8)
      SetConsoleCP(inputCodePage);
    if (outputCodePage && outputCodePage != CP_UTF8)
      SetConsoleOutputCP(outputCodePage);
  });
#endif
  const QString directory = harnessHome(parser.value("data-dir"));
  QTextStream input(stdin);
  QTextStream errors(stderr);
  TerminalState state;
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
      if (!state.reconnect)
        return result;
      continue;
    }
    errors << error << TerminalText::tr("\n[r] Retry   [Enter] Exit\n")
           << Qt::flush;
    if (input.readLine().trimmed().compare("r", Qt::CaseInsensitive) != 0)
      return 1;
  }
}
