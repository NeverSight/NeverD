//===- main.cpp - NeverD Harness terminal workspace -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "Terminal.h"
#include "client/WorkspaceClient.h"
#include "platform/AppPaths.h"
#include "platform/Translation.h"
#include "platform/WorkbenchSettings.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QTextStream>
#include <cstdio>
#ifdef Q_OS_WIN
#include <io.h>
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
} // namespace

int main(int argc, char **argv) {
  using namespace neverd::harness;
  QCoreApplication app(argc, argv);
  app.setApplicationName("neverd-harness-tui");
  app.setApplicationVersion("0.1.0");
  app.setOrganizationName("NeverSight");

  QCommandLineParser parser;
  parser.setApplicationDescription("Open the NeverD Harness terminal workspace.");
  parser.addHelpOption();
  parser.addVersionOption();
  parser.addOption({"project", "Open an existing Harness project.", "directory"});
  parser.addOption({"data-dir", "Use this Harness data directory.", "directory"});
  parser.addOption({"language", "Select the language for Harness runtime messages.", "code"});
  parser.process(app);
  if (!parser.positionalArguments().isEmpty())
    parser.showHelp(2);
  if (!terminal(stdin) || !terminal(stdout)) {
    QTextStream(stderr) << "neverd-harness-tui requires an interactive terminal. "
                           "Use neverd-harness run for headless prompts.\n";
    return 2;
  }
  installTranslations(parser.isSet("language") ? parser.value("language")
                                                : workbenchLanguage());
  const QString directory = harnessHome(parser.value("data-dir"));
  QTextStream input(stdin);
  QTextStream errors(stderr);
  for (;;) {
    WorkspaceClient workspace(directory);
    QString error;
    if (workspace.initialize(parser.value("project"), error)) {
      workspace.captureDiagnostics();
      return runTerminal(workspace);
    }
    errors << error << "\n[r] Retry   [Enter] Exit\n" << Qt::flush;
    if (input.readLine().trimmed().compare("r", Qt::CaseInsensitive) != 0)
      return 1;
  }
}
