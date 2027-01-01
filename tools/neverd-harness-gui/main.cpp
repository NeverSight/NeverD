//===- main.cpp - Standalone NeverD Harness desktop -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Native application entry point. Project storage and preview do not require
/// LLVM, a model provider, an ND analysis worker, or the workbench to be
/// running.
//===----------------------------------------------------------------------===//

#include "../../neverd-gui/app/DesktopShutdown.h"
#include "Config.h"
#include "DesktopFonts.h"
#include "app/ComposerImages.h"
#include "app/HarnessUpdate.h"
#include "app/PathDirectory.h"
#include "app/ProjectDocument.h"
#include "app/ProjectGit.h"
#include "app/QuickMarkdownDocument.h"
#include "client/WorkspaceClient.h"
#include "platform/AppPaths.h"
#include "platform/HarnessAppearance.h"
#include "platform/HarnessWindowFrame.h"
#include "platform/HarnessWindowPlacement.h"
#include "platform/OfflineQml.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QGuiApplication>
#include <QIcon>
#include <QImage>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMutex>
#include <QMutexLocker>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlProperty>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScreen>
#include <QStandardPaths>
#include <QStyleHints>
#include <QTextStream>
#include <QTimer>
#include <cstdio>
#include <cstdlib>
#include <memory>

namespace {
QString LogPath;
QMutex LogMutex;
void logMessage(QtMsgType type, const QMessageLogContext &,
                const QString &message) {
  QMutexLocker lock(&LogMutex);
  QFile file(LogPath);
  if (file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
    QTextStream stream(&file);
    stream << message << '\n';
  }
  const auto bytes = message.toUtf8();
  std::fprintf(stderr, "%s\n", bytes.constData());
  if (type == QtFatalMsg)
    std::abort();
}
} // namespace

namespace {
struct Text {
  Q_DECLARE_TR_FUNCTIONS(neverd::harness::HarnessGui)
};

void configureOptions(QCommandLineParser &parser) {
  parser.setApplicationDescription(
      Text::tr("NeverD Harness project workspace"));
  parser.addHelpOption();
  parser.addVersionOption();
  parser.addOption({"show-tool-center", Text::tr("Open Tool Center.")});
  parser.addOption(
      {"show-settings", Text::tr("Open model and analysis settings.")});
  parser.addOption(
      {"show-workspace-settings", Text::tr("Open workspace settings.")});
  parser.addOption(
      {"data-dir",
       Text::tr("Harness global data directory (default: ~/.nd_harness)."),
       "directory"});
  parser.addOption({"project",
                    Text::tr("Open an existing Harness project directory."),
                    "directory"});
  parser.addOption({"show-panel",
                    Text::tr("Open files, progress, memory, chat, evidence, "
                             "review or research in the right sidebar."),
                    "view"});
  parser.addOption(
      {"capture",
       Text::tr(
           "Save a native Qt window capture and exit (for UI verification)."),
       "png"});
  parser.addOption(
      {"capture-size",
       Text::tr("Native capture size in logical pixels, WIDTHxHEIGHT."), "size",
       "1360x860"});
}

void openSettingsFrom(QWindow &window, const QByteArray &action) {
  if (action == "settings")
    QMetaObject::invokeMethod(&window, "showSettings");
  else if (action == "tool-center")
    QMetaObject::invokeMethod(&window, "showToolCenter");
  else if (action == "model-settings")
    QMetaObject::invokeMethod(&window, "showModelSettings");
}

/// Bring \p window forward for a second start's request and the token its
/// launcher gave it. Qt's Wayland shell reads the token at
/// the next activation; without one the compositor only asks for attention.
void activateFrom(QWindow &window, const QByteArray &request) {
  const auto separator = request.indexOf(' ');
  const QByteArray token = request.mid(separator + 1).trimmed();
  if (!token.isEmpty())
    qputenv("XDG_ACTIVATION_TOKEN", token);
  if (window.windowStates() & Qt::WindowMinimized)
    window.showNormal();
  window.show();
  window.raise();
  window.requestActivate();
  openSettingsFrom(window, request.left(separator));
}
} // namespace

int main(int argc, char **argv) {
  QCoreApplication::setAttribute(Qt::AA_DontUseNativeMenuBar);
  QCoreApplication::setAttribute(Qt::AA_DontUseNativeMenuWindows);
  QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
  QQuickWindow::setDefaultAlphaBuffer(true);
  QQuickStyle::setStyle("Basic");
#if defined(Q_OS_WIN) && QT_CONFIG(freetype)
  // Match the workbench's grayscale rasterization. Keep any explicit
  // platform selection and leave child processes' environments intact.
  const bool selectFreeType = !qEnvironmentVariableIsSet("QT_QPA_PLATFORM");
  if (selectFreeType)
    qputenv("QT_QPA_PLATFORM", "windows:fontengine=freetype");
#endif
  QGuiApplication app(argc, argv);
#if defined(Q_OS_WIN) && QT_CONFIG(freetype)
  if (selectFreeType)
    qunsetenv("QT_QPA_PLATFORM");
#endif
  // Match the workbench's native glyph rasterization, including CJK at
  // small sizes. Set the default before any QML text items are created.
  QQuickWindow::setTextRenderType(QQuickWindow::NativeTextRendering);
  QCoreApplication::setApplicationName("neverd-harness-gui");
  QCoreApplication::setApplicationVersion("0.1.0");
  QCoreApplication::setOrganizationName("NeverSight");
#ifdef Q_OS_MACOS
  app.setApplicationDisplayName(QStringLiteral("NeverD Harness"));
#endif
  app.setDesktopFileName(QStringLiteral("neverd-harness-gui"));
  app.setWindowIcon(QIcon(":/harness/icons/brand.svg"));
  neverd::gui::fonts::loadBundled(QStringLiteral(":/harness/fonts/"));
  QFont uiFont = neverd::gui::fonts::readingFont();
  if (uiFont.pointSizeF() <= 0)
    uiFont.setPointSizeF(uiFont.pixelSize() * 72.0 /
                         app.primaryScreen()->logicalDotsPerInchY());
  uiFont.setStyleName({});

  // Use the selected data directory's language for Qt's help and errors too.
  QCommandLineParser options;
  configureOptions(options);
  options.parse(app.arguments());
  const QString directory =
      neverd::harness::harnessHome(options.value("data-dir"));
  neverd::harness::HarnessAppearance appearance(directory, uiFont);
  appearance.refresh();
  QCommandLineParser parser;
  configureOptions(parser);
  parser.process(app);
  const QByteArray action = parser.isSet("show-tool-center") ? "tool-center"
                            : parser.isSet("show-workspace-settings")
                                ? "settings"
                            : parser.isSet("show-settings") ? "model-settings"
                                                            : "activate";

  // One window per data directory: a second start brings the first one
  // forward instead of failing on the directory's lock.
  const QString instanceName =
      QStringLiteral("neverd-harness-") +
      QString::fromLatin1(QCryptographicHash::hash(directory.toUtf8(),
                                                   QCryptographicHash::Sha256)
                              .toHex()
                              .left(24));
  if (!parser.isSet("capture")) {
    QLocalSocket running;
    running.connectToServer(instanceName);
    if (running.waitForConnected(neverd::harness::kInstanceProbeMs)) {
      // A Wayland compositor lets the running window take the focus only
      // with the activation token the launcher gave this start.
      running.write(action + ' ' + qgetenv("XDG_ACTIVATION_TOKEN") + "\n");
      running.waitForBytesWritten(neverd::harness::kInstanceProbeMs);
      return 0;
    }
  }
  QLocalServer instances;
  instances.setSocketOptions(QLocalServer::UserAccessOption);
  neverd::gui::DesktopShutdown shutdown;
  if (!parser.isSet("capture") && !instances.listen(instanceName)) {
    QLocalServer::removeServer(instanceName);
    instances.listen(instanceName);
  }
  QString startupError;
  LogPath = QDir(directory).filePath("harness.log");
  qInstallMessageHandler(logMessage);
  neverd::harness::WorkspaceClient controller(directory);
  neverd::harness::ComposerImages images(controller);
  neverd::harness::HarnessUpdate updater;
  controller.initialize(parser.value("project"), startupError,
                        /*automaticTitles=*/true);

  const QString panel = parser.value("show-panel");
  if (!panel.isEmpty() && panel != "files" && panel != "progress" &&
      panel != "memory" && panel != "chat" && panel != "evidence" &&
      panel != "review" && panel != "research")
    startupError = "--show-panel must be files, progress, memory, chat, "
                   "evidence, review or research.";
  neverd::harness::HarnessWindowFrame frame;
  qmlRegisterType<neverd::harness::AttachmentPreview>("NeverD.Harness", 1, 0,
                                                      "AttachmentPreview");
  qmlRegisterType<neverd::harness::ProjectGit>("NeverD.Harness", 1, 0,
                                               "ProjectGit");
  qmlRegisterType<neverd::harness::ProjectDocument>("NeverD.Harness", 1, 0,
                                                    "ProjectDocument");
  qmlRegisterType<neverd::harness::PathDirectory>("NeverD.Harness", 1, 0,
                                                  "PathDirectory");
  qmlRegisterType<neverd::harness::QuickMarkdownDocument>(
      "NeverD.Harness", 1, 0, "MarkdownDocument");
  // Declared before the engine, which asks it for a manager while it lives.
  neverd::harness::OfflineAccessFactory offline;
  QQmlApplicationEngine engine;
  engine.setNetworkAccessManagerFactory(&offline);
  engine.rootContext()->setContextProperty("controller", &controller);
  engine.rootContext()->setContextProperty("imageInput", &images);
  engine.rootContext()->setContextProperty("updater", &updater);
  engine.rootContext()->setContextProperty("windowFrame", &frame);
  engine.rootContext()->setContextProperty("appearance", &appearance);
  engine.rootContext()->setContextProperty("startupError", startupError);
  engine.rootContext()->setContextProperty("initialSidePanel", panel);
  engine.loadFromModule("NeverD.Harness", "Main");
  if (engine.rootObjects().isEmpty())
    return 1;
  auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().front());
  if (!window)
    return 1;
  frame.attach(*window);
  neverd::harness::HarnessWindowPlacement placement(*window,
                                                    !parser.isSet("capture"));
  QObject::connect(
      &instances, &QLocalServer::newConnection, window, [&instances, window] {
        while (auto *peer = instances.nextPendingConnection()) {
          QObject::connect(peer, &QLocalSocket::disconnected, peer,
                           &QObject::deleteLater);
          QObject::connect(peer, &QLocalSocket::readyRead, window,
                           [peer, window] {
                             if (!peer->canReadLine())
                               return;
                             activateFrom(*window, peer->readLine());
                           });
        }
      });
  // Right-to-left languages mirror every item, dialogs and menus included,
  // from the window's root, as the workbench mirrors its widgets.
  const auto mirror = [window, &appearance] {
    auto *context = qmlContext(window);
    QQmlProperty(window->contentItem(), "LayoutMirroring.enabled", context)
        .write(appearance.rightToLeft());
    QQmlProperty(window->contentItem(), "LayoutMirroring.childrenInherit",
                 context)
        .write(true);
  };
  mirror();
  // Refresh inherited choices when returning from the workbench.
  QObject::connect(window, &QWindow::activeChanged, &appearance,
                   [window, &appearance] {
                     if (window->isActive())
                       appearance.refresh();
                   });
  QObject::connect(&appearance,
                   &neverd::harness::HarnessAppearance::languageChanged,
                   &engine, [&engine, &controller, &appearance, mirror] {
                     engine.retranslate();
                     mirror();
                     controller.setLanguage(appearance.language());
                   });
  placement.show();
  QTimer::singleShot(0, &app, [] {
    neverd::gui::removeStaleDesktopFiles(
        QDir::tempPath(),
        QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation));
  });
  updater.maybeCheckAtStartup();
  openSettingsFrom(*window, action);

  if (parser.isSet("capture")) {
    if (!startupError.isEmpty()) {
      // A capture has no dialog to say this in.
      qCritical("%s", qPrintable(startupError));
      return 1;
    }
    const auto size = parser.value("capture-size").split('x');
    bool widthOK = false, heightOK = false;
    const int width = size.value(0).toInt(&widthOK);
    const int height = size.value(1).toInt(&heightOK);
    if (size.size() != 2 || !widthOK || !heightOK ||
        width < window->minimumWidth() || height < window->minimumHeight()) {
      qCritical().noquote() << Text::tr(
          "--capture-size must be WIDTHxHEIGHT and at least the window "
          "minimum size.");
      return 1;
    }
    window->resize(width, height);
    // Allow text layouts, follow-tail positioning and effect textures to settle
    // after the first frame. This delay is only used for diagnostic captures.
    auto connection = std::make_shared<QMetaObject::Connection>();
    *connection = QObject::connect(
        window, &QQuickWindow::frameSwapped, &app,
        [window, &app, path = parser.value("capture"), connection] {
          QObject::disconnect(*connection);
          QTimer::singleShot(
              neverd::harness::kCaptureSettleMs, &app, [window, &app, path] {
                const bool saved = window->grabWindow().save(path);
                if (!saved)
                  qCritical().noquote()
                      << Text::tr("Unable to save the native window capture.");
                app.exit(saved ? 0 : 1);
              });
        },
        Qt::QueuedConnection);
    window->update();
  }
  const int result = app.exec();
  placement.save();
  return result;
}
