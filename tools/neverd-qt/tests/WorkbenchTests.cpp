//===- WorkbenchTests.cpp - Workbench controller regressions --------------===//
//
//                         NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise the production session, window and views with a fixture worker.
//===----------------------------------------------------------------------===//

#include "../Config.h"
#include "AddressSpace.h"
#include "ChooserView.h"
#include "CodeTextTestAccess.h"
#include "CodeView.h"
#include "DeclareTypesDialog.h"
#include "DeepLink.h"
#include "DisassemblyView.h"
#include "Docking.h"
#include "DwarfPromptDialog.h"
#include "ExportDataDialog.h"
#include "ExtensionsView.h"
#include "FindInViewDialog.h"
#include "FunctionEditDialog.h"
#include "GraphView.h"
#include "HexView.h"
#include "Icons.h"
#include "InstanceServer.h"
#include "InteractionMetrics.h"
#include "InterpreterRecoveryDialog.h"
#include "JumpDialog.h"
#include "LinkDispatch.h"
#include "LinkOpener.h"
#include "ListingView.h"
#include "ListingViewTestAccess.h"
#include "LoadFileDialog.h"
#include "LocalTypesView.h"
#include "MainWindow.h"
#include "MapPromptDialog.h"
#include "NativeWindowStates.h"
#include "NavigationBand.h"
#include "ObjectInspectorView.h"
#include "OutputWindow.h"
#include "PaintCheck.h"
#include "PatchEditor.h"
#include "PathfinderView.h"
#include "PdbPromptDialog.h"
#include "ProjectDatabase.h"
#include "QuickStartDialog.h"
#include "RenamedPages.h"
#include "ResourceLimits.h"
#include "Session.h"
#include "SessionTestAccess.h"
#include "SetTypeDialog.h"
#include "SettingsKeys.h"
#include "StyledText.h"
#include "SymbolTablePromptDialog.h"
#include "Theme.h"
#include "TitleBar.h"
#include "TypeLibrariesView.h"
#include "TypePickerDialog.h"
#include "WindowFrame.h"
#include "WorkerCodes.h"
#include "mcp/GuiSessionBroker.h"
#include "mcp/McpConnectionManager.h"

#include <QAction>
#include <QApplication>
#include <QBackingStore>
#include <QCheckBox>
#include <QClipboard>
#include <QColor>
#include <QComboBox>
#include <QCompleter>
#include <QContextMenuEvent>
#include <QCryptographicHash>
#include <QCursor>
#include <QDateTime>
#include <QDebug>
#include <QDialogButtonBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QFontDialog>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QHeaderView>
#include <QHelpEvent>
#include <QImage>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QRegion>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QScreen>
#include <QScrollBar>
#include <QSemaphore>
#include <QSettings>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStatusBar>
#include <QSysInfo>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QToolTip>
#include <QTranslator>
#include <QTreeView>
#include <QTreeWidget>
#include <QUrl>
#include <QWindow>
#include <QtConcurrent/QtConcurrentRun>
#include <cmath>
#include <functional>
#include <kddockwidgets/LayoutSaver.h>
#include <kddockwidgets/qtwidgets/views/DockWidget.h>
#include <kddockwidgets/qtwidgets/views/TabBar.h>
#include <kddockwidgets/qtwidgets/views/TitleBar.h>
#include <limits>
#include <memory>

using namespace neverd::gui;

namespace neverd::gui {
/// Observe sampling and run one production measurement without exiting the
/// test process or spending ten seconds in the independent scroll phases.
struct InteractionMetricsTestAccess {
  static bool started(const InteractionMetrics &metrics) {
    return metrics.started_;
  }
  static int functionCount(const InteractionMetrics &metrics) {
    return metrics.functionCount_;
  }
  static qsizetype samples(const InteractionMetrics &metrics) {
    return metrics.samples_.size();
  }
  static void pseudocode(InteractionMetrics &metrics, CodeView *view,
                         Address address, std::function<void()> done) {
    metrics.started_ = true;
    metrics.samples_ = {address};
    metrics.measurePseudocode(view, "pseudocode", std::move(done));
  }
  static void openPseudocode(InteractionMetrics &metrics, Address address,
                             std::function<void()> done) {
    metrics.started_ = true;
    metrics.samples_ = {address};
    metrics.pseudocodeStep("pseudocode")(std::move(done));
  }
  static QJsonObject pseudocodeResult(const InteractionMetrics &metrics) {
    return metrics.phases_.value("pseudocode").toObject();
  }
};
} // namespace neverd::gui

namespace {
constexpr Address Base = 0xffff800012340000ULL;
constexpr int OpenTimeoutMs = 7000;
constexpr int NativeOpenTimeoutMs = 30000;
// The widest a view may insist on being: a dock's tab bar keeps the dock some
// 130 pixels wide whatever it shows.
constexpr int NarrowViewWidth = 160;

/// Long enough for the offer of a missing PDB to follow an open.
constexpr int OfferWaitMs = 500;

QuickStartDialog *visibleQuickStart() {
  for (auto *window : QApplication::topLevelWidgets())
    if (auto *dialog = qobject_cast<QuickStartDialog *>(window);
        dialog && dialog->isVisible())
      return dialog;
  return nullptr;
}

QString writeFixture(const QTemporaryDir &directory, const QString &name) {
  const auto path = directory.filePath(name);
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly) || file.write("fixture") != 7)
    return {};
  return path;
}

struct ListingPaintObserver : QObject {
  std::function<void()> Observe;
  bool eventFilter(QObject *, QEvent *event) override {
    if (event->type() == QEvent::Paint)
      Observe();
    return false;
  }
};

/// The production window over the fixture worker.
struct Workbench {
  Session session{QString::fromLocal8Bit(TEST_WORKER)};
  McpConnectionManager mcp;
  GuiSessionBroker broker;
  QTemporaryDir layout;
  std::unique_ptr<MainWindow> window;
  mutable QPointer<ChooserView> functionsView;

  /// Unless \p shown, the window stays as a startup without a file leaves
  /// it: hidden, its desktop not laid out yet.
  explicit Workbench(QString worker = QString::fromLocal8Bit(TEST_WORKER),
                     bool shown = true)
      : session(std::move(worker)) {
    window = std::make_unique<MainWindow>(session, mcp, broker);
    window->setLayoutPath(layout.filePath(QStringLiteral("layout.json")));
    window->resize(1400, 900);
    if (!shown)
      return;
    window->initializeLayout();
    window->show();
  }
  ChooserView *functions() const {
    if (!functionsView)
      if (auto *table =
              window->findChild<QTreeView *>(QStringLiteral("functionsList")))
        functionsView = qobject_cast<ChooserView *>(table->parentWidget());
    return functionsView;
  }
  QAction *action(ActionId id) const { return window->actions().action(id); }
  QString dockTitle(const QString &uniqueName) const {
    for (auto *dock :
         window->findChildren<KDDockWidgets::QtWidgets::DockWidget *>())
      if (dock->uniqueName() == uniqueName)
        return dock->title();
    return {};
  }
  KDDockWidgets::QtWidgets::DockWidget *dockFor(QWidget *view) const {
    // Floating panes have their own top-level QObject tree.
    for (auto *parent = view; parent; parent = parent->parentWidget())
      if (auto *dock =
              qobject_cast<KDDockWidgets::QtWidgets::DockWidget *>(parent))
        return dock;
    return nullptr;
  }
  CodeView *codeView(const QString &representation) const {
    for (auto *view : window->findChildren<CodeView *>())
      if (view->representation() == representation)
        return view;
    return nullptr;
  }
};

QDialog *visibleDialog(const QString &name = {}) {
  for (auto *widget : QApplication::topLevelWidgets())
    if (auto *dialog = qobject_cast<QDialog *>(widget);
        dialog && dialog->isVisible() &&
        (name.isEmpty() || dialog->objectName() == name))
      return dialog;
  return nullptr;
}

bool privateWayland() {
  return QGuiApplication::platformName().startsWith(QLatin1String("wayland")) &&
         qEnvironmentVariableIsSet("NEVERD_TEST_GNOME_POINTER");
}

// Only the disposable compositor runner grants this capability. Never ask the
// user's ordinary desktop to activate windows or create input devices.
bool privateShell(const QString &script) {
  QProcess process;
  process.start(QStringLiteral("gdbus"),
                {QStringLiteral("call"), QStringLiteral("--session"),
                 QStringLiteral("--dest"), QStringLiteral("org.gnome.Shell"),
                 QStringLiteral("--object-path"),
                 QStringLiteral("/org/gnome/Shell"), QStringLiteral("--method"),
                 QStringLiteral("org.gnome.Shell.Eval"), script});
  return process.waitForFinished(OpenTimeoutMs) && process.exitCode() == 0 &&
         process.readAllStandardOutput().startsWith("(true,");
}

bool activateTestWindow(QWidget *window) {
  // Qt can report a transient family as active before native keyboard focus
  // reaches this particular window. A dialog's pending activation can also
  // supersede a single request. Keep requesting within the ordinary test
  // deadline, and require both observations before sending keyboard input.
  QString nativeActivation;
  if (privateWayland()) {
    const auto title = QJsonDocument(QJsonArray{window->windowTitle()})
                           .toJson(QJsonDocument::Compact);
    nativeActivation =
        QStringLiteral(
            "Main.overview.hide(); const w = global.get_window_actors()"
            ".map(a => a.meta_window).find(w => w.get_pid() === %1 && "
            "w.get_title() === %2); if (w) Main.activateWindow(w);")
            .arg(QCoreApplication::applicationPid())
            .arg(QString::fromUtf8(title.mid(1, title.size() - 2)));
  }
  const bool active = QTest::qWaitFor([window, &nativeActivation] {
    if (window->isActiveWindow() &&
        QGuiApplication::focusWindow() == window->windowHandle())
      return true;
    if (!nativeActivation.isEmpty())
      privateShell(nativeActivation);
    else {
      window->raise();
      window->activateWindow();
    }
    return false;
  });
  if (!active)
    qWarning() << "Native focus did not reach" << window << "visible"
               << window->isVisible() << "exposed"
               << (window->windowHandle() &&
                   window->windowHandle()->isExposed())
               << "focus" << QGuiApplication::focusWindow() << "active"
               << QApplication::activeWindow() << "popup"
               << QApplication::activePopupWidget() << "modal"
               << QApplication::activeModalWidget();
  return active;
}

/// Bound a regression to exec() so a modal reference list fails rather than
/// hanging the native interaction tests.
QPointer<QDialog> openLocalReferences(Workbench &bench, CodeView *view) {
  QTimer guard;
  guard.setSingleShot(true);
  QObject::connect(&guard, &QTimer::timeout, &guard, [] {
    if (auto *dialog =
            qobject_cast<QDialog *>(QApplication::activeModalWidget()))
      dialog->reject();
  });
  guard.start(OpenTimeoutMs);
  bench.action(ActionId::JumpXrefsTo)->trigger();
  for (auto *dialog :
       view->findChildren<QDialog *>(QStringLiteral("localReferencesDialog")))
    if (dialog->isVisible())
      return dialog;
  return nullptr;
}

/// The representations a code view's menu offers, in order.
QStringList representationsOf(CodeView *view) {
  QStringList names;
  if (auto *selector = view->findChild<QComboBox *>())
    for (int i = 0; i < selector->count(); ++i)
      names << selector->itemData(i).toString();
  return names;
}

QByteArray readAll(const QString &path) {
  QFile file(path);
  return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

/// A file dialog the user cancels.
QString noFile(QWidget *) { return {}; }

QPushButton *buttonNamed(QWidget *window, const QString &text) {
  for (auto *button : window->findChildren<QPushButton *>())
    if (button->text() == text)
      return button;
  return nullptr;
}
/// Accepts every "Load a new file" dialog with its defaults while it lives,
/// as pressing Enter does.
/// Shows \p code's context menu at its cursor and hands it to \p use, which
/// may trigger one of its entries; the menu then closes.
void withCodeMenu(CodeText *code, const std::function<void(QMenu *)> &use) {
  const QPointer<QWidget> window = code->window();
  QTimer probe;
  QObject::connect(&probe, &QTimer::timeout, &probe, [&] {
    auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    if (!menu)
      return;
    probe.stop();
    use(menu);
    menu->close();
  });
  probe.start(5);
  emit code->contextMenuRequested(
      code->viewport()->mapToGlobal(QPoint(40, 40)));
  // A programmatically closed popup has no native click to reactivate its
  // owner on the offscreen platform. Continue in the same active workbench.
  if (window && window->isVisible() &&
      (!QApplication::activeWindow() ||
       QApplication::activeWindow() == window)) {
    window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(window));
  }
}

/// As withCodeMenu, for a right click on \p assembly's text or graph.
void withAssemblyMenu(DisassemblyView *assembly,
                      const std::function<void(QMenu *)> &use) {
  const QPointer<QWidget> window = assembly->window();
  QTimer probe;
  QObject::connect(&probe, &QTimer::timeout, &probe, [&] {
    auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    if (!menu)
      return;
    probe.stop();
    use(menu);
    menu->close();
  });
  probe.start(5);
  QWidget *surface = assembly->graphMode()
                         ? static_cast<QWidget *>(assembly->graph())
                         : assembly->listing()->viewport();
  const QPoint point(40, 40);
  QContextMenuEvent context(QContextMenuEvent::Mouse, point,
                            surface->mapToGlobal(point));
  QApplication::sendEvent(surface, &context);
  if (window && window->isVisible() &&
      (!QApplication::activeWindow() ||
       QApplication::activeWindow() == window)) {
    window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(window));
  }
}

// Drive the real naming dialog and, for replacement or deletion, its
// confirmation. Count the prompts so a missing confirmation fails the test.
int answerLayoutPrompts(
    QAction *action, const QString &name,
    QMessageBox::StandardButton reply = QMessageBox::Cancel) {
  int prompts = 0;
  QTimer timer;
  QObject::connect(&timer, &QTimer::timeout, [&] {
    auto *modal = QApplication::activeModalWidget();
    if (auto *input = qobject_cast<QInputDialog *>(modal)) {
      ++prompts;
      input->setTextValue(name);
      input->accept();
    } else if (auto *box = qobject_cast<QMessageBox *>(modal)) {
      ++prompts;
      if (auto *button = box->button(reply))
        button->click();
      else
        box->reject();
    }
  });
  timer.start(10);
  action->trigger();
  return prompts;
}

class LoadDialogAcceptor {
public:
  LoadDialogAcceptor() {
    QObject::connect(&timer_, &QTimer::timeout, [this] {
      if (auto *dialog = qobject_cast<LoadFileDialog *>(
              QApplication::activeModalWidget())) {
        ++accepted_;
        dialog->accept();
      }
    });
    timer_.start(10);
  }
  int accepted() const { return accepted_; }

private:
  QTimer timer_;
  int accepted_ = 0;
};

#ifndef Q_OS_WIN
/// A stand-in for this program, for MainWindow::setWorkbenchProgram, that
/// records the command line it receives.
class WorkbenchStandIn {
public:
  /// Write it before starting a worker, which could inherit it open for
  /// writing and keep it from running.
  explicit WorkbenchStandIn(const QTemporaryDir &directory)
      : record_(directory.filePath(QStringLiteral("arguments"))),
        program_(directory.filePath(QStringLiteral("workbench"))) {
    QFile script(program_);
    if (script.open(QIODevice::WriteOnly))
      script.write(QStringLiteral("#!/bin/sh\n"
                                  "printf '%s\\n' \"$@\" > \"%1.part\"\n"
                                  "mv \"%1.part\" \"%1\"\n")
                       .arg(record_)
                       .toUtf8());
    script.close();
    script.setPermissions(script.permissions() | QFile::ExeOwner);
  }
  QString program() const { return program_; }
  /// The next command line, none when none comes in \p timeoutMs.
  QStringList received(int timeoutMs = OpenTimeoutMs) const {
    if (!QTest::qWaitFor([this] { return QFile::exists(record_); }, timeoutMs))
      return {};
    QFile arguments(record_);
    if (!arguments.open(QIODevice::ReadOnly))
      return {};
    const QStringList lines = QString::fromUtf8(arguments.readAll())
                                  .split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    arguments.remove();
    return lines;
  }

private:
  QString record_, program_;
};
#endif

bool dropFile(QWidget *target, const QString &path) {
  QMimeData mime;
  mime.setUrls({QUrl::fromLocalFile(path)});
  QDragEnterEvent enter(QPoint(10, 10), Qt::CopyAction | Qt::MoveAction, &mime,
                        Qt::LeftButton, Qt::ShiftModifier);
  QApplication::sendEvent(target, &enter);
  if (!enter.isAccepted() || enter.dropAction() != Qt::CopyAction)
    return false;
  QDragMoveEvent move(QPoint(10, 10), Qt::CopyAction | Qt::MoveAction, &mime,
                      Qt::LeftButton, Qt::ShiftModifier);
  QApplication::sendEvent(target, &move);
  if (!move.isAccepted() || move.dropAction() != Qt::CopyAction)
    return false;
  QDropEvent drop(QPointF(10, 10), Qt::CopyAction | Qt::MoveAction, &mime,
                  Qt::LeftButton, Qt::ShiftModifier);
  QApplication::sendEvent(target, &drop);
  return drop.isAccepted() && drop.dropAction() == Qt::CopyAction;
}

void dragText(QWidget *viewport, const QPoint &begin, const QPoint &end) {
  QTest::mousePress(viewport, Qt::LeftButton, Qt::NoModifier, begin);
  QMouseEvent move(QEvent::MouseMove, end, viewport->mapToGlobal(end),
                   Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(viewport, &move);
  QTest::mouseRelease(viewport, Qt::LeftButton, Qt::NoModifier, end);
}

// Windows delivers clipboard notifications asynchronously. Pump them between
// synthetic user actions, including reads that request delayed rendering.
QString clipboardText() {
  const QString text = QApplication::clipboard()->text();
  if (QGuiApplication::platformName() == QLatin1String("windows"))
    QTest::qWait(20);
  return text;
}

void clearClipboard() {
  QApplication::clipboard()->clear();
  if (QGuiApplication::platformName() == QLatin1String("windows"))
    QTest::qWait(20);
}

void setClipboard(const QString &text) {
  QApplication::clipboard()->setText(text);
  if (QGuiApplication::platformName() == QLatin1String("windows"))
    QTest::qWait(20);
}
} // namespace

/// Whether \p code shows a text the worker gave and waits for none.  A view
/// that shows a function's new name ahead of the worker's answer is not
/// loading yet, and reads its pages again once the answer is there: what a
/// test does to the text meanwhile, it would do to a text about to be read
/// again.
bool settled(const CodeText *code) {
  return !code->loading() && !code->aheadOfTheWorker();
}

/// Waits for the commands that wait or run to be done.  A rename is read
/// ahead where none waits ahead of it (Session::rename), and a third of a
/// second after any edit one does, of the session's own: the project's
/// files, which the worker wrote behind the edit, are read again.  A test
/// that holds a rename to be read ahead makes it once that command, where it
/// has come, is done; nothing runs between this and the rename it stands
/// before.
bool noCommandWaits(Session &session) {
  return QTest::qWaitFor([&] { return !session.queries().hasCommands(); },
                         OpenTimeoutMs);
}

/// What the window keeps of \p widget: the pixels of its backing store, which
/// a paint of part of the widget leaves as they were elsewhere.  None where
/// the store keeps no image.
QImage windowPixels(QWidget *widget) {
  QBackingStore *store = widget->backingStore();
  QPaintDevice *device = store ? store->paintDevice() : nullptr;
  if (!device || device->devType() != QInternal::Image)
    return {};
  const QImage &kept = *static_cast<const QImage *>(device);
  const qreal scale = kept.devicePixelRatio();
  // The widget's sides round to the nearest pixel edge, as Qt rounds the
  // area a widget may paint.
  const QPointF corner =
      QPointF(widget->mapTo(widget->window(), QPoint(0, 0))) * scale;
  const QPointF beyond =
      corner + QPointF(widget->width(), widget->height()) * scale;
  const QRect area(QPoint(qRound(corner.x()), qRound(corner.y())),
                   QPoint(qRound(beyond.x()) - 1, qRound(beyond.y()) - 1));
  return kept.rect().contains(area) ? kept.copy(area) : QImage();
}

/// Whether the window keeps a picture of \p widget that can be looked at:
/// painted whole, it is the widget's own picture of itself where the screen's
/// scale is a whole number.
bool windowShows(QWidget *widget) {
  widget->update();
  for (int turn = 0; turn < 4; ++turn)
    QCoreApplication::processEvents();
  const QImage shown = windowPixels(widget);
  if (shown.isNull())
    return false;
  const qreal scale = widget->devicePixelRatioF();
  return scale != std::round(scale) || shown == widget->grab().toImage();
}

/// The parts of a widget its paint events covered.
class PaintedParts final : public QObject {
public:
  QRegion region;
  bool eventFilter(QObject *, QEvent *event) override {
    if (event->type() == QEvent::Paint)
      region += static_cast<QPaintEvent *>(event)->region();
    return false;
  }
  qint64 area() const {
    qint64 sum = 0;
    for (const QRect &part : region)
      sum += qint64(part.width()) * part.height();
    return sum;
  }
};

/// Changes to a view that paints again only the rows a change reaches.
/// After each, what the window keeps of the view must be what painting all
/// of the view gives, and a change said to reach few rows must paint few.
class RowsOfAView {
public:
  /// For a change that reaches every row, and for one that reaches the rows
  /// it happens to.
  static constexpr int Every = -1, Some = -2;

  /// \p asked says how many pixels the view has asked its viewport to
  /// paint, all told: a change is held to what the view asks for.  What the
  /// window paints is more where the dock that holds the view lays itself
  /// out again, as it does while the workbench settles after a file opened,
  /// and that is no doing of the view's.
  RowsOfAView(QWidget *viewport, int rowHeight, std::function<quint64()> asked)
      : viewport_(viewport), rowHeight_(rowHeight), asked_(std::move(asked)) {
    settle();
  }
  /// Whether the window keeps a picture of the view that can be looked at.
  bool pictures() const { return windowShows(viewport_); }
  static void settle() {
    for (int turn = 0; turn < 4; ++turn)
      QCoreApplication::processEvents();
  }
  /// \p rows: the most rows \p act may have painted, or Every, or Some.
  /// Returns how many rows' worth of the view it painted, rounded up.
  int change(const QString &what, int rows, const std::function<void()> &act) {
    settle();
    const quint64 before = asked_();
    act();
    settle();
    const qint64 area = qint64(asked_() - before);
    const qint64 whole = qint64(viewport_->width()) * viewport_->height();
    const QImage kept = windowPixels(viewport_);
    viewport_->update();
    settle();
    const QImage afresh = windowPixels(viewport_);
    if (kept.isNull() || kept != afresh) {
      wrong.append(what + QStringLiteral(": the window kept a row as it was "
                                         "painted before"));
      if (const auto captures =
              qEnvironmentVariable("NEVERD_GUI_TEST_CAPTURES");
          !captures.isEmpty()) {
        kept.save(captures + QStringLiteral("/rows-kept.png"));
        afresh.save(captures + QStringLiteral("/rows-afresh.png"));
      }
    }
    if (rows >= 0 && area > qint64(rows) * rowHeight_ * viewport_->width())
      wrong.append(
          what + QStringLiteral(": painted %1 of %2 pixels, more than %3 rows")
                     .arg(area)
                     .arg(whole)
                     .arg(rows));
    if (rows == Every && area < whole)
      wrong.append(
          what +
          QStringLiteral(": painted %1 of %2 pixels").arg(area).arg(whole));
    if (rows != Every && rows != Some && area >= whole)
      wrong.append(what + QStringLiteral(": painted every row"));
    const qint64 row = qint64(rowHeight_) * viewport_->width();
    return int((area + row - 1) / row);
  }
  /// What went wrong, one entry a change.
  QStringList wrong;

private:
  QWidget *viewport_;
  int rowHeight_;
  std::function<quint64()> asked_;
};

class WorkbenchTests : public QObject {
  Q_OBJECT
  QTemporaryDir settingsDirectory_;
  /// Whether the workbench started with fast pseudocode, as the setup found
  /// it before turning it off.
  bool startedFast_ = false;
  quint64 stalePaints_ = 0;

public:
  static void initMain() { WindowFrame::prepareNativeWindows(); }

private slots:
  void computedStringsScanPausesAndFiltersInReplica() {
    QTemporaryDir directory;
    const auto path =
        directory.filePath(QStringLiteral("computed-strings.bin"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("fixture"), 7);
    file.close();
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    AddressSpace space;
    ChooserView view(session, space, ChooserKind::ComputedStrings);
    session.open(path);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    auto *scan = view.findChild<QPushButton *>("computedStringsScan");
    QVERIFY(scan);
    scan->click();
    scan->click(); // Pause while the first function/replica is still pending.
    QTRY_COMPARE_WITH_TIMEOUT(view.model().total(), 1, OpenTimeoutMs);
    QTRY_VERIFY(!view.model().loading());
    QCOMPARE(scan->text(), QStringLiteral("Continue"));
    QCOMPARE(view.model().rowObject(0).value("text").toString(),
             QStringLiteral("MiX<牌>&"));
    view.model().setFilter("MIX");
    QTRY_VERIFY(!view.model().loading());
    QCOMPARE(view.model().total(), 1);
    // Main-worker reads stay available while the catalogue lives in a replica.
    bool ownerAnswered = false;
    session.read("functions", {{"limit", 1}}, &view,
                 [&](const QJsonObject &page) {
                   ownerAnswered = page.value("total").toInt() > 0;
                 });
    QTRY_VERIFY(ownerAnswered);
    scan->click();
    QTRY_VERIFY_WITH_TIMEOUT(!scan->isEnabled(), NativeOpenTimeoutMs);
    // A finished scan has nothing to continue; the faint button names it.
    QCOMPARE(scan->text(), QStringLiteral("Scan all functions"));
    view.model().setFilter({});
    QTRY_COMPARE(view.model().total(), 4);
    QTRY_VERIFY(!view.model().loading());
    // Conditions… waits for a row of the worker's catalogue, then opens it.
    auto *details = view.findChild<QPushButton *>("computedStringsDetails");
    QVERIFY(details);
    QVERIFY(!details->isEnabled());
    view.table()->setCurrentIndex(view.model().index(0, 0));
    QVERIFY(details->isEnabled());
    details->click();
    auto *conditions = view.findChild<QDialog *>("computedStringDetails");
    QVERIFY(conditions);
    conditions->close();
    session.cancelReads();
    QCOMPARE(scan->isEnabled(), true);
    QCOMPARE(scan->text(), QStringLiteral("Scan all functions"));
    QCOMPARE(view.model().total(), 0);
  }

  void listingAddressesReadLeftToRightInARightToLeftInterface() {
    // Code reads from left to right in every interface language. A
    // right-to-left painter moved the leading dot of ".text:00401000" to its
    // end, so the listing must paint the same in either direction.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "listing-rtl.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    auto *listing = assembly->listing();
    QTRY_VERIFY(ListingViewTestAccess::settled(*listing));
    const QImage leftToRight = listing->viewport()->grab().toImage();
    QGuiApplication::setLayoutDirection(Qt::RightToLeft);
    const auto restore = qScopeGuard(
        [] { QGuiApplication::setLayoutDirection(Qt::LeftToRight); });
    QTRY_VERIFY(ListingViewTestAccess::settled(*listing));
    QCOMPARE(listing->viewport()->grab().toImage(), leftToRight);
  }

  void theWindowsMenuListsWindowsInTheOrderTheyWereMade() {
    // A QHash visits its entries in an order that differs from one run to the
    // next, which put this menu's windows, and the Alt+digit each is given by
    // its place, in a new order at every launch. The windows the workbench
    // makes first come first, and a window opened later joins at the end.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("windows-menu.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.session.indexReady() && !bench.session.busy(), OpenTimeoutMs);
    auto *menu =
        bench.window->findChild<QMenu *>(QStringLiteral("menuWindows"));
    QVERIFY(menu);
    const auto openedWindows = [&] {
      emit menu->aboutToShow();
      QList<QAction *> windows;
      for (auto *action : menu->actions())
        if (action->property("window").toBool())
          windows.append(action);
      return windows;
    };
    const auto chooserTitle = [&](ChooserKind kind) {
      for (auto *view : bench.window->findChildren<ChooserView *>())
        if (view->model().kind() == kind)
          return view->model().title();
      return QString();
    };
    QStringList expected;
    for (const char *name : {"disassembly-a", "functions", "hex-1", "output"}) {
      expected.append(bench.dockTitle(QString::fromLatin1(name)));
      QVERIFY2(!expected.last().isEmpty(), name);
    }
    for (const auto &[id, kind] :
         {std::pair{ActionId::ViewStrings, ChooserKind::Strings},
          std::pair{ActionId::ViewSegments, ChooserKind::Segments},
          std::pair{ActionId::ViewNames, ChooserKind::Names}}) {
      bench.action(id)->trigger();
      QTRY_VERIFY(!chooserTitle(kind).isEmpty());
      expected.append(chooserTitle(kind));
    }
    // Other windows, such as the default Imports and Exports, may stand
    // between these; their order is not the point.
    const auto known = [&] {
      QStringList titles;
      const auto windows = openedWindows();
      for (auto *action : windows)
        if (expected.contains(action->text()))
          titles.append(action->text());
      return titles;
    };
    QCOMPARE(known(), expected);
    // Each window's digit follows its place in the menu, and the first nine
    // have one.
    const auto windows = openedWindows();
    QVERIFY(windows.size() >= expected.size());
    for (int place = 0; place < windows.size(); ++place)
      QCOMPARE(windows.at(place)->shortcut().toString(),
               place < 9 ? QStringLiteral("Alt+%1").arg(place + 1) : QString());
    // The same menu comes out of every opening.
    QCOMPARE(known(), expected);
  }

  void floatingDocksReturnToWorkbench_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("dark") << true;
    QTest::newRow("light") << false;
  }

  void floatingDocksReturnToWorkbench() {
    QFETCH(bool, dark);
    auto &theme = Theme::instance();
    const auto mode = theme.mode();
    const auto restore = qScopeGuard([&] { theme.setMode(mode); });
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    theme.apply();
    Workbench bench;
    auto *assembly = bench.window->disassembly();
    auto *dock = bench.dockFor(assembly);
    QVERIFY(dock);
    for (int method = 0; method < 3; ++method) {
      dock->setFloating(true);
      QTRY_VERIFY(dock->isFloating());
      auto *floating = dock->QWidget::window();
      QVERIFY(floating != bench.window.get());
      floating->activateWindow();
      QVERIFY(QTest::qWaitForWindowActive(floating));
      KDDockWidgets::QtWidgets::TitleBar *bar = nullptr;
      for (auto *candidate :
           floating->findChildren<KDDockWidgets::QtWidgets::TitleBar *>())
        if (candidate->isVisible())
          bar = candidate;
      QVERIFY(bar);
      const QString captures = qEnvironmentVariable("NEVERD_SHORTCUT_CAPTURES");
      if (!captures.isEmpty()) {
        QDir().mkpath(captures);
        QVERIFY(floating->grab().save(
            captures + (dark ? "/floating-dark.png" : "/floating-light.png")));
      }
      auto *lock = floating->findChild<QAbstractButton *>(
          QStringLiteral("floatingLockButton"));
      QVERIFY(lock && lock->isChecked());
      if (method == 0) {
        // Direct Dock actions below deliberately leave the default lock on.
        QTest::mouseClick(lock, Qt::LeftButton);
        QVERIFY(!lock->isChecked());
        QTest::mouseDClick(bar, Qt::LeftButton, Qt::NoModifier,
                           bar->rect().center());
      } else if (method == 1) {
        QAbstractButton *button = nullptr;
        for (auto *candidate : bar->findChildren<QAbstractButton *>())
          if (candidate->isVisible() &&
              candidate->toolTip() == QStringLiteral("Dock window"))
            button = candidate;
        QVERIFY(button);
        QTest::mouseClick(button, Qt::LeftButton);
      } else {
        auto *tabs = floating->findChild<KDDockWidgets::QtWidgets::TabBar *>();
        QVERIFY(tabs);
        bool offered = false;
        QTimer select;
        connect(&select, &QTimer::timeout, this, [&] {
          auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
          if (!menu)
            return;
          select.stop();
          for (auto *action : menu->actions())
            if (action->objectName() == QStringLiteral("dockBack")) {
              offered = true;
              QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier,
                                menu->actionGeometry(action).center());
              return;
            }
          menu->close();
        });
        select.start(10);
        const QPoint point = tabs->tabRect(tabs->currentIndex()).center();
        QContextMenuEvent context(QContextMenuEvent::Mouse, point,
                                  tabs->mapToGlobal(point));
        QApplication::sendEvent(tabs, &context);
        QVERIFY(offered);
      }
      QTRY_VERIFY(!dock->isFloating());
      QCOMPARE(assembly->window(), bench.window.get());
      QVERIFY(assembly->isVisible());
    }
  }

  void closingWorkbenchClosesDetachedWindows_data() {
    QTest::addColumn<bool>("dirty");
    QTest::newRow("clean") << false;
    QTest::newRow("cancel-then-discard") << true;
  }

  void codeOpensBesideFloatingDisassembly_data() {
    QTest::addColumn<int>("command");
    QTest::addColumn<bool>("alreadyOpen");
    for (const auto [name, command] :
         {std::pair{"source", ActionId::ViewPseudocode},
          {"ir", ActionId::ViewMedIR}})
      for (bool open : {false, true})
        QTest::newRow(
            qPrintable(QString::fromLatin1(name) + (open ? "-open" : "-new")))
            << int(command) << open;
  }

  void anEditRefreshesTheListingOnce() {
    // An edit moves the revision and, with the same reply, the listing's
    // generation: the rows read once for both.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "floating-code.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    auto *listing = assembly->listing();
    QTRY_VERIFY(ListingViewTestAccess::settled(*listing));
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    QObject reader;
    const auto deltas = [&] {
      QJsonObject payload;
      bench.session.read(QStringLiteral("metadata"), {}, &reader,
                         [&](const QJsonObject &answer) { payload = answer; });
      (void)QTest::qWaitFor([&] { return !payload.isEmpty(); }, OpenTimeoutMs);
      return payload.value("listing_page_deltas").toInteger(-1);
    };
    for (const auto &name :
         {QStringLiteral("listed_once"), QStringLiteral("listed_once_again")}) {
      const auto requests = ListingViewTestAccess::requests(*listing);
      const auto generation = bench.session.generation();
      const auto revision = bench.session.revision();
      const auto changes = deltas();
      bench.session.rename(Base + 0x140, name);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.revision() != revision &&
                                   bench.session.generation() != generation &&
                                   ListingViewTestAccess::settled(*listing) &&
                                   !bench.session.queries().hasPending(),
                               OpenTimeoutMs);
      QCOMPARE(ListingViewTestAccess::requests(*listing), requests + 1);
      bool shown = false;
      for (int row = 0; row < ListingViewTestAccess::rows(*listing); ++row)
        shown =
            shown || ListingViewTestAccess::text(*listing, row).contains(name);
      QVERIFY(shown);
      // The refresh after the first named the page it kept, and read only the
      // rows the name changed of it.
      if (name == QStringLiteral("listed_once_again"))
        QCOMPARE(deltas(), changes + 1);
    }
  }

  void anEditBringsTheLinesTheListingShows() {
    // An edit carries the read of the lines the listing shows, and its reply
    // answers it.  The listing takes those lines as the edit's revision is
    // said, ahead of the lines around them, which it reads behind the edit:
    // the row that changed reads its new name while that read is on its way.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "floating-code.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    auto *listing = assembly->listing();
    using Access = ListingViewTestAccess;
    const auto quiet = [&] {
      return Access::settled(*listing) && !bench.session.queries().hasPending();
    };
    // The worker leaves the lines to the listing while the index behind
    // them is being built.
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.indexReady() && quiet(),
                             OpenTimeoutMs);
    QObject reader;
    const auto counted = [&](const char *what) {
      QJsonObject payload;
      bench.session.read(QStringLiteral("metadata"), {}, &reader,
                         [&](const QJsonObject &answer) { payload = answer; });
      (void)QTest::qWaitFor([&] { return !payload.isEmpty(); }, OpenTimeoutMs);
      return payload.value(QLatin1String(what)).toInteger(-1);
    };
    const auto shows = [&](const QString &name) {
      const int first = Access::top(*listing);
      const int rows =
          listing->viewport()->height() / Access::lineHeight(*listing);
      for (int row = first; row < Access::rows(*listing) && row <= first + rows;
           ++row)
        if (Access::text(*listing, row).contains(name))
          return true;
      return false;
    };
    for (const auto &name :
         {QStringLiteral("shown_at_once"), QStringLiteral("shown_again")}) {
      const auto taken = Access::visiblePagesTaken(*listing);
      const auto requests = Access::requests(*listing);
      const auto followed = counted("following_reads");
      QVERIFY(!shows(name));
      // As the revision is said: the name in view, the lines around it asked
      // for and not there yet.
      std::optional<bool> shown, settledThen;
      const auto said =
          connect(&bench.session, &Session::revisionChanged, &reader, [&] {
            if (shown)
              return;
            shown = shows(name);
            settledThen = Access::settled(*listing);
          });
      bench.session.rename(Base + 0x140, name);
      QTRY_VERIFY_WITH_TIMEOUT(shown.has_value() && quiet(), OpenTimeoutMs);
      disconnect(said);
      QCOMPARE(shown, std::optional<bool>(true));
      QCOMPARE(settledThen, std::optional<bool>(false));
      QCOMPARE(Access::visiblePagesTaken(*listing), taken + 1);
      // One refresh, as before, and the lines in view answered with the edit.
      QCOMPARE(Access::requests(*listing), requests + 1);
      QCOMPARE(counted("following_reads"), followed + 1);
      QVERIFY(shows(name));
      QCOMPARE(Access::linesReadOtherwise(*listing), quint64(0));
    }
    // The edit's reply waits for the lines it carries.  A rename of a
    // function the lines show carries them whichever view the user works in,
    // as above: pseudocode that links it reads the name before the reply.
    // Another edit carries them where the listing is the view worked in,
    // and where it is not, the listing reads them itself behind the reply,
    // ahead of the lines around them all the same.  The view worked in is
    // the last analysis view to take the keyboard, and a dialog a command
    // asks with leaves it so: the edit leaves as the dialog closes, when the
    // listing may have no focus yet.
    QVERIFY(activateTestWindow(bench.window.get()));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *source = bench.codeView(QStringLiteral("source"));
    QVERIFY(source);
    QTRY_VERIFY_WITH_TIMEOUT(settled(source->text()) &&
                                 source->text()->lineCount() > 2 && quiet(),
                             OpenTimeoutMs);
    enum Way { InThePseudocode, InTheListing, ThroughTheListingsDialog };
    for (const Way way :
         {InThePseudocode, InTheListing, ThroughTheListingsDialog}) {
      const bool here = way != InThePseudocode;
      QWidget *working = here ? static_cast<QWidget *>(listing)
                              : static_cast<QWidget *>(source->text());
      working->setFocus();
      QTRY_VERIFY(working->hasFocus());
      QCOMPARE(listing->workedIn(), here);
      const auto note =
          way == InThePseudocode ? QStringLiteral("said elsewhere")
          : way == InTheListing  ? QStringLiteral("said in the listing")
                                 : QStringLiteral("said through a dialog");
      const auto taken = Access::visiblePagesTaken(*listing);
      const auto requests = Access::requests(*listing);
      const auto followed = counted("following_reads");
      std::optional<bool> shown;
      const auto said =
          connect(&bench.session, &Session::revisionChanged, &reader, [&] {
            if (!shown)
              shown = shows(note);
          });
      if (way == ThroughTheListingsDialog) {
        // `;` asks what the address is commented with, then the user; the
        // comment leaves as the dialog is accepted.  Whether the listing
        // has the focus back by then is the window system's to say, and
        // differs from one time to the next: the edit asks which view is
        // worked in, not which has the focus.
        bool accepted = false;
        QTimer filler;
        connect(&filler, &QTimer::timeout, &filler, [&] {
          if (auto *dialog = qobject_cast<QInputDialog *>(
                  QApplication::activeModalWidget())) {
            filler.stop();
            dialog->setTextValue(note);
            accepted = true;
            dialog->accept();
          }
        });
        filler.start(10);
        QTest::keyClick(listing->window()->windowHandle(), Qt::Key_Semicolon);
        QTRY_VERIFY_WITH_TIMEOUT(accepted, OpenTimeoutMs);
        QVERIFY(listing->workedIn());
      } else {
        bench.session.setComment(Base + 0x140, note);
      }
      QTRY_VERIFY_WITH_TIMEOUT(shows(note) && quiet(), OpenTimeoutMs);
      disconnect(said);
      QCOMPARE(counted("following_reads"), followed + (here ? 1 : 0));
      // Carried, the lines are there as the revision is said; read by the
      // listing itself, they come a round trip later, and still ahead.
      QCOMPARE(shown, std::optional<bool>(here));
      QCOMPARE(Access::visiblePagesTaken(*listing), taken + 1);
      QCOMPARE(Access::requests(*listing), requests + 1);
      QCOMPARE(Access::linesReadOtherwise(*listing), quint64(0));
    }
  }

  void theViewWorkedInShowsAnEditBeforeTheOther() {
    // What an edit's reply carried, the views take as the revision is said,
    // in two turns (Session::shownRevisionAsked, shownRevisionTaken).  The
    // listing takes its lines in the first where it is the view worked in,
    // and in the second where it is not: behind a pseudocode view that has
    // the change still to show its reader.
    QObject reader;
    {
      QTemporaryDir directory;
      Workbench bench;
      LoadDialogAcceptor loads;
      bench.window->openFile(writeFixture(directory, "floating-code.bin"));
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      auto *assembly = bench.window->disassembly();
      assembly->navigate(Base + 0x140);
      QTRY_COMPARE(assembly->currentFunction(),
                   std::optional<Address>(Base + 0x140));
      auto *listing = assembly->listing();
      using Access = ListingViewTestAccess;
      bench.action(ActionId::ViewPseudocode)->trigger();
      QTRY_VERIFY_WITH_TIMEOUT(bench.codeView(QStringLiteral("source")),
                               OpenTimeoutMs);
      auto *code = bench.codeView(QStringLiteral("source"))->text();
      const auto quiet = [&] {
        return Access::settled(*listing) && settled(code) &&
               !bench.session.queries().hasPending();
      };
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.indexReady() &&
                                   code->lineCount() > 2 && quiet(),
                               OpenTimeoutMs);
      QVERIFY(activateTestWindow(bench.window.get()));
      // These hear each turn after the views have: they were told of it
      // later.
      quint64 atFirst = 0, atSecond = 0, atRevision = 0;
      connect(&bench.session, &Session::shownRevisionAsked, &reader,
              [&] { atFirst = Access::visiblePagesTaken(*listing); });
      connect(&bench.session, &Session::shownRevisionTaken, &reader,
              [&] { atSecond = Access::visiblePagesTaken(*listing); });
      connect(&bench.session, &Session::revisionChanged, &reader,
              [&] { atRevision = Access::visiblePagesTaken(*listing); });
      for (const bool inTheListing : {false, true}) {
        QWidget *working = inTheListing ? static_cast<QWidget *>(listing)
                                        : static_cast<QWidget *>(code);
        working->setFocus();
        QTRY_VERIFY(working->hasFocus());
        QCOMPARE(listing->workedIn(), inTheListing);
        const auto taken = Access::visiblePagesTaken(*listing);
        const auto revision = bench.session.revision();
        // A rename of the function the listing shows carries its lines
        // whichever view is worked in.
        bench.session.rename(
            Base + 0x140, inTheListing ? QStringLiteral("named_in_the_listing")
                                       : QStringLiteral("named_elsewhere"));
        QTRY_VERIFY_WITH_TIMEOUT(
            bench.session.revision() != revision && quiet(), OpenTimeoutMs);
        QCOMPARE(atFirst, taken + (inTheListing ? 1 : 0));
        QCOMPARE(atSecond, taken + 1);
        QCOMPARE(atRevision, taken + 1);
        QCOMPARE(Access::linesReadOtherwise(*listing), quint64(0));
      }
      disconnect(&bench.session, nullptr, &reader, nullptr);
    }
    // A pseudocode view that has the change still to show takes its page in
    // the first turn: a note, which no view reads ahead, on a function whose
    // pages an earlier session rendered, so that the worker answers the page
    // with the edit.
    QTemporaryDir directory;
    const auto path = writeFixture(
        directory,
        QStringLiteral("summaries-ready-render-store-source-cache.bin"));
    {
      Session session(QString::fromLocal8Bit(TEST_WORKER));
      session.open(path);
      QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
      session.prepareFunctionRead(Base);
      QTRY_COMPARE_WITH_TIMEOUT(session.analysisRenderAheadState(),
                                QStringLiteral("done"), NativeOpenTimeoutMs);
    }
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 32);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 32));
    bench.action(ActionId::ViewPseudocode)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(bench.codeView(QStringLiteral("source")),
                             OpenTimeoutMs);
    auto *code = bench.codeView(QStringLiteral("source"))->text();
    auto *listing = assembly->listing();
    QTRY_VERIFY_WITH_TIMEOUT(settled(code) && code->lineCount() > 2 &&
                                 ListingViewTestAccess::settled(*listing) &&
                                 !bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    QVERIFY(activateTestWindow(bench.window.get()));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    const auto note = QStringLiteral("shown in the first turn");
    std::optional<bool> shownAtFirst;
    connect(&bench.session, &Session::shownRevisionAsked, &reader, [&] {
      if (!shownAtFirst)
        shownAtFirst = code->allText().contains(note);
    });
    bench.session.setComment(Base + 32, note);
    QTRY_VERIFY_WITH_TIMEOUT(shownAtFirst.has_value() && settled(code) &&
                                 ListingViewTestAccess::settled(*listing) &&
                                 !bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    QCOMPARE(shownAtFirst, std::optional<bool>(true));
  }

  void editsInABurstLeaveTheListingAsTheLastSays() {
    // Two renames of the function the listing shows, the second accepted
    // while the first is with the worker.  The lines the first's reply
    // carried answer a read that has an edit waiting ahead of it, and wait
    // with it; the second's reply brings the lines the listing takes.  The
    // listing ends with the last name, has read no line it took ahead
    // otherwise, and no paint of it kept a row of the name before
    // (PaintCheck, cleanup).
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "floating-code.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    auto *listing = assembly->listing();
    using Access = ListingViewTestAccess;
    const auto quiet = [&] {
      return Access::settled(*listing) && !bench.session.queries().hasPending();
    };
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.indexReady() && quiet(),
                             OpenTimeoutMs);
    const auto shows = [&](const QString &name) {
      const int first = Access::top(*listing);
      const int rows =
          listing->viewport()->height() / Access::lineHeight(*listing);
      for (int row = first; row < Access::rows(*listing) && row <= first + rows;
           ++row)
        if (Access::text(*listing, row).contains(name))
          return true;
      return false;
    };
    for (int burst = 0; burst < 4; ++burst) {
      const auto first = QStringLiteral("burst_%1_first").arg(burst);
      const auto last = QStringLiteral("burst_%1_last").arg(burst);
      const auto taken = Access::visiblePagesTaken(*listing);
      const auto revision = bench.session.revision();
      bench.session.rename(Base + 0x140, first);
      bench.session.rename(Base + 0x140, last);
      QTRY_VERIFY_WITH_TIMEOUT(shows(last) && quiet(), OpenTimeoutMs);
      QVERIFY(bench.session.revision() != revision);
      QVERIFY(!shows(first));
      QVERIFY(Access::visiblePagesTaken(*listing) > taken);
      QCOMPARE(Access::linesReadOtherwise(*listing), quint64(0));
    }
  }

  void theLinesInViewAreReadAheadWhereTheyStandForTheLinesHeld() {
    // The lines in view come ahead of a refresh, as an edit left them.  They
    // take the place of the lines held where each stands at the place of the
    // line it replaces; where they do not (a line added or taken in view,
    // the view scrolled since, fewer lines than asked for), they are left
    // to the refresh, as they are once the refresh has landed.  The refresh
    // then reads the lines taken as they read: none otherwise.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("fixture.bin")));
    auto *listing = bench.window->disassembly()->listing();
    using Access = ListingViewTestAccess;
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.session.loaded() && bench.session.indexReady() &&
            !bench.session.busy() && Access::settled(*listing),
        OpenTimeoutMs);
    const int Lines = 300;
    // The listing's lines, the one at \p named reading \p name.
    const auto rowAt = [](int at, const QString &name = {}) {
      return QJsonObject{
          {"item", hexAddress(0x1000 + 4 * Address(at))},
          {"sub", 0},
          {"kind", "insn"},
          {"prefix", QStringLiteral(".text:%1")
                         .arg(0x1000 + 4 * at, 8, 16, QLatin1Char('0'))},
          {"text", name.isEmpty() ? QStringLiteral("mov     eax, %1").arg(at)
                                  : QStringLiteral("call    ") + name},
          // One span in a list of spans.  Braces around a lone list are a
          // copy of it to one compiler and a list that holds it to another;
          // a value is neither's to copy.
          {"spans", QJsonArray{QJsonValue(QJsonArray{0, 3, 2})}}};
    };
    const auto page = [&](int named = -1, const QString &name = {}) {
      QJsonArray rows;
      for (int at = 0; at < Lines; ++at)
        rows.append(rowAt(at, at == named ? name : QString()));
      return rows;
    };
    // The lines from \p from on, \p count of them.
    const auto window = [&](int from, int count, int named = -1,
                            const QString &name = {}) {
      QJsonArray rows;
      for (int at = from; at < from + count && at < Lines; ++at)
        rows.append(rowAt(at, at == named ? name : QString()));
      return rows;
    };
    Access::acceptRows(*listing, page(), Access::Page::Replace);
    RowsOfAView::settle();
    const auto read = Access::visibleRead(*listing);
    QVERIFY(read);
    // The lines in view, from the first of them on, and no more.
    QCOMPARE(read->value("address").toString(), hexAddress(0x1000));
    QCOMPARE(read->value("before").toInt(), 0);
    const int asked = read->value("after").toInt();
    QVERIFY(asked > 20 && asked < 200);
    QVERIFY(!read->contains("recover_address"));
    const auto taken = [&] { return Access::visiblePagesTaken(*listing); };
    auto was = taken();
    // The lines in view with one renamed: the row reads it, and is painted,
    // while the listing's rows are not current, and the refresh reads it the
    // same.
    Access::refreshAsked(*listing);
    {
      // Painted within the call, and no more asked for than the row: what
      // else a window paints then is not the listing's doing.
      const auto told = Access::pixelsAsked(*listing);
      PaintedParts atOnce;
      listing->viewport()->installEventFilter(&atOnce);
      Access::acceptVisible(*listing, window(0, asked, 9, "ahead"), asked);
      listing->viewport()->removeEventFilter(&atOnce);
      const qint64 row =
          qint64(Access::lineHeight(*listing)) * listing->viewport()->width();
      const qint64 toldNow = qint64(Access::pixelsAsked(*listing) - told);
      QVERIFY(atOnce.area() > 0);
      QVERIFY(toldNow > 0 && toldNow <= row);
    }
    QCOMPARE(taken(), ++was);
    QCOMPARE(Access::text(*listing, 9), QStringLiteral("call    ahead"));
    QVERIFY(!Access::settled(*listing));
    Access::acceptRowsAtCursor(*listing, page(9, "ahead"));
    QVERIFY(Access::settled(*listing));
    QCOMPARE(Access::linesReadOtherwise(*listing), quint64(0));
    // A refresh that reads a line taken ahead otherwise is counted: the
    // oracle of what the two reads show (none, of one worker's two answers).
    Access::refreshAsked(*listing);
    Access::acceptVisible(*listing, window(0, asked, 9, "early"), asked);
    QCOMPARE(taken(), ++was);
    Access::acceptRowsAtCursor(*listing, page(9, "late"));
    QCOMPARE(Access::linesReadOtherwise(*listing), quint64(1));
    QCOMPARE(Access::text(*listing, 9), QStringLiteral("call    late"));
    // Lines read ahead of a refresh that another has taken the place of
    // since are that older state's.
    Access::refreshAsked(*listing);
    Access::refreshAsked(*listing);
    Access::acceptVisible(*listing, window(0, asked, 9, "older"), asked, false,
                          0, 1);
    QCOMPARE(taken(), was);
    Access::acceptRowsAtCursor(*listing, page(9, "late"));
    // Once the refresh has landed, the lines that went ahead of it are late.
    Access::refreshAsked(*listing);
    Access::acceptRowsAtCursor(*listing, page(9, "landed"));
    Access::acceptVisible(*listing, window(0, asked, 9, "stale"), asked);
    QCOMPARE(taken(), was);
    QCOMPARE(Access::text(*listing, 9), QStringLiteral("call    landed"));
    // A line more in view, as an edit that adds one leaves them: the rows
    // do not stand for the lines held, and none is taken.
    Access::refreshAsked(*listing);
    {
      auto rows = window(0, asked - 1, 9, "moved");
      auto added = rowAt(4);
      added["sub"] = 1;
      added["text"] = QStringLiteral("; a line more");
      rows.insert(5, added);
      Access::acceptVisible(*listing, rows, asked);
    }
    QCOMPARE(taken(), was);
    QCOMPARE(Access::text(*listing, 9), QStringLiteral("call    landed"));
    // Fewer lines than were asked for, where the listing holds more.
    Access::acceptVisible(*listing, window(0, asked - 3, 9, "short"), asked);
    QCOMPARE(taken(), was);
    // Lines that begin above the first in view.
    Access::acceptVisible(*listing, window(0, asked, 9, "above"), asked, false,
                          1);
    QCOMPARE(taken(), was);
    // The view scrolled since it asked: the rows are another place's.
    Access::scroll(*listing, 2);
    Access::acceptVisible(*listing, window(0, asked, 9, "scrolled"), asked);
    QCOMPARE(taken(), was);
    QCOMPARE(Access::text(*listing, 9), QStringLiteral("call    landed"));
    // As the view stands now, they are taken.
    Access::acceptVisible(*listing, window(2, asked, 9, "there"), asked);
    QCOMPARE(taken(), ++was);
    QCOMPARE(Access::text(*listing, 9), QStringLiteral("call    there"));
    Access::acceptRowsAtCursor(*listing, page(9, "there"));
    QCOMPARE(Access::linesReadOtherwise(*listing), quint64(1));
    // At the listing's end fewer lines come than were asked for, and stand.
    Access::scroll(*listing, Lines);
    RowsOfAView::settle();
    const int top = Access::top(*listing);
    QVERIFY(Lines - top < asked + 1);
    Access::refreshAsked(*listing);
    Access::acceptVisible(*listing, window(top, asked, Lines - 2, "last"),
                          asked, true);
    QCOMPARE(taken(), ++was);
    QCOMPARE(Access::text(*listing, Lines - 2), QStringLiteral("call    last"));
    // Not so where the listing goes on beyond them.
    Access::acceptVisible(*listing, window(top, asked, Lines - 2, "on"), asked,
                          false);
    QCOMPARE(taken(), was);
    Access::acceptRowsAtCursor(*listing, page(Lines - 2, "last"));
    QCOMPARE(Access::linesReadOtherwise(*listing), quint64(1));
  }

  void codeOpensBesideFloatingDisassembly() {
    QFETCH(int, command);
    QFETCH(bool, alreadyOpen);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "floating-code.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    QTRY_VERIFY(ListingViewTestAccess::settled(*assembly->listing()));
    auto *action = bench.action(ActionId(command));
    if (alreadyOpen)
      action->trigger();
    auto *assemblyDock = bench.dockFor(assembly);
    QVERIFY(assemblyDock);
    assemblyDock->setFloating(true);
    auto *floating = assembly->window();
    floating->resize(1100, 700);
    QVERIFY(activateTestWindow(floating));
    assembly->focusContent();
    action->trigger();
    QTRY_VERIFY(floating->findChild<CodeView *>());
    auto *code = floating->findChild<CodeView *>();
    QTRY_VERIFY(code->isVisible());
    QCOMPARE(code->window(), assembly->window());
    QVERIFY(code->mapTo(floating, QPoint()).x() >=
            assembly->mapTo(floating, QPoint()).x() + assembly->width());
    QTRY_COMPARE(code->text()->function(), assembly->currentFunction());
    KDDockWidgets::QtWidgets::DockWidget *codeDock = nullptr;
    for (auto *dock :
         floating->findChildren<KDDockWidgets::QtWidgets::DockWidget *>())
      if (dock->widget() == code)
        codeDock = dock;
    QVERIFY(codeDock);
    codeDock->forceClose();
    QVERIFY(!code->isVisible());
    assembly->focusContent();
    action->trigger();
    QTRY_VERIFY(code->isVisible());
    QCOMPARE(code->window(), floating);
  }

  void focusModeGroupsViewsAndRestoresLayout_data() {
    QTest::addColumn<bool>("floating");
    QTest::addColumn<bool>("dark");
    QTest::addColumn<bool>("inFunction");
    for (bool floating : {false, true})
      for (bool dark : {false, true})
        QTest::newRow(qPrintable(QString(floating ? "floating" : "docked") +
                                 (dark ? "-dark" : "-light")))
            << floating << dark << true;
    QTest::newRow("data-address") << false << false << false;
  }

  void focusModeGroupsViewsAndRestoresLayout() {
    QFETCH(bool, floating);
    QFETCH(bool, dark);
    QFETCH(bool, inFunction);
    auto &theme = Theme::instance();
    const auto previous = theme.mode();
    const auto restoreTheme = qScopeGuard([&] { theme.setMode(previous); });
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    theme.apply();
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "focus-mode.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    const Address address = Base + (inFunction ? 0x140 : 0x3000);
    assembly->navigate(address);
    QTRY_COMPARE(assembly->currentItem(), std::optional<Address>(address));
    QTRY_COMPARE(assembly->currentFunction(),
                 inFunction ? std::optional<Address>(address) : std::nullopt);
    QTRY_VERIFY(ListingViewTestAccess::settled(*assembly->listing()));
    auto *output = bench.window->findChild<OutputWindow *>();
    auto *assemblyDock = bench.dockFor(assembly);
    auto *outputDock = bench.dockFor(output);
    QVERIFY(assemblyDock && outputDock);
    if (floating)
      assemblyDock->setFloating(true);
    QVERIFY(activateTestWindow(assembly->window()));
    const bool wasMaximized = assembly->window()->isMaximized();
    assembly->focusContent();
    auto *mode = bench.action(ActionId::ViewFocusMode);
    QVERIFY(mode->isEnabled());
    QSignalSpy hex(bench.action(ActionId::EditOperandHex), &QAction::triggered);
    const bool dirty = bench.session.dirty();
    QTest::keyClick(assembly->window()->windowHandle(), Qt::Key_F);
    QTest::keyClick(assembly->window()->windowHandle(), Qt::Key_F);
    QVERIFY(!mode->isChecked());
    QTest::keyClick(assembly->window()->windowHandle(), Qt::Key_F);
    QTRY_VERIFY(mode->isChecked());
    auto *workspace = assembly->window();
    QVERIFY(workspace != bench.window.get());
    QTRY_VERIFY(workspace->isMaximized());
    auto *code = workspace->findChild<CodeView *>();
    QVERIFY(code);
    QCOMPARE(output->window(), workspace);
    QTRY_VERIFY(code->isVisible() && output->isVisible());
    QTRY_COMPARE(code->text()->function(), assembly->currentFunction());
    QTRY_VERIFY(!code->text()->loading());
    QVERIFY(code->mapTo(workspace, QPoint()).x() >=
            assembly->mapTo(workspace, QPoint()).x() + assembly->width());
    QVERIFY(output->mapTo(workspace, QPoint()).y() >=
            assembly->mapTo(workspace, QPoint()).y() + assembly->height());
    QVERIFY(output->width() >= assembly->width() + code->width());
    QCOMPARE(hex.size(), 0);
    QCOMPARE(bench.session.dirty(), dirty);
    auto *input = output->findChild<QLineEdit *>();
    QVERIFY(input);
    QVERIFY(activateTestWindow(workspace));
    input->setFocus();
    for (int i = 0; i < 3; ++i)
      QTest::keyClick(input->window()->windowHandle(), Qt::Key_F);
    QCOMPARE(input->text(), QStringLiteral("fff"));
    QVERIFY(mode->isChecked());
    input->clear();
    QTest::keyClicks(input, "help");
    QTest::keyClick(input, Qt::Key_Return);
    QVERIFY(
        output->findChild<QPlainTextEdit *>()->toPlainText().contains("help"));
    const QString captures = qEnvironmentVariable("NEVERD_SHORTCUT_CAPTURES");
    if (!captures.isEmpty()) {
      QDir().mkpath(captures);
      QVERIFY(workspace->grab().save(captures + "/focus-" +
                                     QTest::currentDataTag() + ".png"));
    }
    code->text()->setFocus();
    for (int i = 0; i < 3; ++i)
      QTest::keyClick(code->window()->windowHandle(), Qt::Key_F);
    QTRY_VERIFY(!mode->isChecked());
    QCOMPARE(assembly->window() != bench.window.get(), floating);
    QTRY_COMPARE(assembly->window()->isMaximized(), wasMaximized);
    QCOMPARE(output->window(), bench.window.get());
    QVERIFY(output->isVisible() && assembly->isVisible());
    QVERIFY(!code->isVisible());
    QCOMPARE(hex.size(), 0);
    // Both the drawn close button and a desktop close request leave focus
    // mode through the same layout restoration as the F sequence.
    bool nativePointerUnavailable = false;
    for (bool button : {true, false}) {
      mode->trigger();
      workspace = assembly->window();
      QVERIFY(activateTestWindow(workspace));
      QVERIFY(mode->isChecked());
      if (button) {
        auto *close = workspace->findChild<QAbstractButton *>(
            QStringLiteral("floatingCloseButton"));
        QVERIFY(close && close->isVisible());
        QTest::mouseClick(workspace->windowHandle(), Qt::LeftButton,
                          Qt::NoModifier,
                          close->mapTo(workspace, close->rect().center()));
      } else {
        workspace->close();
      }
      QTRY_VERIFY(!mode->isChecked());
      QCOMPARE(assembly->window() != bench.window.get(), floating);
      QTRY_COMPARE(assembly->window()->isMaximized(), wasMaximized);
      QCOMPARE(output->window(), bench.window.get());
      QVERIFY(output->isVisible() && assembly->isVisible());
      QVERIFY(!code->isVisible());
      QVERIFY(output->findChild<QPlainTextEdit *>()->toPlainText().contains(
          "help"));
      if (button && !floating) {
#ifdef Q_OS_MACOS
        if (QGuiApplication::platformName() == QLatin1String("cocoa") &&
            !test::canPostNativePointerEvents()) {
          nativePointerUnavailable = true;
          continue;
        }
#endif
        auto *bar =
            bench.window->findChild<TitleBar *>(Qt::FindDirectChildrenOnly);
        QVERIFY(bar);
        auto *close = bar->findChild<QAbstractButton *>("closeButton");
        QVERIFY(close && close->isVisible());
        const auto background = [&] {
          const QImage painted = bar->grab().toImage();
          return painted.pixelColor(close->mapTo(bar, QPoint(1, 1)) *
                                    painted.devicePixelRatio());
        };
        QVERIFY(activateTestWindow(bench.window.get()));
        const auto movePointer = [&](QPoint position) {
#ifdef Q_OS_MACOS
          // After closing the focus window, Cocoa needs a native enter/move
          // for the restored window. A QWindow test event does not move the
          // system pointer or establish that native tracking transition.
          if (QGuiApplication::platformName() == QLatin1String("cocoa")) {
            return test::moveNativePointer(bench.window->mapToGlobal(position));
          }
#endif
          QTest::mouseMove(bench.window->windowHandle(), position);
          return true;
        };
        QVERIFY(movePointer(bench.window->rect().center()));
        QTRY_VERIFY(!close->underMouse());
        QVERIFY(movePointer(
            close->mapTo(bench.window.get(), close->rect().center())));
        QTRY_VERIFY(close->underMouse());
        QCOMPARE(background(),
                 theme.chrome(QStringLiteral("WindowCloseHover")));
        QVERIFY(movePointer(bench.window->rect().center()));
        QTRY_VERIFY(!close->underMouse() && !close->isDown());
        QCOMPARE(background(), theme.chrome(QStringLiteral("TitleBar")));
      }
    }
    if (nativePointerUnavailable)
      QSKIP("Layout and close paths passed; native hover requires macOS input "
            "permission");
  }

  void fileReviewWindowsOfferWindowControls_data() {
    QTest::addColumn<int>("command");
    QTest::addColumn<QString>("name");
    QTest::newRow("offline-package") << int(ActionId::FilePackageReview)
                                     << QStringLiteral("offlinePackageReview");
    QTest::newRow("binary-comparison")
        << int(ActionId::FileCompare) << QStringLiteral("binaryComparison");
  }

  void focusToolbarKeepsWorkbenchCommands_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("light") << false;
    QTest::newRow("dark") << true;
  }

  void focusToolbarKeepsWorkbenchCommands() {
    QFETCH(bool, dark);
    auto &theme = Theme::instance();
    const auto previous = theme.mode();
    const auto restoreTheme = qScopeGuard([&] { theme.setMode(previous); });
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    theme.apply();
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "focus-toolbar.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_VERIFY(ListingViewTestAccess::settled(*assembly->listing()));
    auto *mode = bench.action(ActionId::ViewFocusMode);
    mode->trigger();
    auto *workspace = assembly->window();
    QVERIFY(activateTestWindow(workspace));
    QPointer<QToolBar> toolbar =
        workspace->findChild<QToolBar *>(QStringLiteral("focusToolbar"));
    QVERIFY(toolbar && toolbar->isVisible());
    QCOMPARE(toolbar->toolButtonStyle(), Qt::ToolButtonIconOnly);
    for (auto *normal : bench.window->findChildren<QToolBar *>(
             QString(), Qt::FindDirectChildrenOnly)) {
      if (normal->objectName() == QLatin1String("toolbarNavigationBand"))
        continue;
      for (auto *action : normal->actions())
        if (!action->isSeparator())
          QVERIFY2(toolbar->actions().contains(action),
                   qPrintable(action->objectName()));
    }
    auto *code = workspace->findChild<CodeView *>();
    QVERIFY(code);
    const auto focusState = [&] {
      QString state;
      QDebug(&state) << "focused" << QApplication::focusWidget() << "active"
                     << QApplication::activeWindow() << "native focus"
                     << QGuiApplication::focusWindow() << "workspace"
                     << workspace << "native workspace"
                     << workspace->windowHandle() << "code" << code->text()
                     << "visible" << code->text()->isVisible() << "enabled"
                     << code->text()->isEnabled() << "loading"
                     << code->text()->loading();
      return state;
    };
    QTRY_COMPARE(code->text()->function(),
                 std::optional<Address>(Base + 0x140));
    QTRY_VERIFY(!code->text()->loading());
    assembly->navigate(Base + 0x1e0);
    QTRY_VERIFY(ListingViewTestAccess::settled(*assembly->listing()));
    code->text()->setFocus();
    QTRY_VERIFY2(code->text()->hasFocus(), qPrintable(focusState()));
    const auto click = [&](ActionId id) {
      auto *button = toolbar->widgetForAction(bench.action(id));
      if (!button || !button->isVisible() || !button->isEnabled())
        return false;
      QTest::mouseClick(workspace->windowHandle(), Qt::LeftButton,
                        Qt::NoModifier,
                        button->mapTo(workspace, button->rect().center()));
      return true;
    };
    QVERIFY(click(ActionId::JumpBack));
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    QTRY_VERIFY2(code->text()->hasFocus(), qPrintable(focusState()));
    QVERIFY(click(ActionId::JumpForward));
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x1e0));
    QTRY_COMPARE(code->text()->function(), assembly->currentFunction());
    QTRY_VERIFY(!code->text()->loading());
    const QString captures = qEnvironmentVariable("NEVERD_SHORTCUT_CAPTURES");
    if (!captures.isEmpty()) {
      QDir().mkpath(captures);
      QVERIFY(workspace->grab().save(captures + "/focus-toolbar-" +
                                     QTest::currentDataTag() + ".png"));
    }
    mode->trigger();
    QTRY_VERIFY(!toolbar);
    auto *output = bench.window->findChild<OutputWindow *>();
    QVERIFY(output && output->isVisible());
    mode->trigger();
    workspace = assembly->window();
    QCOMPARE(workspace->findChildren<QToolBar *>(QStringLiteral("focusToolbar"))
                 .size(),
             1);
    workspace->close();
    QTRY_VERIFY(!mode->isChecked());
    QVERIFY(output->isVisible());
  }

  void focusFunctionsSidebarTogglesAndNavigates_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("light") << false;
    QTest::newRow("dark") << true;
  }

  void focusFunctionsSidebarTogglesAndNavigates() {
    QFETCH(bool, dark);
    auto &theme = Theme::instance();
    const auto previous = theme.mode();
    const auto restoreTheme = qScopeGuard([&] { theme.setMode(previous); });
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    theme.apply();
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "focus-sidebar.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    QTRY_VERIFY(ListingViewTestAccess::settled(*assembly->listing()));
    auto *original = bench.functions();
    QVERIFY(original);
    const int originalNameWidth = original->table()->header()->sectionSize(0);
    original->setFilterText(QStringLiteral("function_1"));
    QTRY_COMPARE(original->model().filter(), QStringLiteral("function_1"));
    assembly->focusContent();
    auto *mode = bench.action(ActionId::ViewFocusMode);
    mode->trigger();
    auto *workspace = assembly->window();
    QVERIFY(activateTestWindow(workspace));
    QPointer<QWidget> sidebar = workspace->findChild<QWidget *>(
        QStringLiteral("focusFunctionsSidebar"));
    QPointer<QToolButton> toggle = workspace->findChild<QToolButton *>(
        QStringLiteral("focusSidebarToggle"));
    QVERIFY(sidebar && toggle && toggle->isVisible());
    QVERIFY(!sidebar->isVisible());
    auto *code = workspace->findChild<CodeView *>();
    QVERIFY(code);
    QTRY_VERIFY(!code->text()->loading());
    const QRect assemblyGeometry(assembly->mapTo(workspace, QPoint()),
                                 assembly->size());
    const QRect codeGeometry(code->mapTo(workspace, QPoint()), code->size());
    const QPoint triangle = toggle->mapTo(workspace, toggle->rect().center());
    const QString captures = qEnvironmentVariable("NEVERD_SHORTCUT_CAPTURES");
    const auto capture = [&](const QString &state) {
      if (captures.isEmpty())
        return true;
      QDir().mkpath(captures);
      return workspace->grab().save(captures + "/focus-sidebar-" + state + "-" +
                                    QTest::currentDataTag() + ".png");
    };
    QVERIFY(capture(QStringLiteral("collapsed")));
    QTest::mouseMove(workspace->windowHandle(), triangle);
    QTest::qWait(350);
    QVERIFY(!sidebar->isVisible()); // Hover must not open the list.
    QTest::mouseClick(workspace->windowHandle(), Qt::LeftButton, Qt::NoModifier,
                      triangle);
    QTRY_VERIFY(sidebar->isVisible());
    QVERIFY(toggle->isChecked());
    QCOMPARE(toggle->arrowType(), Qt::LeftArrow);
    QCOMPARE(toggle->mapTo(workspace, toggle->rect().center()), triangle);
    QCOMPARE(QRect(assembly->mapTo(workspace, QPoint()), assembly->size()),
             assemblyGeometry);
    QCOMPARE(QRect(code->mapTo(workspace, QPoint()), code->size()),
             codeGeometry);
    auto *functions = sidebar->findChild<ChooserView *>();
    QVERIFY(functions && functions != original);
    QTRY_VERIFY(functions->model().total() > 0 &&
                !functions->model().loading());
    QVERIFY(capture(QStringLiteral("open")));
    auto *handle = workspace->findChild<QWidget *>(
        QStringLiteral("focusSidebarResizeHandle"));
    QVERIFY(handle && handle->isVisible());
    QCOMPARE(handle->cursor().shape(), Qt::SplitHCursor);
    const int initialWidth = sidebar->width();
    // The list follows the sidebar's width, and its columns fill it without a
    // scroll bar, as many of them as there is room for.
    const auto room = [functions] {
      return functions->table()->viewport()->width();
    };
    const auto filled = [functions] {
      const auto *table = functions->table();
      return table->header()->length() == table->viewport()->width() &&
             table->horizontalScrollBar()->maximum() == 0;
    };
    QTRY_VERIFY(filled());
    const int initialRoom = room();
    const int keyboardStep =
        ::neverd::limits::gui_config::kFocusSidebarKeyboardResizeStep;
    // Keep the initial growth within the disassembly pane on small CI screens,
    // leaving room for the later keyboard expansion.
    const int grownWidth =
        std::min(initialWidth + 180,
                 assemblyGeometry.right() - sidebar->x() + 1 - keyboardStep);
    QVERIFY(grownWidth > initialWidth);
    const auto resizeBy = [&](int delta) {
      const QPoint start = handle->mapTo(workspace, handle->rect().center());
      const QPoint end(std::clamp(start.x() + delta, 0, workspace->width() - 1),
                       start.y());
      QTest::mousePress(workspace->windowHandle(), Qt::LeftButton,
                        Qt::NoModifier, start);
      QTest::mouseMove(workspace->windowHandle(), end);
      QTest::mouseRelease(workspace->windowHandle(), Qt::LeftButton,
                          Qt::NoModifier, end);
    };
    resizeBy(grownWidth - initialWidth);
    QTRY_COMPARE(sidebar->width(), grownWidth);
    QTRY_COMPARE(room(), initialRoom + grownWidth - initialWidth);
    QTRY_VERIFY(filled());
    resizeBy(-80);
    QTRY_COMPARE(sidebar->width(), grownWidth - 80);
    resizeBy(-workspace->width());
    QTRY_COMPARE(sidebar->width(),
                 ::neverd::limits::gui_config::kFocusSidebarMinimumWidth);
    resizeBy(workspace->width() * 2);
    QVERIFY(sidebar->geometry().right() <= workspace->rect().right());
    QVERIFY(
        !WindowFrame::edgesAt(handle->mapTo(workspace, handle->rect().center()),
                              workspace->size(), {})
             .testFlag(Qt::RightEdge));
    resizeBy(grownWidth - sidebar->width());
    QTRY_COMPARE(sidebar->width(), grownWidth);
    handle->setFocus(Qt::TabFocusReason);
    QTest::keyClick(handle, Qt::Key_Right);
    QTRY_COMPARE(sidebar->width(), grownWidth + keyboardStep);
    QTest::keyClick(handle, Qt::Key_Left);
    QCOMPARE(sidebar->width(), grownWidth);
    QCOMPARE(toggle->mapTo(workspace, toggle->rect().center()), triangle);
    QCOMPARE(QRect(assembly->mapTo(workspace, QPoint()), assembly->size()),
             assemblyGeometry);
    QCOMPARE(QRect(code->mapTo(workspace, QPoint()), code->size()),
             codeGeometry);
    QVERIFY(capture(QStringLiteral("resized")));
    QTest::mouseMove(workspace->windowHandle(),
                     code->mapTo(workspace, code->rect().center()));
    QTest::qWait(350);
    QVERIFY(sidebar->isVisible()); // Moving away must not fold it either.
    auto *filter = functions->findChild<QLineEdit *>();
    QVERIFY(filter && filter->isVisible());
    filter->setFocus();
    QTest::keyClicks(filter, "function_30");
    QTRY_COMPARE(functions->model().filter(), QStringLiteral("function_30"));
    constexpr Address Target = Base + 0x1e0;
    QTRY_COMPARE(functions->model().addressAt(0),
                 std::optional<Address>(Target));
    auto *table = functions->table();
    const QPoint row =
        table->visualRect(functions->model().index(0, 0)).center();
    QTest::mouseClick(workspace->windowHandle(), Qt::LeftButton, Qt::NoModifier,
                      table->viewport()->mapTo(workspace, row));
    QTRY_COMPARE(assembly->currentFunction(), std::optional<Address>(Target));
    QTRY_COMPARE(code->text()->function(), std::optional<Address>(Target));
    QVERIFY(sidebar->isVisible());
    bool menuOwned = false;
    QTimer closeMenu;
    closeMenu.setSingleShot(true);
    connect(&closeMenu, &QTimer::timeout, this, [&] {
      if (auto *menu =
              qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
        menuOwned = menu->parentWidget() == workspace;
        menu->close();
      }
    });
    closeMenu.start(0);
    emit table->customContextMenuRequested(row);
    closeMenu.stop();
    QVERIFY(menuOwned);
    QVERIFY(sidebar->isVisible());
    QVERIFY(capture(QStringLiteral("filtered")));
    QTest::mouseClick(workspace->windowHandle(), Qt::LeftButton, Qt::NoModifier,
                      triangle);
    QTRY_VERIFY(!sidebar->isVisible());
    QVERIFY(!toggle->isChecked());
    QCOMPARE(toggle->arrowType(), Qt::RightArrow);
    bench.action(ActionId::ViewFunctions)->trigger();
    QVERIFY(sidebar->isVisible());
    QCOMPARE(sidebar->width(), grownWidth);
    QCOMPARE(filter->text(), QStringLiteral("function_30"));
    filter->clear();
    filter->setFocus();
    QTest::keyClicks(filter, "fff");
    QCOMPARE(filter->text(), QStringLiteral("fff"));
    QVERIFY(mode->isChecked());
    mode->trigger();
    QVERIFY(!sidebar && !toggle);
    QCOMPARE(original->model().filter(), QStringLiteral("function_1"));
    QCOMPARE(original->table()->header()->sectionSize(0), originalNameWidth);
    QCOMPARE(original->window(), bench.window.get());
    mode->trigger();
    QPointer<QWidget> reopened = assembly->window()->findChild<QWidget *>(
        QStringLiteral("focusFunctionsSidebar"));
    QVERIFY(reopened && !reopened->isVisible());
    QVERIFY(bench.window->close());
    QTRY_VERIFY(!bench.window->isVisible());
    QVERIFY(!reopened);
  }

  void focusSequenceUsesNativeKeysAndIgnoresTyping() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "code-numbers.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    QTRY_VERIFY(ListingViewTestAccess::settled(*assembly->listing()));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(settled(code) && code->lineCount() > 3);
    code->setPreludeFolded(false);
    QVERIFY(activateTestWindow(bench.window.get()));
    code->setFocus();
    code->setCursorLine(1);
    QVERIFY(code->findText(QStringLiteral("24"), true));
    auto *hexAction = bench.action(ActionId::EditOperandHex);
    QVERIFY(hexAction->isEnabled());
    QSignalSpy hex(hexAction, &QAction::triggered);
    auto *mode = bench.action(ActionId::ViewFocusMode);
    QTest::keyClick(code->window()->windowHandle(), Qt::Key_Q);
    QCOMPARE(hex.size(), 1); // No delay waiting to distinguish a Q sequence.
    QTRY_VERIFY(settled(code) &&
                code->allText().contains(QStringLiteral("v0 + 0x18; /* 8 */")));
    QCOMPARE(code->window(), bench.window.get());
    code->setCursorLine(1);
    QVERIFY(code->findText(QStringLiteral("0x18"), true));
    auto *output = bench.window->findChild<OutputWindow *>();
    auto *input = output->findChild<QLineEdit *>();
    QVERIFY(input);
    const auto tap = [code] {
      QTest::keyClick(code->window()->windowHandle(), Qt::Key_F);
    };
    tap();
    QKeyEvent held(QEvent::KeyPress, Qt::Key_F, Qt::NoModifier,
                   QStringLiteral("f"), true);
    QApplication::sendEvent(code->window()->windowHandle(), &held);
    QApplication::sendEvent(code->window()->windowHandle(), &held);
    QVERIFY(!mode->isChecked());
    // Another key, a focus change, or a long gap breaks the sequence.
    QTest::keyClick(code->window()->windowHandle(), Qt::Key_Right);
    tap();
    tap();
    QVERIFY(!mode->isChecked());
    input->setFocus();
    for (int i = 0; i < 3; ++i)
      QTest::keyClick(input->window()->windowHandle(), Qt::Key_F);
    QCOMPARE(input->text(), QStringLiteral("fff"));
    QVERIFY(!mode->isChecked());
    code->setFocus();
    tap();
    QVERIFY(!mode->isChecked());
    tap();
    QTest::qWait(1100);
    tap();
    QVERIFY(!mode->isChecked());
    input->setFocus();
    code->setFocus();
    bench.dockFor(assembly)->forceClose();
    QVERIFY(!assembly->isVisible());
    code->setFocus();
    // Deliberate taps need not fit the previous 400 ms interval. Route every
    // key through QWindow, including its forwarding to the focused widget.
    tap();
    QTest::qWait(600);
    tap();
    QTest::qWait(600);
    tap();
    QTRY_VERIFY(mode->isChecked());
    QVERIFY(assembly->isVisible());
    QCOMPARE(hex.size(), 1);
    mode->trigger();
    QVERIFY(!assembly->isVisible());
    QTRY_VERIFY(!mode->isChecked());
    QVERIFY(view->isVisible());
    QCOMPARE(code->window(), bench.window.get());
  }

  void fileReviewWindowsOfferWindowControls() {
    QFETCH(int, command);
    QFETCH(QString, name);
    Workbench bench;
    bench.action(ActionId(command))->trigger();
    QTRY_VERIFY(visibleDialog(name));
    QPointer<QDialog> dialog = visibleDialog(name);
    QVERIFY(dialog->windowFlags() & Qt::WindowMinimizeButtonHint);
    QVERIFY(dialog->windowFlags() & Qt::WindowMaximizeButtonHint);
    const QString captures = qEnvironmentVariable("NEVERD_SHORTCUT_CAPTURES");
    if (!captures.isEmpty()) {
      auto &theme = Theme::instance();
      const auto mode = theme.mode();
      const auto restoreTheme = qScopeGuard([&] { theme.setMode(mode); });
      QDir().mkpath(captures);
      for (bool dark : {false, true}) {
        theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
        theme.apply();
        QApplication::processEvents();
        QVERIFY(dialog->grab().save(captures + "/" + name +
                                    (dark ? "-dark.png" : "-light.png")));
      }
    }
    if (auto *bar = dialog->findChild<TitleBar *>()) {
      auto *maximize =
          bar->findChild<QAbstractButton *>(QStringLiteral("maximizeButton"));
      auto *minimize =
          bar->findChild<QAbstractButton *>(QStringLiteral("minimizeButton"));
      QVERIFY(maximize && minimize);
      QVERIFY(maximize->isVisible() && minimize->isVisible());
      if (maximize->isVisible()) {
        QTest::mouseClick(maximize, Qt::LeftButton);
        QTRY_VERIFY(dialog->isMaximized());
        QTest::mouseClick(maximize, Qt::LeftButton);
        QTRY_VERIFY(!dialog->isMaximized());
      }
    }
    dialog->close();
    QTRY_VERIFY(!dialog || !dialog->isVisible());
  }

  void closingWorkbenchClosesDetachedWindows() {
    QFETCH(bool, dirty);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "exit-floating.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    auto *assemblyDock = bench.dockFor(assembly);
    auto *hexDock = bench.dockFor(bench.window->findChild<HexView *>());
    auto *functionsDock = bench.dockFor(bench.functions());
    QVERIFY(assemblyDock && hexDock && functionsDock);
    QList<QPointer<QWidget>> floating;
    for (auto *dock : {assemblyDock, hexDock, functionsDock}) {
      dock->setFloating(true);
      QVERIFY(dock->isFloating());
      floating.append(dock->QWidget::window());
      QVERIFY(QTest::qWaitForWindowExposed(floating.back()));
    }
    auto *sourceChild = new QDialog(assembly);
    sourceChild->setAttribute(Qt::WA_DeleteOnClose);
    sourceChild->show();
    const QPointer<QDialog> sourceGuard = sourceChild;
    QDialog mainChild(bench.window.get());
    mainChild.show();
    QDialog unrelated;
    unrelated.show();
    QVERIFY(QTest::qWaitForWindowExposed(sourceChild));
    QVERIFY(QTest::qWaitForWindowExposed(&mainChild));
    QSignalSpy shutdown(bench.window.get(), &MainWindow::shutdownAccepted);
    bool answered = false;
    QMessageBox::StandardButton response = QMessageBox::Cancel;
    QTimer answer;
    connect(&answer, &QTimer::timeout, this, [&] {
      if (auto *box =
              qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
        if (auto *button = box->button(response)) {
          answer.stop();
          answered = true;
          button->click();
        }
      }
    });
    if (dirty) {
      bench.session.setComment(Base,
                               QStringLiteral("keep unless exit is accepted"));
      QTRY_VERIFY(bench.session.dirty());
      answer.start(10);
      bench.window->close();
      QTRY_VERIFY(answered);
      QCOMPARE(shutdown.size(), 0);
      QVERIFY(bench.window->isVisible());
      for (const auto &window : floating)
        QVERIFY(window && window->isVisible());
      QVERIFY(sourceGuard && sourceGuard->isVisible());
      QVERIFY(mainChild.isVisible());
      answered = false;
      response = QMessageBox::Discard;
      answer.start(10);
    }
    bench.window->close();
    QTRY_COMPARE(shutdown.size(), 1);
    QTRY_VERIFY(!bench.window->isVisible());
    if (dirty)
      QVERIFY(answered);
    for (const auto &window : floating)
      QTRY_VERIFY(!window || !window->isVisible());
    QTRY_VERIFY(!sourceGuard || !sourceGuard->isVisible());
    QVERIFY(!mainChild.isVisible());
    QVERIFY(unrelated.isVisible());
    QVERIFY(QFileInfo::exists(
        bench.layout.filePath(QStringLiteral("layout.json"))));
  }

  void closedFloatingDocksReopenInWorkbench_data() {
    QTest::addColumn<int>("command");
    QTest::addColumn<QString>("id");
    for (const auto &[id, action] :
         {std::pair{"disassembly-a", ActionId::ViewDisassembly},
          std::pair{"hex-1", ActionId::ViewHex},
          std::pair{"functions", ActionId::ViewFunctions},
          std::pair{"pseudocode-a", ActionId::ViewPseudocode},
          std::pair{"ir-a", ActionId::ViewMedIR},
          std::pair{"local-types", ActionId::ViewLocalTypes},
          std::pair{"type-libraries", ActionId::ViewTypeLibraries},
          std::pair{"pathfinder", ActionId::ViewPathfinder},
          std::pair{"extensions", ActionId::ViewExtensions},
          std::pair{"output", ActionId::ViewOutput},
          std::pair{"graph-overview", ActionId::ViewGraphOverview}})
      QTest::newRow(id) << int(action) << QString::fromLatin1(id);
    QTest::newRow("names")
        << int(ActionId::ViewNames)
        << QStringLiteral("chooser-%1").arg(int(ChooserKind::Names));
  }

  void closedFloatingDocksReopenInWorkbench() {
    QFETCH(int, command);
    QFETCH(QString, id);
    Theme::instance().apply();
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "reopen-dock.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    QTRY_VERIFY(ListingViewTestAccess::settled(*assembly->listing()));
    auto *action = bench.action(ActionId(command));
    action->trigger();
    KDDockWidgets::QtWidgets::DockWidget *dock = nullptr;
    for (auto *candidate :
         bench.window->findChildren<KDDockWidgets::QtWidgets::DockWidget *>())
      if (candidate->uniqueName() == id)
        dock = candidate;
    QVERIFY(dock);
    QTRY_VERIFY(dock->isOpen());
    for (int method = 0; method < 2; ++method) {
      dock->setFloating(true);
      QTRY_VERIFY(dock->widget()->isVisible());
      QTRY_VERIFY(dock->isFloating());
      auto *floating = dock->QWidget::window();
      QVERIFY(floating != bench.window.get());
      // Raising an existing floating pane must not move it. Overview's action
      // is a visibility toggle, so it deliberately closes an open overview.
      if (ActionId(command) != ActionId::ViewGraphOverview) {
        if (auto *code = qobject_cast<CodeView *>(dock->widget())) {
          QVERIFY(activateTestWindow(floating));
          code->text()->setFocus();
          QTRY_VERIFY(code->text()->hasFocus());
        }
        action->trigger();
        QVERIFY(dock->isOpen());
        QCOMPARE(dock->QWidget::window(), floating);
      }
      if (method == 0)
        QVERIFY(floating->close());
      else
        dock->toggleAction()->trigger();
      QTRY_VERIFY(!dock->isOpen());
      QVERIFY(!dock->widget()->isVisible());
      action->trigger();
      QTRY_VERIFY(dock->isOpen() && dock->widget()->isVisible());
      QTRY_COMPARE(dock->QWidget::window(), bench.window.get());
      QVERIFY(!dock->isFloating());
    }
    if (ActionId(command) == ActionId::ViewExtensions)
      for (auto *button : dock->widget()->findChildren<QPushButton *>())
        QVERIFY2(button->width() >= button->sizeHint().width(),
                 qPrintable(button->text()));
    const QString captures = qEnvironmentVariable("NEVERD_SHORTCUT_CAPTURES");
    if (ActionId(command) == ActionId::ViewExtensions && !captures.isEmpty()) {
      auto &theme = Theme::instance();
      const auto mode = theme.mode();
      const auto restore = qScopeGuard([&] { theme.setMode(mode); });
      QDir().mkpath(captures);
      for (const bool dark : {false, true}) {
        theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
        theme.apply();
        QApplication::processEvents();
        QVERIFY(bench.window->grab().save(
            captures + (dark ? "/queries-dark.png" : "/queries-light.png")));
      }
    }
  }

  void reopeningPaneDoesNotFollowFloatingAssembly() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "reopen-group.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QTRY_VERIFY(bench.action(ActionId::ViewHex)->isEnabled());
    auto *assembly = bench.window->disassembly();
    auto *assemblyDock = bench.dockFor(assembly);
    auto *hex = bench.window->findChild<HexView *>();
    auto *hexDock = bench.dockFor(hex);
    QVERIFY(assemblyDock && hexDock);
    assemblyDock->setFloating(true);
    // Two tabs in one floating window report isFloating() differently from
    // a standalone floating dock. Reopening must still return to the main UI.
    assemblyDock->addDockWidgetAsTab(hexDock);
    QTRY_COMPARE(hex->window(), assembly->window());
    QVERIFY(hex->window() != bench.window.get());
    hexDock->toggleAction()->trigger();
    QTRY_VERIFY(!hexDock->isOpen());
    bench.action(ActionId::ViewHex)->trigger();
    QTRY_VERIFY(hex->isVisible());
    QCOMPARE(hex->window(), bench.window.get());
    QVERIFY(assembly->window() != bench.window.get());
    QVERIFY(assemblyDock->isOpen());
  }

  void floatingAnalysisMenusStayWithTheirView_data() {
    QTest::addColumn<QString>("viewKind");
    QTest::addColumn<bool>("dark");
    for (const auto &kind : {QStringLiteral("listing"), QStringLiteral("graph"),
                             QStringLiteral("source"), QStringLiteral("low")})
      for (const bool dark : {false, true})
        QTest::newRow(qPrintable(kind + (dark ? "-dark" : "-light")))
            << kind << dark;
  }

  void floatingAnalysisMenusStayWithTheirView() {
    QFETCH(QString, viewKind);
    QFETCH(bool, dark);
    auto &theme = Theme::instance();
    const auto mode = theme.mode();
    const auto restore = qScopeGuard([&] { theme.setMode(mode); });
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    theme.apply();
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "floating-menus.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    QTRY_VERIFY(assembly->currentAddress().has_value());
    QWidget *pane = assembly;
    QWidget *content = assembly->listing();
    if (viewKind == QLatin1String("graph")) {
      assembly->setGraphMode(true);
      content = assembly->graph();
    } else if (viewKind == QLatin1String("source") ||
               viewKind == QLatin1String("low")) {
      bench
          .action(viewKind == QLatin1String("source") ? ActionId::ViewPseudocode
                                                      : ActionId::ViewLowIR)
          ->trigger();
      auto *code = bench.codeView(viewKind);
      QVERIFY(code);
      QTRY_VERIFY(!code->text()->loading() && code->text()->lineCount());
      pane = code;
      content = code->text();
    }
    auto *dock = bench.dockFor(pane);
    QVERIFY(dock);
    dock->setFloating(true);
    auto *floating = pane->window();
    floating->move(220, 100);
    floating->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(floating));
    content->setFocus();
    QTRY_VERIFY(content->hasFocus());
    bool seen = false, renameSeen = false;
    QTimer inspectDialog;
    connect(&inspectDialog, &QTimer::timeout, this, [&] {
      auto *dialog =
          qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
      if (!dialog)
        return;
      inspectDialog.stop();
      const auto close = qScopeGuard([&] { dialog->reject(); });
      renameSeen = true;
      QCOMPARE(dialog->parentWidget(), floating);
      QCOMPARE(dialog->windowHandle()->transientParent(),
               floating->windowHandle());
    });
    if (viewKind == QLatin1String("listing"))
      inspectDialog.start(10);
    QTimer inspect;
    connect(&inspect, &QTimer::timeout, this, [&] {
      auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
      if (!menu)
        return;
      inspect.stop();
      const auto close = qScopeGuard([&] { menu->close(); });
      seen = true;
      QCOMPARE(menu->objectName(), QStringLiteral("analysisContextMenu"));
      QCOMPARE(menu->parentWidget(), floating);
      QVERIFY(menu->windowHandle());
      QCOMPARE(menu->windowHandle()->transientParent(),
               floating->windowHandle());
      QVERIFY(menu->geometry().intersects(floating->geometry()));
      QVERIFY(
          menu->actions().contains(bench.action(ActionId::EditCopyAddress)));
      const QString captures = qEnvironmentVariable("NEVERD_SHORTCUT_CAPTURES");
      if (!captures.isEmpty()) {
        QDir().mkpath(captures);
        QVERIFY(menu->grab().save(captures + "/menu-" + viewKind +
                                  (dark ? "-dark.png" : "-light.png")));
      }
      if (viewKind == QLatin1String("listing"))
        QTest::mouseClick(
            menu, Qt::LeftButton, Qt::NoModifier,
            menu->actionGeometry(bench.action(ActionId::EditRename)).center());
    });
    inspect.start(10);
    const QPoint point(45, 45);
    auto *scroll = qobject_cast<QAbstractScrollArea *>(content);
    auto *surface = scroll ? scroll->viewport() : content;
    QContextMenuEvent context(QContextMenuEvent::Mouse, point,
                              surface->mapToGlobal(point));
    QApplication::sendEvent(surface, &context);
    QVERIFY(seen);
    if (viewKind == QLatin1String("listing"))
      QTRY_VERIFY(renameSeen);
    QVERIFY(dock->isFloating());
  }

  void disassemblyMenuOffersTheLinesEdits() {
    // An instruction of a function offers the function's stack variables,
    // the SP the instruction leaves and its operand's forms; a data item its
    // array and alignment. A pseudocode window offers only the stack
    // variables, of the function it shows.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "line-edits.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    QTRY_VERIFY(assembly->currentAddress().has_value());
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    const auto offers = [&](QMenu *menu, ActionId id) {
      return menu->actions().contains(bench.action(id));
    };
    const auto checkInstruction = [&](QMenu *menu) {
      QVERIFY(offers(menu, ActionId::EditStackFrame));
      QVERIFY(offers(menu, ActionId::EditStackPointer));
      QVERIFY(!offers(menu, ActionId::EditMakeArray));
      QVERIFY(!offers(menu, ActionId::EditMakeAlignment));
      auto *forms = menu->findChild<QMenu *>(QStringLiteral("operandTypeMenu"));
      QVERIFY(forms);
      const auto operand = forms->actions();
      for (const auto id :
           {ActionId::EditOperandNumber, ActionId::EditOperandHex,
            ActionId::EditOperandDecimal, ActionId::EditOperandBinary,
            ActionId::EditOperandChar, ActionId::EditOperandOffset,
            ActionId::EditOperandEnum, ActionId::EditOperandNegate,
            ActionId::EditOperandInvert, ActionId::EditStackOperand})
        QVERIFY(operand.contains(bench.action(id)));
      // The structure offset keeps its own entry.
      QVERIFY(offers(menu, ActionId::EditOperandStruct));
      QVERIFY(!operand.contains(bench.action(ActionId::EditOperandStruct)));
    };
    const Address function = Base + 0x140;
    assembly->navigate(function);
    QTRY_COMPARE(assembly->currentFunction(), std::optional<Address>(function));
    assembly->focusContent();
    QTRY_VERIFY(assembly->listing()->hasFocus());
    QTRY_VERIFY(assembly->onInstruction());
    bool shown = false;
    withAssemblyMenu(assembly, [&](QMenu *menu) {
      shown = true;
      checkInstruction(menu);
    });
    QVERIFY(shown);
    assembly->setGraphMode(true);
    QTRY_COMPARE(assembly->currentFunction(), std::optional<Address>(function));
    QTRY_VERIFY(assembly->onInstruction());
    shown = false;
    withAssemblyMenu(assembly, [&](QMenu *menu) {
      shown = true;
      checkInstruction(menu);
    });
    QVERIFY(shown);
    assembly->setGraphMode(false);

    // A pointer of the read-only data section.
    const Address slot = Base + 0x3000;
    assembly->navigate(slot);
    QTRY_COMPARE(assembly->currentAddress(), std::optional<Address>(slot));
    QTRY_VERIFY(assembly->onData());
    assembly->focusContent();
    QTRY_VERIFY(assembly->listing()->hasFocus());
    shown = false;
    withAssemblyMenu(assembly, [&](QMenu *menu) {
      shown = true;
      QVERIFY(offers(menu, ActionId::EditMakeArray));
      QVERIFY(offers(menu, ActionId::EditMakeAlignment));
      QVERIFY(!offers(menu, ActionId::EditStackFrame));
      QVERIFY(!offers(menu, ActionId::EditStackPointer));
      QVERIFY(!menu->findChild<QMenu *>(QStringLiteral("operandTypeMenu")));
    });
    QVERIFY(shown);

    // Pseudocode offers the stack variables of the function it shows, and
    // none of the disassembly's instruction and item edits.
    assembly->navigate(function);
    QTRY_COMPARE(assembly->currentFunction(), std::optional<Address>(function));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(settled(code) && code->lineCount());
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    shown = false;
    withCodeMenu(code, [&](QMenu *menu) {
      shown = true;
      auto *functions = menu->findChild<QMenu *>("codeFunctions");
      QVERIFY(functions && menu->actions().contains(functions->menuAction()));
      QVERIFY(offers(functions, ActionId::EditStackFrame));
      QVERIFY(offers(functions, ActionId::EditDeleteFunction));
      QVERIFY(!offers(menu, ActionId::EditDeleteFunction));
      QCOMPARE(functions->actions().last(),
               bench.action(ActionId::EditDeleteFunction));
      for (const auto id :
           {ActionId::EditStackPointer, ActionId::EditMakeArray,
            ActionId::EditMakeAlignment, ActionId::EditCreateFunction,
            ActionId::EditDefineCode, ActionId::EditDefineData,
            ActionId::EditDefineString, ActionId::EditUndefine})
        QVERIFY(!offers(menu, id));
      QVERIFY(!menu->findChild<QMenu *>(QStringLiteral("operandTypeMenu")));
      auto *synchronize =
          menu->findChild<QAction *>(QStringLiteral("codeSynchronize"));
      QVERIFY(synchronize && synchronize->isChecked());
      synchronize->trigger();
    });
    QVERIFY(shown);

    // Apart from the disassembly, which moved to data outside any function,
    // the function commands still take the one the pseudocode shows.
    assembly->navigate(slot, false);
    QTRY_COMPARE(assembly->currentAddress(), std::optional<Address>(slot));
    QVERIFY(!assembly->currentFunction());
    QCOMPARE(code->function(), std::optional<Address>(function));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    bool edited = false;
    auto *editor = new QTimer(&bench.session);
    connect(editor, &QTimer::timeout, editor, [&, editor] {
      auto *dialog =
          qobject_cast<FunctionEditDialog *>(QApplication::activeModalWidget());
      if (!dialog || !dialog->isActiveWindow())
        return;
      editor->stop();
      editor->deleteLater();
      auto *start = dialog->findChild<QLineEdit *>(QStringLiteral("start"));
      edited =
          start && start->text().endsWith(QStringLiteral("FFFF800012340140"));
      dialog->reject();
    });
    editor->start(10);
    shown = false;
    withCodeMenu(code, [&](QMenu *menu) {
      shown = true;
      auto *functions = menu->findChild<QMenu *>("codeFunctions");
      QVERIFY(functions && offers(functions, ActionId::EditStackFrame));
      QVERIFY(offers(functions, ActionId::EditFunction));
      menu->setActiveAction(functions->menuAction());
      QTest::keyClick(menu, Qt::Key_Right);
      QTRY_VERIFY(functions->isVisible());
      functions->setActiveAction(bench.action(ActionId::EditFunction));
      QTest::keyClick(functions, Qt::Key_Return);
    });
    QVERIFY(shown);
    QTRY_VERIFY_WITH_TIMEOUT(edited, OpenTimeoutMs);
    // A dialog closed in code reactivates no owner on the offscreen platform.
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    withCodeMenu(code, [](QMenu *menu) {
      auto *synchronize =
          menu->findChild<QAction *>(QStringLiteral("codeSynchronize"));
      QVERIFY(synchronize && !synchronize->isChecked());
      synchronize->trigger();
    });
  }

  void armOperandsCountAsTheWorkerDoes() {
    // Commas inside a register list or a memory operand separate no
    // operands: the operand the cursor is on is the one the worker formats.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "operand-count.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *listing = bench.window->disassembly()->listing();
    QTRY_VERIFY(ListingViewTestAccess::settled(*listing));
    ListingView::Line line;
    line.kind = QStringLiteral("insn");
    line.styled.text = QStringLiteral("ld1 {v0.16b, v1.16b}, [x0], #32");
    const QString punctuation = QStringLiteral("{}[](),");
    for (int i = 0; i < line.styled.text.size(); ++i) {
      const auto role = i < 3 ? ListingRole::Mnemonic
                        : punctuation.contains(line.styled.text.at(i))
                            ? ListingRole::Punctuation
                            : ListingRole::Plain;
      line.styled.spans.append(StyledSpan{i, 1, int(role), std::nullopt});
    }
    const auto operandAt = [&](const QString &part) {
      ListingViewTestAccess::showOnly(*listing, line,
                                      int(line.styled.text.indexOf(part)));
      return listing->currentOperand();
    };
    QCOMPARE(operandAt(QStringLiteral("v1")), std::optional<int>(0));
    QCOMPARE(operandAt(QStringLiteral("x0")), std::optional<int>(1));
    QCOMPARE(operandAt(QStringLiteral("#32")), std::optional<int>(2));
  }

  void floatingWindowsKeepMouseHistory() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "floating-history.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    QTRY_VERIFY(assembly->currentAddress().has_value());
    auto *dock = bench.dockFor(assembly);
    QVERIFY(dock);
    dock->setFloating(true);
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentAddress(),
                 std::optional<Address>(Base + 0x140));
    assembly->navigate(Base + 0x280);
    QTRY_COMPARE(assembly->currentAddress(),
                 std::optional<Address>(Base + 0x280));
    QTest::mouseClick(assembly->listing()->viewport(), Qt::BackButton);
    QTRY_COMPARE(assembly->currentAddress(),
                 std::optional<Address>(Base + 0x140));
    QTest::mouseClick(assembly->listing()->viewport(), Qt::ForwardButton);
    QTRY_COMPARE(assembly->currentAddress(),
                 std::optional<Address>(Base + 0x280));
  }

  void floatingCommandDialogsStayWithTheirView_data() {
    QTest::addColumn<int>("command");
    for (const auto &[name, action] :
         {std::pair{"text", ActionId::SearchText},
          std::pair{"bytes", ActionId::SearchBytes},
          std::pair{"immediate", ActionId::SearchImmediate},
          std::pair{"link", ActionId::JumpLink},
          std::pair{"calculator", ActionId::ViewCalculator},
          std::pair{"general", ActionId::OptionsGeneral},
          std::pair{"colors", ActionId::OptionsColors},
          std::pair{"strings", ActionId::OptionsStrings},
          std::pair{"shortcuts", ActionId::OptionsShortcuts},
          std::pair{"connections", ActionId::ViewConnections},
          std::pair{"about", ActionId::HelpAbout}})
      QTest::newRow(name) << int(action);
  }

  void floatingCommandDialogsStayWithTheirView() {
    QFETCH(int, command);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "floating-dialogs.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    QTRY_VERIFY(assembly->currentAddress().has_value());
    auto *dock = bench.dockFor(assembly);
    QVERIFY(dock);
    dock->setFloating(true);
    auto *owner = assembly->window();
    owner->activateWindow();
    QVERIFY(QTest::qWaitForWindowExposed(owner));
    QTRY_VERIFY(owner->isActiveWindow());
    QTRY_COMPARE(QGuiApplication::focusWindow(), owner->windowHandle());
    assembly->focusContent();
    QTRY_VERIFY(assembly->listing()->hasFocus());
    const bool calculator = ActionId(command) == ActionId::ViewCalculator;
    int inspected = 0;
    QTimer inspect;
    connect(&inspect, &QTimer::timeout, this, [&] {
      QPointer<QDialog> dialog = visibleDialog();
      if (!dialog || !dialog->isVisible() || !dialog->windowHandle())
        return;
      const auto close = qScopeGuard([&] {
        if (dialog && dialog->isVisible())
          dialog->reject();
      });
      ++inspected;
      QCOMPARE(dialog->parentWidget()->window(), owner);
      QCOMPARE(dialog->windowHandle()->transientParent(),
               owner->windowHandle());
      if (calculator && inspected == 1) {
        auto *input = qobject_cast<QInputDialog *>(dialog);
        QVERIFY(input);
        input->setTextValue(QStringLiteral("0x10"));
        input->accept();
      } else {
        inspect.stop();
        if (calculator) {
          auto *result = dialog->findChild<QLabel *>("calculatorValueDecimal");
          QVERIFY(result);
          QCOMPARE(result->text(), QStringLiteral("16"));
        }
      }
    });
    inspect.start(10);
    QTimer deadline;
    deadline.setSingleShot(true);
    connect(&deadline, &QTimer::timeout, this, [] {
      if (auto *dialog = visibleDialog())
        dialog->close();
    });
    deadline.start(OpenTimeoutMs);
    QVERIFY(bench.action(ActionId(command))->isEnabled());
    bench.action(ActionId(command))->trigger();
    QTRY_COMPARE(inspected, calculator ? 2 : 1);
    QVERIFY(dock->isFloating());
  }

  void selectedBytesExportWithIdasKey_data() {
    QTest::addColumn<bool>("hex");
    QTest::addColumn<bool>("floating");
    for (const bool hex : {false, true})
      for (const bool floating : {false, true})
        QTest::newRow(qPrintable(QString(hex ? "hex" : "listing") +
                                 (floating ? "-floating" : "-docked")))
            << hex << floating;
  }

  void analysisBrowsersStayInteractive_data() {
    QTest::addColumn<int>("command");
    QTest::addColumn<QString>("name");
    QTest::addColumn<bool>("floating");
    QTest::addColumn<bool>("sessionBound");
    struct Case {
      ActionId Command;
      const char *Name;
      bool SessionBound = true;
    };
    for (const bool floating : {false, true})
      for (const auto &item :
           {Case{ActionId::JumpXrefsTo, "referencesDialog"},
            Case{ActionId::JumpXrefsFrom, "referencesDialog"},
            Case{ActionId::JumpAnywhere, "jumpDialog"},
            Case{ActionId::JumpEntry, "locationChooser"},
            Case{ActionId::JumpFunction, "locationChooser"},
            Case{ActionId::JumpByName, "locationChooser"},
            Case{ActionId::JumpSegment, "locationChooser"},
            Case{ActionId::EditExportData, "exportDataDialog"},
            Case{ActionId::SearchInView, "findInViewDialog"},
            Case{ActionId::OptionsShortcuts, "shortcutsDialog", false},
            Case{ActionId::ViewConnections, "connectionsDialog", false},
            Case{ActionId::ViewCalculator, "calculatorDialog"},
            Case{ActionId::HelpAbout, "aboutDialog", false},
            Case{ActionId::HelpX87Capabilities, "x87Capabilities", false}})
        QTest::newRow(qPrintable(QStringLiteral("%1-%2")
                                     .arg(int(item.Command))
                                     .arg(floating ? "floating" : "docked")))
            << int(item.Command) << QString::fromLatin1(item.Name) << floating
            << item.SessionBound;
  }

  void analysisBrowsersStayInteractive() {
    QFETCH(int, command);
    QFETCH(QString, name);
    QFETCH(bool, floating);
    QFETCH(bool, sessionBound);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "byte-export.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    auto *listing = assembly->listing();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentAddress(),
                 std::optional<Address>(Base + 0x140));
    auto *dock = bench.dockFor(assembly);
    QVERIFY(dock);
    if (floating)
      dock->setFloating(true);
    const auto open = [&] {
      QVERIFY(activateTestWindow(assembly->window()));
      assembly->focusContent();
      QTRY_VERIFY(listing->hasFocus());
      if (ActionId(command) == ActionId::EditExportData) {
        QTRY_VERIFY(ListingViewTestAccess::settled(*listing));
        QTest::keyClick(listing, Qt::Key_Home);
        QTest::keyClick(listing, Qt::Key_End, Qt::ShiftModifier);
        QVERIFY(listing->byteSelection().has_value());
      }
      QVERIFY(bench.action(ActionId(command))->isEnabled());
      QTimer guard;
      guard.setSingleShot(true);
      connect(&guard, &QTimer::timeout, &guard, [] {
        if (auto *modal = QApplication::activeModalWidget())
          modal->close();
      });
      guard.start(OpenTimeoutMs);
      bench.action(ActionId(command))->trigger();
      QTRY_VERIFY(visibleDialog(name));
    };
    open();
    QPointer<QDialog> dialog = visibleDialog(name);
    QVERIFY(dialog);
    QCOMPARE(dialog->parentWidget(), assembly);
    QCOMPARE(dialog->windowModality(), Qt::NonModal);
    QVERIFY(!QApplication::activeModalWidget());
    QVERIFY(activateTestWindow(dialog));

    // Background keyboard input remains usable while browsing. The list is
    // a snapshot of its opening location, not tied to the new cursor.
    QVERIFY(activateTestWindow(assembly->window()));
    assembly->focusContent();
    QTRY_VERIFY(listing->hasFocus());
    const auto address = assembly->currentAddress();
    QTest::keyClick(listing, Qt::Key_Down);
    QTRY_VERIFY(assembly->currentAddress() != address);
    QVERIFY(dialog && dialog->isVisible());
    dock->setFloating(!floating);
    dock->raise();
    QTRY_COMPARE(dock->isFloating(), !floating);
    QTRY_VERIFY(assembly->isVisible());
    QVERIFY(dialog && dialog->isVisible());
    QTRY_COMPARE(dialog->windowHandle()->transientParent(),
                 assembly->window()->windowHandle());

    // Reopening replaces the same browser; Find reuses its existing field.
    open();
    QPointer<QDialog> replacement = visibleDialog(name);
    QVERIFY(replacement);
    if (ActionId(command) != ActionId::SearchInView) {
      QVERIFY(replacement != dialog);
      QTRY_VERIFY(!dialog);
    }
    QCOMPARE(assembly->findChildren<QDialog *>(name, Qt::FindDirectChildrenOnly)
                 .size(),
             1);
    dock->forceClose();
    QTRY_VERIFY(!replacement);
    bench.action(ActionId::ViewDisassembly)->trigger();
    QTRY_VERIFY(assembly->isVisible());
    open();
    dialog = visibleDialog(name);
    QVERIFY(dialog);
    bench.session.closeFile();
    if (sessionBound) {
      QTRY_VERIFY(!dialog);
    } else {
      QVERIFY(dialog && dialog->isVisible());
      dialog->reject();
      QTRY_VERIFY(!dialog);
    }
  }

  void auxiliaryChoosersStayInteractive_data() {
    QTest::addColumn<bool>("types");
    QTest::addColumn<bool>("floating");
    for (const bool types : {false, true})
      for (const bool floating : {false, true})
        QTest::newRow(
            qPrintable(QString(types ? "type-libraries" : "pathfinder") +
                       (floating ? "-floating" : "-docked")))
            << types << floating;
  }

  void auxiliaryChoosersStayInteractive() {
    QFETCH(bool, types);
    QFETCH(bool, floating);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "local-types.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench
        .action(types ? ActionId::ViewTypeLibraries : ActionId::ViewPathfinder)
        ->trigger();
    QWidget *source = types
                          ? static_cast<QWidget *>(
                                bench.window->findChild<TypeLibrariesView *>())
                          : bench.window->findChild<PathfinderView *>();
    QVERIFY(source);
    auto *dock = bench.dockFor(source);
    QVERIFY(dock);
    if (floating)
      dock->setFloating(true);
    QVERIFY(activateTestWindow(source->window()));
    auto *add = source->findChild<QToolButton *>(
        types ? QStringLiteral("typeLibrariesAdd")
              : QStringLiteral("pathfinderAdd"));
    QVERIFY(add);
    QTRY_VERIFY(add->isEnabled());
    QTest::mouseClick(add, Qt::LeftButton);
    QPointer<QDialog> dialog =
        visibleDialog(types ? QStringLiteral("addTypeLibraryDialog")
                            : QStringLiteral("pathfinderChooser"));
    QVERIFY(dialog);
    QCOMPARE(dialog->parentWidget(), source);
    QCOMPARE(dialog->windowModality(), Qt::NonModal);
    QVERIFY(!QApplication::activeModalWidget());
    QVERIFY(activateTestWindow(dialog));
    QVERIFY(activateTestWindow(bench.window.get()));
    bench.action(ActionId::ViewDisassembly)->trigger();
    auto *assembly = bench.window->disassembly();
    assembly->focusContent();
    QTRY_VERIFY(assembly->listing()->hasFocus());
    const auto before = assembly->currentAddress();
    QTest::keyClick(assembly->listing(), Qt::Key_Down);
    QTRY_VERIFY(assembly->currentAddress() != before);
    dock->setFloating(!floating);
    dock->raise();
    QTRY_COMPARE(dock->isFloating(), !floating);
    QTRY_VERIFY(source->isVisible());
    QVERIFY(dialog && dialog->isVisible());
    QTRY_COMPARE(dialog->windowHandle()->transientParent(),
                 source->window()->windowHandle());
    if (types) {
      bench.session.rename(Base, QStringLiteral("updated_while_choosing"));
      QTRY_VERIFY(!dialog);
      QTRY_VERIFY(add->isEnabled());
      QVERIFY(activateTestWindow(source->window()));
      QTest::mouseClick(add, Qt::LeftButton);
      dialog = visibleDialog(QStringLiteral("addTypeLibraryDialog"));
      QVERIFY(dialog);
    }
    // A revision arrives before the rename's write completion. Closing while
    // that write is still pending opens the unsaved-edits confirmation.
    QTRY_VERIFY(!bench.session.dirty());
    bench.session.closeFile();
    QTRY_VERIFY(!bench.session.loaded());
    QTRY_VERIFY(!dialog);
  }

  void jumpBrowserKeepsItsOpeningAddress_data() {
    QTest::addColumn<bool>("floating");
    QTest::newRow("docked") << false;
    QTest::newRow("floating") << true;
  }

  void jumpBrowserKeepsItsOpeningAddress() {
    QFETCH(bool, floating);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "classic-jumps.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    auto *dock = bench.dockFor(assembly);
    QVERIFY(dock);
    if (floating)
      dock->setFloating(true);
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentAddress(),
                 std::optional<Address>(Base + 0x140));
    QVERIFY(activateTestWindow(assembly->window()));
    assembly->focusContent();
    QTRY_VERIFY(assembly->listing()->hasFocus());
    bench.action(ActionId::JumpAnywhere)->trigger();
    QPointer<QDialog> dialog = visibleDialog("jumpDialog");
    QVERIFY(dialog);
    QVERIFY(activateTestWindow(dialog));
    auto *input = dialog->findChild<QLineEdit *>();
    QVERIFY(input);
    input->setText(QStringLiteral("here+0x23"));
    QVERIFY(activateTestWindow(assembly->window()));
    assembly->navigate(Base + 0x180);
    QTRY_COMPARE(assembly->currentAddress(),
                 std::optional<Address>(Base + 0x180));
    QVERIFY(activateTestWindow(dialog));
    input->setFocus();
    QTRY_VERIFY(input->hasFocus());
    QTest::keyClick(input, Qt::Key_Return);
    QTRY_VERIFY(!dialog);
    QTRY_COMPARE(assembly->currentAddress(),
                 std::optional<Address>(Base + 0x163));
  }

  void emptyListingOffersTheWorkbenchActionsUntilOpen() {
    QTemporaryDir directory;
    Workbench bench;
    auto *start = bench.window->disassembly()
                      ->listing()
                      ->viewport()
                      ->findChild<QWidget *>("workbenchStart");
    QVERIFY(start);
    QTRY_VERIFY(start->isVisible());
    QToolButton *shortcuts = nullptr;
    for (auto *button : start->findChildren<QToolButton *>())
      if (button->defaultAction() == bench.action(ActionId::OptionsShortcuts))
        shortcuts = button;
    QVERIFY(shortcuts && shortcuts->isVisible());
    QTest::mouseClick(shortcuts, Qt::LeftButton);
    QTRY_VERIFY(visibleDialog("shortcutsDialog"));
    visibleDialog("shortcutsDialog")->reject();
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "classic-jumps.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(start->isHidden());
  }

  void filterButtonAndKeysShareOneFilter() {
    QTemporaryDir directory;
    Workbench bench;
    auto *view = bench.functions();
    QVERIFY(view);
    auto *toggle = view->findChild<QToolButton *>("chooserFilterToggle");
    auto *field = view->findChild<QLineEdit *>("chooserFilter");
    QVERIFY(toggle && field && !toggle->isVisible());
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "classic-jumps.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(activateTestWindow(bench.window.get()));
    QTRY_VERIFY(toggle->isVisible());
    QVERIFY(!toggle->icon().isNull());
    QCOMPARE(toggle->accessibleName(), field->placeholderText());
    QTest::mouseClick(toggle, Qt::LeftButton);
    QTRY_VERIFY(field->hasFocus());
    QVERIFY(toggle->isChecked());
    field->setText(QStringLiteral("no_such_function_9817"));
    QTRY_COMPARE(view->model().filter(), field->text());
    QTRY_VERIFY(!view->model().total() && toggle->isVisible());
    QTest::mouseClick(toggle, Qt::LeftButton);
    QVERIFY(!field->isVisible() && field->text().isEmpty());
    QTRY_VERIFY(view->table()->hasFocus() && view->model().total());
    QTest::keyClick(view->table(), Qt::Key_F, Qt::ControlModifier);
    QTRY_VERIFY(field->isVisible() && toggle->isChecked());
    QTest::keyClick(field, Qt::Key_Escape);
    QVERIFY(!toggle->isChecked() && !field->isVisible());
    QVERIFY(view->table()->hasFocus());
    bench.action(ActionId::JumpSegment)->trigger();
    QTRY_VERIFY(visibleDialog("locationChooser"));
    auto *dialog = visibleDialog("locationChooser");
    QVERIFY(!dialog->findChild<QToolButton *>("chooserFilterToggle"));
    dialog->reject();
  }

  void commandPaletteReturnsToItsSource_data() {
    jumpBrowserKeepsItsOpeningAddress_data();
  }

  void commandPaletteReturnsToItsSource() {
    QFETCH(bool, floating);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "classic-jumps.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    auto *dock = bench.dockFor(assembly);
    QVERIFY(dock);
    if (floating)
      dock->setFloating(true);
    for (const bool accept : {false, true}) {
      QVERIFY(activateTestWindow(assembly->window()));
      assembly->focusContent();
      QTRY_VERIFY(assembly->listing()->hasFocus());
      QTRY_VERIFY(bench.action(ActionId::EditRepeatableComment)->isEnabled());
      bench.action(ActionId::OptionsPalette)->trigger();
      QPointer<QDialog> palette = visibleDialog("commandPalette");
      QVERIFY(palette);
      auto *commands = palette->findChild<QListWidget *>();
      QVERIFY(commands);
      const auto comments = commands->findItems(
          QStringLiteral("Enter comment..."), Qt::MatchExactly);
      QCOMPARE(comments.size(), 1);
      QCOMPARE(comments.front()->data(Qt::UserRole).toString(),
               QStringLiteral("EditRepeatableComment"));
      QCOMPARE(QApplication::activePopupWidget(), palette.data());
      QVERIFY(!QApplication::activeModalWidget());
      if (QGuiApplication::platformName() == QLatin1String("cocoa")) {
        // Cocoa popup panels retain their owner's native key window. Qt
        // routes that window's keys to the active popup's focused widget.
        QTRY_COMPARE(QGuiApplication::focusWindow(),
                     assembly->window()->windowHandle());
      } else {
        QVERIFY(activateTestWindow(palette));
        QTRY_COMPARE(QGuiApplication::focusWindow(), palette->windowHandle());
      }
      QPointer<QLineEdit> input = palette->findChild<QLineEdit *>();
      QVERIFY(input);
      QTRY_VERIFY(input && input->hasFocus());
      QVERIFY(QGuiApplication::focusWindow());
      QTest::keyClick(QGuiApplication::focusWindow(), 'a');
      QTRY_VERIFY2(input && input->text() == QStringLiteral("a"),
                   "The command palette must stay open and receive the key");
      input->setText(bench.action(ActionId::JumpAnywhere)->text().remove('&'));
      QSignalSpy operand(bench.action(ActionId::JumpOperand),
                         &QAction::triggered);
      QTest::keyClick(QGuiApplication::focusWindow(),
                      accept ? Qt::Key_Return : Qt::Key_Escape);
      QVERIFY(operand.isEmpty());
      QTRY_VERIFY(!palette);
      if (accept) {
        QTRY_VERIFY(visibleDialog("jumpDialog"));
        auto *jump = visibleDialog("jumpDialog");
        QCOMPARE(jump->parentWidget(), assembly);
        QCOMPARE(jump->windowHandle()->transientParent(),
                 assembly->window()->windowHandle());
        jump->reject();
      } else {
        QVERIFY(!visibleDialog("jumpDialog"));
      }
    }
  }

  void emptyCommandFiltersHaveNoActivatableRows() {
    Workbench bench;
    for (auto command :
         {ActionId::OptionsPalette, ActionId::OptionsShortcuts}) {
      const bool palette = command == ActionId::OptionsPalette;
      bench.action(command)->trigger();
      QPointer<QDialog> dialog =
          visibleDialog(palette ? "commandPalette" : "shortcutsDialog");
      QVERIFY(dialog);
      auto *field = dialog->findChild<QLineEdit *>();
      auto *list = dialog->findChild<QAbstractItemView *>();
      QVERIFY(field && list);
      auto *label = list->viewport()->findChild<QLabel *>();
      QVERIFY(label && label->property("emptyState").toBool());
      QVERIFY(!label->isVisible());
      field->setText(QStringLiteral("z_no_matching_command_9817"));
      QTRY_VERIFY(label->isVisible());
      QCOMPARE(label->text(), ChooserView::tr("No results"));
      QVERIFY(label->testAttribute(Qt::WA_TransparentForMouseEvents));
      if (palette) {
        QVERIFY(!list->currentIndex().isValid());
        QTest::keyClick(field, Qt::Key_Return);
        QVERIFY(dialog && dialog->isVisible());
      }
      field->clear();
      QTRY_VERIFY(!label->isVisible());
      if (palette)
        QVERIFY(list->currentIndex().isValid());
      dialog->reject();
    }
  }

  void paletteFindsSourceNamesAndKeysAndKeepsTypingFocus() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "classic-jumps.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *command = bench.action(ActionId::OptionsPalette);
    command->setText(QStringLiteral("Translated label"));
    command->trigger();
    QPointer<QDialog> dialog = visibleDialog("commandPalette");
    QVERIFY(dialog);
    auto *filter = dialog->findChild<QLineEdit *>();
    auto *list = dialog->findChild<QListWidget *>();
    auto *tip = dialog->findChild<QLabel *>("commandDescription");
    auto *count = dialog->findChild<QLabel *>("commandPosition");
    QVERIFY(filter && list && tip && count);
    QVERIFY(filter->isClearButtonEnabled());
    QTRY_VERIFY(filter->hasFocus());
    for (const auto &query :
         {QStringLiteral("palette   show"), QStringLiteral("Ctrl+Shift+P"),
          command->shortcut().toString(QKeySequence::NativeText)}) {
      filter->setText(query);
      QVERIFY(list->currentItem());
      QCOMPARE(list->currentItem()->data(Qt::UserRole).toString(),
               command->objectName());
      QCOMPARE(list->currentItem()->text(), command->text());
      QCOMPARE(tip->accessibleName(), command->statusTip());
    }
    filter->setText(QStringLiteral("view hex"));
    QVERIFY(list->currentItem());
    QCOMPARE(list->currentItem()->data(Qt::UserRole).toString(),
             bench.action(ActionId::ViewHex)->objectName());
    filter->clear();
    QVERIFY(list->count() > 1);
    QTest::keyClick(filter, Qt::Key_Down);
    QCOMPARE(list->currentRow(), 1);
    QCOMPARE(count->text(), QStringLiteral("2 / %1").arg(list->count()));
    QCOMPARE(tip->accessibleName(), list->currentItem()->statusTip());
    QVERIFY(filter->hasFocus());
    QTest::keyClick(filter, Qt::Key_Up);
    QCOMPARE(list->currentRow(), 0);
    QTest::keyClicks(filter, "help");
    QCOMPARE(filter->text(), QStringLiteral("help"));
    dialog->reject();
  }

  void commandPaletteUsesListSelection_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("dark") << true;
    QTest::newRow("light") << false;
  }

  void commandPaletteUsesListSelection() {
    QFETCH(bool, dark);
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    theme.apply();
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "command-palette.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.action(ActionId::OptionsPalette)->trigger();
    QPointer<QDialog> dialog = visibleDialog("commandPalette");
    QVERIFY(dialog);
    auto *commands = dialog->findChild<QListWidget *>();
    QVERIFY(commands && commands->currentIndex().isValid());
    const auto selectedFill = [commands] {
      const auto row = commands->visualRect(commands->currentIndex());
      const auto image = commands->viewport()->grab().toImage();
      // Sample the margin past the shortcut, not its glyphs.
      const QPoint point(row.right() - 4, row.center().y());
      return image.pixelColor(point * image.devicePixelRatio());
    };
    QCOMPARE(selectedFill(), theme.chrome("ListSelection"));
    QCOMPARE(commands->palette().highlightedText().color(),
             theme.chrome("ListSelectionText"));
    commands->setFocus();
    QTest::keyClick(commands, Qt::Key_Down);
    QCOMPARE(commands->currentRow(), 1);
    QCOMPARE(selectedFill(), theme.chrome("ListSelection"));
    QCOMPARE(qApp->palette().color(QPalette::Highlight),
             QColor(dark ? "#04395E" : "#0060C0"));
    dialog->reject();
  }

  void commandPaletteDropsFromTheCommandCenter() {
    // A click on the command center drops the palette from it, as in Visual
    // Studio Code; its key still opens it over the pane its commands act on.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "classic-jumps.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *center = bench.window->findChild<QAbstractButton *>(
        QStringLiteral("commandCenter"));
    if (!center)
      QSKIP("This window draws no command center.");
    auto *bar = center->parentWidget();
    auto *assembly = bench.window->disassembly();
    QVERIFY(activateTestWindow(assembly->window()));
    assembly->focusContent();
    QTRY_VERIFY(assembly->listing()->hasFocus());
    QTest::mouseClick(center, Qt::LeftButton);
    QPointer<QDialog> palette = visibleDialog("commandPalette");
    QVERIFY(palette);
    const QRect dropped = palette->geometry();
    QCOMPARE(dropped.top(), bar->mapToGlobal(QPoint(0, bar->height())).y());
    QVERIFY(dropped.width() >= center->width());
    // Centered under the field, unless that would leave the screen.
    const QRect area = center->screen()->availableGeometry();
    QCOMPARE(
        dropped.left(),
        std::clamp(center->mapToGlobal(QPoint(center->width() / 2, 0)).x() -
                       dropped.width() / 2,
                   area.left(),
                   std::max(area.left(), area.right() + 1 - dropped.width())));
    palette->reject();
    QTRY_VERIFY(!palette);
    QVERIFY(activateTestWindow(assembly->window()));
    assembly->focusContent();
    QTRY_VERIFY(assembly->listing()->hasFocus());
    bench.action(ActionId::OptionsPalette)->trigger();
    palette = visibleDialog("commandPalette");
    QVERIFY(palette);
    auto *pane = bench.dockFor(assembly)->widget();
    QCOMPARE(palette->geometry().center(),
             pane->mapToGlobal(pane->rect().center()));
    palette->reject();
    QTRY_VERIFY(!palette);
  }

  void selectedBytesExportWithIdasKey() {
    QFETCH(bool, hex);
    QFETCH(bool, floating);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "byte-export.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    QTRY_VERIFY(assembly->currentAddress().has_value());
    assembly->navigate(Base + 0x142);
    QTRY_COMPARE(assembly->currentAddress(),
                 std::optional<Address>(Base + 0x142));
    auto *hexView = bench.window->findChild<HexView *>();
    QWidget *pane = hex ? static_cast<QWidget *>(hexView) : assembly;
    QWidget *keys = hex ? static_cast<QWidget *>(hexView) : assembly->listing();
    auto *dock = bench.dockFor(pane);
    QVERIFY(dock);
    dock->open();
    dock->raise();
    if (floating)
      dock->setFloating(true);
    auto *owner = pane->window();
    owner->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(owner));
    keys->setFocus();
    QTRY_VERIFY(keys->hasFocus());
    QTRY_VERIFY(ListingViewTestAccess::settled(*assembly->listing()));
    if (hex) {
      hexView->setCurrent(Base + 0x142);
      QTest::keyClick(keys, Qt::Key_Right, Qt::ShiftModifier);
      QTest::keyClick(keys, Qt::Key_Right, Qt::ShiftModifier);
    } else {
      QTest::keyClick(keys, Qt::Key_Down, Qt::ShiftModifier);
      QTest::keyClick(keys, Qt::Key_Down, Qt::ShiftModifier);
      QTest::keyClick(keys, Qt::Key_End, Qt::ShiftModifier);
    }
    const auto expected =
        std::pair<Address, Address>{Base + 0x142, Base + 0x144};
    QCOMPARE(hex ? hexView->byteSelection()
                 : assembly->listing()->byteSelection(),
             std::optional(expected));
    bool seen = false;
    QTimer inspect;
    connect(&inspect, &QTimer::timeout, this, [&] {
      QPointer<ExportDataDialog> dialog = qobject_cast<ExportDataDialog *>(
          visibleDialog(QStringLiteral("exportDataDialog")));
      if (!dialog)
        return;
      auto *save = dialog->findChild<QPushButton *>("exportSave");
      if (!save->isEnabled())
        return;
      inspect.stop();
      const auto close = qScopeGuard([&] {
        if (dialog)
          dialog->reject();
      });
      seen = true;
      QCOMPARE(dialog->parentWidget()->window(), owner);
      auto *format = dialog->findChild<QComboBox *>("exportFormat");
      auto *preview = dialog->findChild<QPlainTextEdit *>("exportPreview");
      auto *copy = dialog->findChild<QPushButton *>("exportCopy");
      const QStringList expectedText{
          "020304", "02 03 04", "\"\\002\\003\\004\"",
          "unsigned char data[] = { 0x02, 0x03, 0x04 };",
          "unsigned char data[] = { 2, 3, 4 };"};
      for (int i = 0; i < expectedText.size(); ++i) {
        format->setCurrentIndex(i);
        QCOMPARE(preview->toPlainText(), expectedText[i]);
        QTest::mouseClick(copy, Qt::LeftButton);
        QCOMPARE(clipboardText(), expectedText[i]);
      }
      format->setCurrentIndex(5);
      QVERIFY(!copy->isEnabled());
      const QString target = directory.filePath("export.bin");
      QVERIFY(dialog->saveToFile(target));
      QCOMPARE(readAll(target), QByteArray::fromHex("020304"));
      const QString captures = qEnvironmentVariable("NEVERD_SHORTCUT_CAPTURES");
      if (!captures.isEmpty()) {
        QDir().mkpath(captures);
        QVERIFY(dialog->grab().save(
            captures + (hex ? "/export-hex.png" : "/export-listing.png")));
      }
      auto *buttons = dialog->findChild<QDialogButtonBox *>();
      QVERIFY(buttons);
      QVERIFY(!buttons->button(QDialogButtonBox::Close)
                   ->text()
                   .contains(QKeySequence(Qt::Key_Escape)
                                 .toString(QKeySequence::NativeText)));
      QTest::keyClick(dialog, Qt::Key_Escape);
      QVERIFY(!dialog->isVisible());
    });
    inspect.start(10);
    QTimer deadline;
    deadline.setSingleShot(true);
    connect(&deadline, &QTimer::timeout, this, [] {
      if (auto *dialog = visibleDialog())
        dialog->close();
    });
    deadline.start(OpenTimeoutMs);
    QTest::keyClick(keys, Qt::Key_E, Qt::ShiftModifier);
    QTRY_VERIFY(seen);
  }

  void byteExportsRejectHolesAndRetireStaleReads() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "export-ranges.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    ExportDataDialog dialog(bench.session, Base, Base + 8200,
                            bench.window.get());
    dialog.show();
    auto *save = dialog.findChild<QPushButton *>("exportSave");
    auto *start = dialog.findChild<QLineEdit *>("exportStart");
    auto *end = dialog.findChild<QLineEdit *>("exportEnd");
    auto *format = dialog.findChild<QComboBox *>("exportFormat");
    auto *status = dialog.findChild<QLabel *>("exportStatus");
    QTRY_VERIFY(save->isEnabled());
    format->setCurrentIndex(5);
    const QString path = directory.filePath("range.bin");
    QVERIFY(dialog.saveToFile(path));
    QByteArray expected;
    for (int i = 0; i <= 8200; ++i)
      expected.append(char(i & 15));
    QCOMPARE(readAll(path), expected);
    QVERIFY(status->text().contains("8201"));
    end->setText(hexAddress(
        Base + 9600)); // A missing final byte rejects the whole export.
    QVERIFY(!save->isEnabled());
    QTRY_VERIFY(status->text().contains("Cannot read"));
    QVERIFY(!dialog.saveToFile(path));
    QCOMPARE(readAll(path), expected);
    end->setText(QStringLiteral("0xffffffffffffffff"));
    QTRY_VERIFY(status->text().contains("at most"));
    start->setText(QStringLiteral("0xffffffffffffffff"));
    end->setText(QStringLiteral("0x0"));
    QTRY_VERIFY(status->text().contains("valid address range"));
    start->setText(hexAddress(Base));
    end->setText(hexAddress(Base + 15));
    QTRY_VERIFY(save->isEnabled());
    // A new input range immediately retires the previous complete bytes.
    end->setText(hexAddress(Base + 31));
    QVERIFY(!dialog.saveToFile(path));
    bench.session.closeFile();
    QTRY_VERIFY(!dialog.isVisible());
    QVERIFY(!dialog.saveToFile(path));
    QCOMPARE(readAll(path), expected);
  }

  void classicJumpChoosersSelectAndCancel_data() {
    QTest::addColumn<int>("key");
    QTest::addColumn<int>("kind");
    QTest::addColumn<QString>("filter");
    QTest::addColumn<quint64>("target");
    QTest::addColumn<bool>("dark");
    QTest::addColumn<bool>("floating");
    for (const bool dark : {true, false}) {
      for (const bool floating : {false, true}) {
        const QByteArray suffix = QByteArray(dark ? "-dark" : "-light") +
                                  (floating ? "-floating" : "-docked");
        QTest::newRow(QByteArray("entry" + suffix).constData())
            << int(Qt::Key_E) << int(ChooserKind::Exports)
            << QStringLiteral("start") << quint64(Base) << dark << floating;
        QTest::newRow(QByteArray("function" + suffix).constData())
            << int(Qt::Key_P) << int(ChooserKind::Functions)
            << QStringLiteral("function_18") << quint64(Base + 0x120) << dark
            << floating;
        QTest::newRow(QByteArray("name" + suffix).constData())
            << int(Qt::Key_L) << int(ChooserKind::Names)
            << QStringLiteral("function_0") << quint64(Base) << dark
            << floating;
        QTest::newRow(QByteArray("segment" + suffix).constData())
            << int(Qt::Key_S) << int(ChooserKind::Segments) << QString()
            << quint64(Base) << dark << floating;
      }
    }
  }

  void classicJumpChoosersSelectAndCancel() {
    QFETCH(int, key);
    QFETCH(int, kind);
    QFETCH(QString, filter);
    QFETCH(quint64, target);
    QFETCH(bool, dark);
    QFETCH(bool, floating);
    auto &theme = Theme::instance();
    const auto originalMode = theme.mode();
    const auto restore = qScopeGuard([&] { theme.setMode(originalMode); });
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    theme.apply();
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "classic-jumps.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    const Address original = Base + 0x140;
    QTRY_VERIFY(assembly->currentAddress().has_value());
    assembly->navigate(original);
    QTRY_COMPARE(assembly->currentAddress(), std::optional<Address>(original));
    if (floating) {
      auto *dock = bench.dockFor(assembly);
      QVERIFY(dock);
      dock->setFloating(true);
    }
    QWidget *owner = assembly->window();
    for (const bool accept : {false, true}) {
      owner->activateWindow();
      QVERIFY(QTest::qWaitForWindowExposed(owner));
      QTRY_VERIFY(owner->isActiveWindow());
      // A closed Wayland dialog returns native keyboard focus asynchronously.
      QTRY_COMPARE(QGuiApplication::focusWindow(), owner->windowHandle());
      assembly->focusContent();
      QTRY_VERIFY(assembly->listing()->hasFocus());
      bool sawDialog = false, typedFilter = false, timedOut = false;
      QTimer answer, deadline;
      deadline.setSingleShot(true);
      connect(&deadline, &QTimer::timeout, this, [&] {
        timedOut = true;
        qWarning() << "Chooser timeout; active window:"
                   << QApplication::activeWindow()
                   << "focus:" << QApplication::focusWidget();
        if (auto *dialog = visibleDialog())
          dialog->close();
      });
      connect(&answer, &QTimer::timeout, this, [&] {
        QPointer<QDialog> dialog = visibleDialog();
        if (!dialog || dialog->objectName() != "locationChooser")
          return;
        auto *view = dialog->findChild<ChooserView *>("locationChooserView");
        if (!view || view->model().loading() || !view->model().total())
          return;
        if (!dialog->isActiveWindow() ||
            QGuiApplication::focusWindow() != dialog->windowHandle() ||
            (!typedFilter && !view->table()->hasFocus()))
          return;
        if (accept && !filter.isEmpty() && !typedFilter) {
          typedFilter = true;
          QTest::keyClicks(view->table(), filter);
          return;
        }
        if (accept && !filter.isEmpty() && view->model().filter() != filter)
          return;
        answer.stop();
        auto closeOnFailure = qScopeGuard([dialog] {
          if (dialog)
            dialog->reject();
        });
        sawDialog = true;
        QCOMPARE(dialog->parentWidget()->window(), owner);
        QCOMPARE(int(view->model().kind()), kind);
        QVERIFY(dialog->windowTitle().contains("Jump"));
        QCOMPARE(assembly->currentAddress(), std::optional<Address>(original));
        if (accept) {
          view->table()->setCurrentIndex(view->model().index(0, 0));
          QCOMPARE(view->currentAddress(), std::optional<Address>(target));
          const QString captures =
              qEnvironmentVariable("NEVERD_SHORTCUT_CAPTURES");
          if (!captures.isEmpty() && kind == int(ChooserKind::Exports)) {
            QDir().mkpath(captures);
            QVERIFY(
                dialog->grab().save(captures + (dark ? "/entries-dark.png"
                                                     : "/entries-light.png")));
          }
          QTest::keyClick(view->table(), Qt::Key_Return);
        } else {
          QTest::keyClick(view->table(), Qt::Key_Escape);
        }
        closeOnFailure.dismiss();
      });
      answer.start(10);
      deadline.start(OpenTimeoutMs);
      QTest::keyClick(assembly->listing(), Qt::Key(key), Qt::ControlModifier);
      QTRY_VERIFY_WITH_TIMEOUT(sawDialog || timedOut, OpenTimeoutMs);
      deadline.stop();
      answer.stop();
      QVERIFY(!timedOut);
      QVERIFY(sawDialog);
      QTRY_COMPARE(assembly->currentAddress(),
                   std::optional<Address>(accept ? target : original));
    }
    // The chooser's jump participates in the usual Esc history.
    owner->activateWindow();
    QVERIFY(QTest::qWaitForWindowExposed(owner));
    QTRY_VERIFY(owner->isActiveWindow());
    QTRY_COMPARE(QGuiApplication::focusWindow(), owner->windowHandle());
    assembly->focusContent();
    QTest::keyClick(assembly->listing(), Qt::Key_Escape);
    QTRY_COMPARE(assembly->currentAddress(), std::optional<Address>(original));
  }

  void shortcutsCanBeFoundByKeyAndScope() {
    Workbench bench;
    bool inspected = false;
    QTimer answer;
    connect(&answer, &QTimer::timeout, this, [&] {
      QPointer<QDialog> dialog = visibleDialog();
      if (!dialog || dialog->objectName() != "shortcutsDialog")
        return;
      answer.stop();
      const auto close = qScopeGuard([dialog] {
        if (dialog)
          dialog->reject();
      });
      inspected = true;
      auto *filter = dialog->findChild<QLineEdit *>("shortcutsFilter");
      auto *tree = dialog->findChild<QTreeWidget *>("shortcutsList");
      QVERIFY(filter && tree);
      QVERIFY(tree->topLevelItemCount() > int(ActionId::Count));
      const auto entryKey =
          QKeySequence(Qt::CTRL | Qt::Key_E).toString(QKeySequence::NativeText);
      for (const auto &query : {entryKey, QStringLiteral("Ctrl+E")}) {
        filter->setText(query);
        QSet<QString> scopes;
        for (int row = 0; row < tree->topLevelItemCount(); ++row) {
          auto *item = tree->topLevelItem(row);
          if (!item->isHidden()) {
            QCOMPARE(item->text(1), entryKey);
            scopes.insert(item->text(2));
          }
        }
        QCOMPARE(scopes,
                 QSet<QString>({"Workbench", "Functions", "Local Types"}));
      }
      filter->setText(QStringLiteral("Functions Ctrl+E"));
      int scoped = 0;
      for (int row = 0; row < tree->topLevelItemCount(); ++row) {
        auto *item = tree->topLevelItem(row);
        if (!item->isHidden()) {
          QCOMPARE(item->text(2), QStringLiteral("Functions"));
          QCOMPARE(item->text(1), entryKey);
          ++scoped;
        }
      }
      QCOMPARE(scoped, 1);
      filter->setText(QStringLiteral("Exports"));
      bool foundUnassigned = false;
      for (int row = 0; row < tree->topLevelItemCount(); ++row) {
        auto *item = tree->topLevelItem(row);
        if (!item->isHidden() && item->text(0) == "Exports")
          foundUnassigned = item->text(1) == "Unassigned";
      }
      QVERIFY(foundUnassigned);
      for (const auto &query : {QStringLiteral(";"), QStringLiteral("/")}) {
        filter->setText(query);
        int matches = 0;
        for (int row = 0; row < tree->topLevelItemCount(); ++row) {
          auto *item = tree->topLevelItem(row);
          if (item->isHidden())
            continue;
          ++matches;
          QCOMPARE(item->data(0, Qt::UserRole).toString(),
                   QStringLiteral("EditRepeatableComment"));
          QCOMPARE(item->text(0), QStringLiteral("Enter comment..."));
          QCOMPARE(item->text(1), QStringLiteral(";, /"));
          QCOMPARE(item->text(2), QStringLiteral("Analysis views"));
        }
        QCOMPARE(matches, 1);
      }
      filter->clear();
      const QString captures = qEnvironmentVariable("NEVERD_SHORTCUT_CAPTURES");
      if (!captures.isEmpty()) {
        QDir().mkpath(captures);
        QVERIFY(dialog->grab().save(captures + "/shortcuts.png"));
      }
    });
    answer.start(10);
    bench.action(ActionId::OptionsShortcuts)->trigger();
    QTRY_VERIFY(inspected);
  }

  void aReferencesTypeLeavesTheAddressItsRoom() {
    // A cross reference's type is one letter, yet its column started as
    // wide as a line of text, and the address after it, which takes what
    // room is left, ended in an ellipsis.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "byte-export.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentAddress(),
                 std::optional<Address>(Base + 0x140));
    QVERIFY(activateTestWindow(assembly->window()));
    assembly->focusContent();
    bench.action(ActionId::JumpXrefsTo)->trigger();
    QPointer<QDialog> dialog;
    QTRY_VERIFY_WITH_TIMEOUT(
        (dialog = visibleDialog(QStringLiteral("referencesDialog"))) != nullptr,
        OpenTimeoutMs);
    const auto close = qScopeGuard([&dialog] {
      if (dialog)
        dialog->reject();
    });
    auto *view = dialog->findChild<ChooserView *>();
    QVERIFY(view);
    const QHeaderView *header = view->table()->header();
    QCOMPARE(header->count(), 4);
    // Direction, Type, Address, Location.
    QVERIFY2(header->sectionSize(1) <= header->sectionSize(0),
             qPrintable(QStringLiteral("type %1, direction %2")
                            .arg(header->sectionSize(1))
                            .arg(header->sectionSize(0))));
    QVERIFY2(header->sectionSize(3) > header->sectionSize(1),
             qPrintable(QStringLiteral("location %1, type %2")
                            .arg(header->sectionSize(3))
                            .arg(header->sectionSize(1))));
  }

  void theEncodingsLabelStandsBesideTheFirstEncoding() {
    // One field held every encoding's box, and the form centered its label
    // on that field's first lines: seven pixels below the box it names.
    // Measure code pages with the workbench's inset popup and delegate.
    Theme::instance().apply();
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "byte-export.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bool inspected = false;
    QTimer answer;
    connect(&answer, &QTimer::timeout, this, [&] {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!dialog)
        return;
      const QLabel *label = nullptr;
      for (const auto *candidate : dialog->findChildren<QLabel *>())
        if (candidate->text() == QLatin1String("Encodings:"))
          label = candidate;
      if (!label)
        return;
      answer.stop();
      const auto close = qScopeGuard([dialog] { dialog->reject(); });
      inspected = true;
      // The encodings' boxes: the dialog also holds one for code pages,
      // which it shows only where the engine reads any.
      QList<QCheckBox *> boxes;
      for (auto *box : dialog->findChildren<QCheckBox *>())
        if (box->isVisible() &&
            box->text() != QLatin1String("Detect common code pages"))
          boxes.append(box);
      QVERIFY(boxes.size() >= 2);
      const QCheckBox *first = boxes.first();
      for (const auto *box : boxes)
        if (box->mapTo(dialog, QPoint()).y() <
            first->mapTo(dialog, QPoint()).y())
          first = box;
      const auto middle = [dialog](const QWidget *widget) {
        return widget->mapTo(dialog, widget->rect().center()).y();
      };
      QVERIFY2(qAbs(middle(label) - middle(first)) <= 1,
               qPrintable(QStringLiteral("%1 beside %2")
                              .arg(middle(label))
                              .arg(middle(first))));
      // The boxes still start on one edge.
      for (const auto *box : boxes)
        QCOMPARE(box->mapTo(dialog, QPoint()).x(),
                 first->mapTo(dialog, QPoint()).x());
      auto *summary = dialog->findChild<QLabel *>("stringEncodingSummary");
      auto *units = dialog->findChild<QLabel *>("stringColumnExamples");
      auto *length = dialog->findChild<QSpinBox *>("stringMinimumLength");
      auto *detect = dialog->findChild<QCheckBox *>("stringCommonPages");
      auto *codePages = dialog->findChild<QComboBox *>("stringPreferredPage");
      auto *buttons = dialog->findChild<QDialogButtonBox *>();
      QVERIFY(summary && units && length && detect && codePages && buttons);
      auto *ok = buttons->button(QDialogButtonBox::Ok);
      QVERIFY(ok && ok->isEnabled());
      QVERIFY(units->isVisible());
      QVERIFY(units->text().contains("A = 1"));
      QVERIFY(units->text().contains(QStringLiteral("中 = 2")));
      QVERIFY(!length->accessibleDescription().isEmpty());
      length->setValue(length->maximum());
      dialog->resize(dialog->minimumWidth(), dialog->height());
      dialog->layout()->activate();
      QVERIFY(units->width() >= units->minimumSizeHint().width());
      QVERIFY(label->width() >= label->minimumSizeHint().width());
      if (codePages->isVisible()) {
        codePages->showPopup();
        auto *choices = codePages->view();
        const int available = choices->viewport()->width();
        const int needed = choices->sizeHintForColumn(0);
        codePages->hidePopup();
        QVERIFY2(available >= needed,
                 qPrintable(QStringLiteral("code pages need %1, have %2")
                                .arg(needed)
                                .arg(available)));
      }
      for (auto *box : boxes)
        box->setChecked(false);
      detect->setChecked(false);
      codePages->setCurrentIndex(0);
      QVERIFY(!ok->isEnabled());
      QVERIFY(summary->text().startsWith("Select an encoding"));
      QVERIFY(summary->toolTip().isEmpty());
      boxes.first()->setChecked(true);
      QVERIFY(ok->isEnabled());
      QVERIFY(summary->toolTip().contains(boxes.first()->text()));
      if (!codePages->isVisible())
        return;
      boxes.first()->setChecked(false);
      codePages->setCurrentIndex(1);
      QVERIFY(ok->isEnabled());
      QCOMPARE(summary->text(),
               QStringLiteral("Encodings: 0  ·  Code pages: 1"));
      QCOMPARE(summary->toolTip(), codePages->currentText());
      if (!detect->isVisible())
        return;
      codePages->setCurrentIndex(0);
      detect->setChecked(true);
      QVERIFY(ok->isEnabled());
      const auto pages = summary->toolTip().split(", ");
      const auto commonCount = summary->text();
      const int firstCommon = codePages->findText(pages.first());
      QVERIFY(firstCommon > 0);
      codePages->setCurrentIndex(firstCommon);
      QCOMPARE(summary->text(), commonCount);
      QCOMPARE(summary->toolTip().split(", ").count(pages.first()), 1);
    });
    answer.start(10);
    bench.action(ActionId::OptionsStrings)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(inspected, OpenTimeoutMs);
  }

  void toolWindowsLeaveReturnToTheirFields_data() {
    QTest::addColumn<int>("command");
    QTest::addColumn<QString>("name");
    QTest::addColumn<QString>("main");
    QTest::newRow("shortcuts")
        << int(ActionId::OptionsShortcuts) << "shortcutsDialog" << "Close";
    QTest::newRow("connections")
        << int(ActionId::ViewConnections) << "connectionsDialog" << "Connect";
  }

  void toolWindowsLeaveReturnToTheirFields() {
    // Each took its first push button for a default by Qt's choice: Return
    // in the shortcut filter closed the list, and Return in the server path
    // of MCP connections pressed "Enable sharing".
    QFETCH(int, command);
    QFETCH(QString, name);
    QFETCH(QString, main);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "byte-export.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bool inspected = false;
    QTimer answer;
    connect(&answer, &QTimer::timeout, this, [&] {
      QPointer<QDialog> dialog = visibleDialog();
      // Until the window is the active one a key belongs to the workbench
      // behind it, where Return is a code view's "Jump to operand".
      if (!dialog || dialog->objectName() != name || !dialog->isActiveWindow())
        return;
      answer.stop();
      const auto close = qScopeGuard([dialog] {
        if (dialog)
          dialog->reject();
      });
      inspected = true;
      const auto texts = [dialog] {
        QStringList all;
        for (const auto *button : dialog->findChildren<QPushButton *>())
          all.append(button->text());
        return all;
      };
      const QStringList before = texts();
      const auto fields = dialog->findChildren<QLineEdit *>();
      QVERIFY(!fields.isEmpty());
      for (QLineEdit *field : fields) {
        if (!field->isVisible() || !field->isEnabled())
          continue;
        field->setFocus();
        QTest::keyClick(field, Qt::Key_Return);
        QVERIFY(dialog && dialog->isVisible());
        // "Enable sharing" would read "Disable sharing" once pressed.
        QCOMPARE(texts(), before);
      }
      if (name == QLatin1String("connectionsDialog")) {
        // Return in a field of the server row connects, as its button does:
        // arguments that are no list are refused where both can be seen.
        QLineEdit *arguments = nullptr;
        for (QLineEdit *field : fields)
          if (field->text() == QLatin1String("[]"))
            arguments = field;
        QVERIFY(arguments);
        arguments->setText(QStringLiteral("{"));
        arguments->setFocus();
        QTest::keyClick(arguments, Qt::Key_Return);
        bool refused = false;
        for (const auto *label : dialog->findChildren<QLabel *>())
          refused = refused || label->text().contains("JSON array");
        QVERIFY(refused);
        QCOMPARE(texts(), before);
        // The catalog's tabs end and the result's title begins a gutter
        // apart; on the hairline alone the title read as a fourth tab.
        const auto *tabs = dialog->findChild<QTabBar *>();
        const QLabel *title = nullptr;
        for (const auto *label : dialog->findChildren<QLabel *>())
          if (label->text() == QLatin1String("Result"))
            title = label;
        QVERIFY(tabs && title);
        QCOMPARE(title->mapTo(dialog, QPoint()).x() -
                     (tabs->mapTo(dialog, QPoint()).x() + tabs->width()),
                 ::neverd::limits::gui::kPaneGutter);
      }
      // No button is the default.  One wears the accent all the same: the
      // window's main action, so that no window is left in one color.
      QStringList accented;
      for (const auto *button : dialog->findChildren<QPushButton *>()) {
        QVERIFY2(!button->isDefault() && !button->autoDefault(),
                 qPrintable(button->text()));
        if (button->property("mainAction").toBool())
          accented.append(button->text());
      }
      QCOMPARE(accented, QStringList{main});
    });
    answer.start(10);
    bench.action(ActionId(command))->trigger();
    QTRY_VERIFY(inspected);
  }

  void objectInspectorHasNoPagerWithoutATable() {
    ObjectInspectorView view(QString::fromLocal8Bit(TEST_WORKER));
    auto *previous = view.findChild<QPushButton *>("objectPreviousPage");
    auto *next = view.findChild<QPushButton *>("objectNextPage");
    auto *status = view.findChild<QLabel *>("objectStatus");
    QVERIFY(previous && next && status);
    view.show();
    QTRY_VERIFY(status->isVisible() && !status->text().isEmpty());
    QVERIFY(!previous->isVisible() && !next->isVisible());
  }

  void commandButtonsExposeTheirKeys_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("dark") << true;
    QTest::newRow("light") << false;
  }

  void commandButtonsExposeTheirKeys() {
    QFETCH(bool, dark);
    auto &theme = Theme::instance();
    const auto originalMode = theme.mode();
    const auto restore = qScopeGuard([&] { theme.setMode(originalMode); });
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    theme.apply();
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "local-types.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    const QString captures = qEnvironmentVariable("NEVERD_SHORTCUT_CAPTURES");
    if (!captures.isEmpty())
      QDir().mkpath(captures);
    const auto inspect = [&](ActionId action, const QStringList &names,
                             const QList<QKeySequence> &keys,
                             const QString &capture) {
      bench.action(action)->trigger();
      if (action == ActionId::ViewLocalTypes) {
        auto *list = bench.window->findChild<QTreeView *>("localTypesList");
        QVERIFY(list);
        QTRY_COMPARE(list->model()->rowCount(), 3);
      }
      for (int i = 0; i < names.size(); ++i) {
        auto *button = bench.window->findChild<QToolButton *>(names[i]);
        QVERIFY2(button, qPrintable(names[i]));
        QCOMPARE(button->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);
        QCOMPARE(button->text(), keys[i].toString(QKeySequence::NativeText));
        QVERIFY(!button->accessibleName().isEmpty());
      }
      if (!captures.isEmpty()) {
        QTest::qWait(30);
        QVERIFY(bench.window->grab().save(captures + '/' + capture +
                                          (dark ? "-dark.png" : "-light.png")));
      }
    };
    inspect(ActionId::ViewLocalTypes,
            {"localTypesAdd", "localTypesEdit", "localTypesDelete"},
            {LocalTypesView::commandKey(TypesCommand::Add),
             LocalTypesView::commandKey(TypesCommand::Edit),
             LocalTypesView::commandKey(TypesCommand::Delete)},
            "local-types");
    auto *back = bench.window->findChild<QToolButton *>("localTypesBack");
    QVERIFY(back);
    QCOMPARE(back->toolButtonStyle(), Qt::ToolButtonIconOnly);
    QVERIFY(!back->accessibleName().isEmpty());
    inspect(ActionId::ViewTypeLibraries,
            {"typeLibrariesAdd", "typeLibrariesRemove"},
            {QKeySequence(Qt::Key_Insert), QKeySequence(QKeySequence::Delete)},
            "type-libraries");
    inspect(ActionId::ViewPathfinder,
            {"pathfinderRemove", "pathfinderUp", "pathfinderDown"},
            {QKeySequence(QKeySequence::Delete),
             QKeySequence(Qt::ALT | Qt::Key_Up),
             QKeySequence(Qt::ALT | Qt::Key_Down)},
            "pathfinder");
    // Insert belongs to different lists. The two adjacent buttons should
    // name their actions rather than showing two identical shortcut hints.
    const auto insert =
        QKeySequence(Qt::Key_Insert).toString(QKeySequence::NativeText);
    for (const auto &[name, label] :
         {std::pair{"pathfinderAdd", PathfinderView::tr("Add a waypoint")},
          std::pair{"pathfinderExclude",
                    PathfinderView::tr("Exclude a function")}}) {
      auto *button =
          bench.window->findChild<QToolButton *>(QLatin1String(name));
      QVERIFY(button);
      QCOMPARE(button->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);
      QCOMPARE(button->text(), label);
      QVERIFY(button->toolTip().contains(insert));
      QVERIFY(button->accessibleName().contains(label));
    }
    bench.window->disassembly()->focusContent();
    bench.action(ActionId::SearchInView)->trigger();
    auto *find = bench.window->findChild<FindInViewDialog *>();
    QVERIFY(find);
    // The dialog opens before it names the view it searches, and has the
    // room for what it shows once it does.
    QVERIFY(find->layout());
    QVERIFY2(find->width() >= find->layout()->totalMinimumSize().width(),
             qPrintable(QStringLiteral("%1 for %2")
                            .arg(find->width())
                            .arg(find->layout()->totalMinimumSize().width())));
    for (const auto &[name, key] :
         {std::pair{"findInViewPrevious", QKeySequence(Qt::SHIFT | Qt::Key_F3)},
          std::pair{"findInViewNext", QKeySequence(Qt::Key_F3)}}) {
      auto *button = find->findChild<QPushButton *>(QLatin1String(name));
      QVERIFY(button);
      QVERIFY(button->text().contains(key.toString(QKeySequence::NativeText)));
    }
    if (!captures.isEmpty())
      QVERIFY(find->grab().save(captures +
                                (dark ? "/find-dark.png" : "/find-light.png")));
    auto *close = find->findChild<QPushButton *>("findInViewClose");
    QVERIFY(close);
    QCOMPARE(close->text(), QStringLiteral("Close"));
    QTest::keyClick(close, Qt::Key_Escape);
    QVERIFY(!find->isVisible());
    DeclareTypesDialog declarations(
        QStringLiteral("c"), QStringLiteral("struct Example { int Value; };"),
        {}, bench.window.get());
    declarations.show();
    auto *declare = declarations.findChild<QPushButton *>("declare");
    QVERIFY(declare);
    QVERIFY(declare->text().contains(QKeySequence(Qt::CTRL | Qt::Key_Return)
                                         .toString(QKeySequence::NativeText)));
    if (!captures.isEmpty())
      QVERIFY(declarations.grab().save(
          captures + (dark ? "/declare-dark.png" : "/declare-light.png")));
  }

  void viewSearchLiteralMatchingHasSharedCaseAndWordRules() {
    ViewSearchQuery query{QStringLiteral("v7")};
    QCOMPARE(query.matches(u"v7 + v7 + v70 + V7"),
             QVector<int>({0, 5, 10, 16}));
    query.WholeWords = true;
    QCOMPARE(query.matches(u"v7 + v7 + v70 + V7"), QVector<int>({0, 5, 16}));
    query.Case = Qt::CaseSensitive;
    QCOMPARE(query.matches(u"v7 + v7 + v70 + V7"), QVector<int>({0, 5}));
    query.Text = QStringLiteral("if (");
    query.WholeWords = false;
    QCOMPARE(query.matches(u"if (a) { if (b) {} }"), QVector<int>({0, 9}));
    query.Text.clear();
    QVERIFY(query.matches(u"anything").isEmpty());
    query.Text = QString::fromUtf8("\xe4\xb8\xad\xe6\x96\x87");
    QCOMPARE(query.matches(u"// \u4e2d\u6587 + \u4e2d\u6587"),
             QVector<int>({3, 8}));
  }

  void viewSearchWholeWordsRecognizesSupplementaryCharacters() {
    const ViewSearchQuery query{QStringLiteral("v7"), Qt::CaseSensitive, true};
    // Supplementary letters and combining marks remain part of a word on
    // either side of a match. Emoji still delimit words.
    QCOMPARE(query.matches(u"\U00010400v7 v7\U00010400 v7"),
             QVector<int>({10}));
    QCOMPARE(query.matches(u"\U0001D165v7 v7\U0001D165 v7"),
             QVector<int>({10}));
    QCOMPARE(query.matches(u"\U0001F600v7 v7\U0001F600 v7"),
             QVector<int>({2, 5, 10}));
  }

  void findInViewSearchesPseudocode_data() {
    QTest::addColumn<QString>("representation");
    QTest::newRow("pseudocode") << QStringLiteral("source");
    QTest::newRow("llvm-c") << QStringLiteral("llvmc");
  }

  void findInViewSearchesPseudocode() {
    QFETCH(QString, representation);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "local-references.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench
        .action(representation == "llvmc" ? ActionId::ViewLLVMC
                                          : ActionId::ViewPseudocode)
        ->trigger();
    auto *view = bench.codeView(representation);
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(code->complete());
    const QString original = code->allText();
    const int first = original.indexOf("return v7 + v7") + 7;
    QVERIFY(first > 7);
    code->setCursorLine(code->lineCount() - 2);
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    const auto address = assembly->currentAddress();
    const auto version = code->documentVersion();
    QSignalSpy locations(code, &CodeText::locationChanged);
    // Exercise the real shortcut and origin capture, not a direct search call.
    QTest::keyClick(code, Qt::Key_F, Qt::ControlModifier);
    auto *dialog = bench.window->findChild<FindInViewDialog *>();
    QVERIFY(dialog);
    auto *input = dialog->findChild<QLineEdit *>("findInViewText");
    auto *status = dialog->findChild<QLabel *>("findInViewStatus");
    QTRY_VERIFY(input->hasFocus());
    input->setText("v7");
    QTRY_COMPARE(code->searchSelection().first, first);
    QCOMPARE(code->selectedText(), QStringLiteral("v7"));
    const auto firstStatus = status->text();
    QVERIFY(firstStatus.contains(" of "));
    // Two matches on the same current row, then wrap around to the prelude.
    QTest::keyClick(input, Qt::Key_Return);
    QCOMPARE(code->searchSelection().first, first + 5);
    QTest::keyClick(input, Qt::Key_Return);
    QCOMPARE(code->searchSelection().first, int(original.indexOf("v7")));
    QTest::keyClick(input, Qt::Key_Return, Qt::ShiftModifier);
    QCOMPARE(code->searchSelection().first, first + 5);
    QTest::keyClick(input, Qt::Key_F3, Qt::ShiftModifier);
    QCOMPARE(code->searchSelection().first, first);
    QTest::keyClick(input, Qt::Key_F3);
    QCOMPARE(code->searchSelection().first, first + 5);
    // The same keys work after returning focus to the originating pane,
    // overriding the workbench's Shift+F3 chooser shortcut only during Find.
    bench.window->activateWindow();
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    QTest::keyClick(code, Qt::Key_F3, Qt::ShiftModifier);
    QCOMPARE(code->searchSelection().first, first);
    QTest::keyClick(code, Qt::Key_F3);
    QCOMPARE(code->searchSelection().first, first + 5);
    dialog->activateWindow();
    input->setFocus();
    QTRY_VERIFY(input->hasFocus());
    QTest::keyClick(input, Qt::Key_F, Qt::ControlModifier);
    QCOMPARE(input->selectedText(), input->text());
    // Live Unicode matching searches comments too, and selects exact text.
    input->setText(QString::fromUtf8("\xe4\xb8\xad\xe6\x96\x87"));
    QTRY_COMPARE(status->text(), QStringLiteral("1 of 2"));
    QCOMPARE(code->selectedText(), input->text());
    input->clear();
    QTRY_COMPARE(status->text(), QStringLiteral("Enter text to find"));
    input->setText("not_present_in_this_function");
    QTRY_COMPARE(status->text(), QStringLiteral("No matches"));
    QCOMPARE(code->documentVersion(), version);
    QCOMPARE(assembly->currentAddress(), address);
    QVERIFY(locations.isEmpty());
    QPointer<FindInViewDialog> retired = dialog;
    QTest::keyClick(input, Qt::Key_Escape);
    QTRY_VERIFY(!retired);
    QVERIFY(!bench.window->findChild<FindInViewDialog *>());
  }

  void bracketUnderTheCursorPairsWithItsPartner() {
    // As in Hex-Rays, the bracket the cursor is on pairs with its partner,
    // nested or lines away, while one of a string or comment, or the one
    // before the cursor, pairs with nothing.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "code-brackets.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *code = bench.codeView("source")->text();
    QTRY_VERIFY(code->complete());
    const QStringList source = code->allText().split(QLatin1Char('\n'));
    QCOMPARE(code->lineCount(), source.size());
    // Put the cursor on the first match after a line, as Find does.
    const auto pairOf =
        [&](int line,
            const QString &text) -> std::optional<std::pair<int, int>> {
      code->setCursorLine(line);
      if (!code->findText(text, true))
        return std::pair{-1, -1};
      const auto pair = code->bracketPair();
      if (!pair)
        return std::nullopt;
      if (pair->line != code->cursorLine() ||
          pair->column != code->cursorColumn())
        return std::pair{-2, -2};
      return std::pair{pair->partnerLine, pair->partnerColumn};
    };
    using Place = std::optional<std::pair<int, int>>;
    QCOMPARE(pairOf(0, QStringLiteral("(int32_t")),
             Place(std::pair{1, int(source[1].indexOf(QLatin1Char(')')))}));
    QCOMPARE(pairOf(0, QStringLiteral("{")), Place(std::pair{8, 0}));
    QCOMPARE(pairOf(7, QStringLiteral("}")),
             Place(std::pair{1, int(source[1].size()) - 1}));
    QCOMPARE(pairOf(2, QStringLiteral("{v0")),
             Place(std::pair{3, int(source[3].lastIndexOf(QLatin1Char('}')))}));
    QCOMPARE(
        pairOf(4, QStringLiteral("[(")),
        Place(std::pair{5, int(source[5].indexOf(QStringLiteral("1)]"))) + 2}));
    QCOMPARE(
        pairOf(4, QStringLiteral("(v0 &")),
        Place(std::pair{5, int(source[5].indexOf(QStringLiteral("1)]"))) + 1}));
    QCOMPARE(pairOf(1, QStringLiteral("(v0]")), Place());
    QCOMPARE(pairOf(4, QStringLiteral(") */")), Place());
    QCOMPARE(pairOf(4, QStringLiteral("v1[0]); /*")), Place());
    QCOMPARE(pairOf(4, QStringLiteral("; /*")), Place());
    code->viewport()->grab();
    // A folded block keeps its braces in view, around its summary.
    code->setCursorLine(4);
    QVERIFY(code->setCurrentBlockFolded(true));
    QCOMPARE(code->lineCount(), source.size() - 1);
    QCOMPARE(pairOf(3, QStringLiteral("{")), Place(std::pair{5, 2}));
    code->viewport()->grab();
  }

  void findInViewUnfoldsHiddenMatchesAndHonorsOptions() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "code-folding.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *code = bench.codeView("source")->text();
    QTRY_VERIFY(code->complete());
    code->setCursorLine(1);
    QVERIFY(code->setCurrentBlockFolded(true));
    QCOMPARE(code->lineCount(), 3);
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    bench.action(ActionId::SearchInView)->trigger();
    auto *dialog = bench.window->findChild<FindInViewDialog *>();
    QVERIFY(dialog);
    auto *input = dialog->findChild<QLineEdit *>("findInViewText");
    auto *status = dialog->findChild<QLabel *>("findInViewStatus");
    auto *caseSensitive = dialog->findChild<QCheckBox *>("findInViewCase");
    auto *words = dialog->findChild<QCheckBox *>("findInViewWords");
    auto *wrap = dialog->findChild<QCheckBox *>("findInViewWrap");
    auto *relax = dialog->findChild<QToolButton *>("findInViewRelax");
    auto *previous = dialog->findChild<QPushButton *>("findInViewPrevious");
    auto *close = dialog->findChild<QPushButton *>("findInViewClose");
    QVERIFY(relax && previous && close);
    QVERIFY(!relax->isVisible());
    dialog->resize(dialog->minimumWidth(), dialog->height());
    dialog->layout()->activate();
    const auto buttonRow = previous->geometry();
    input->setText("--v7");
    QTRY_COMPARE(status->text(), QStringLiteral("1 of 1"));
    QCOMPARE(code->lineCount(), 19);
    QCOMPARE(code->selectedText(), QStringLiteral("--v7"));
    QCOMPARE(code->commentTarget()->value("line").toInt(), 5);
    wrap->setChecked(false);
    QTest::keyClick(input, Qt::Key_Return);
    QCOMPARE(status->text(), QStringLiteral("End of search range"));
    dialog->layout()->activate();
    QCOMPARE(previous->geometry(), buttonRow);
    QVERIFY(previous->width() >= previous->minimumSizeHint().width());
    QVERIFY(status->width() >= status->minimumSizeHint().width());
    QTest::keyClick(input, Qt::Key_Return, Qt::ShiftModifier);
    QCOMPARE(status->text(), QStringLiteral("Start of search range"));
    wrap->setChecked(true);
    input->setText("V7");
    QTRY_VERIFY(status->text().contains(" of "));
    caseSensitive->setChecked(true);
    QCOMPARE(status->text(), QStringLiteral("No matches"));
    input->setText("int32");
    QTRY_VERIFY(status->text().contains(" of "));
    words->setChecked(true);
    QCOMPARE(status->text(), QStringLiteral("No matches"));
    // Broaden a failed search without clearing the query or changing wrap.
    wrap->setChecked(false);
    QVERIFY(relax->isVisible());
    QVERIFY(!relax->icon().isNull());
    dialog->layout()->activate();
    QCOMPARE(previous->geometry(), buttonRow);
    relax->setFocus(Qt::TabFocusReason);
    QTest::keyClick(relax, Qt::Key_Return);
    QVERIFY(!caseSensitive->isChecked());
    QVERIFY(!words->isChecked());
    QVERIFY(!wrap->isChecked());
    QCOMPARE(input->text(), QStringLiteral("int32"));
    QVERIFY(input->hasFocus());
    QVERIFY(!relax->isVisible());
    QVERIFY(status->text() != QStringLiteral("No matches"));
    wrap->setChecked(true);
    input->setText("missing_term_exclusive_to_this_test");
    QTRY_COMPARE(status->text(), QStringLiteral("No matches"));
    QVERIFY(!relax->isVisible());
    words->setChecked(true);
    QVERIFY(relax->isVisible());
    input->clear();
    QVERIFY(!relax->isVisible());
    QCOMPARE(status->text(), QStringLiteral("Enter text to find"));
    // Metacharacters are literals, not regular expressions.
    words->setChecked(false);
    input->setText("if (");
    QTRY_COMPARE(status->text(), QStringLiteral("1 of 1"));
    QCOMPARE(code->selectedText(), QStringLiteral("if ("));
    close->setFocus(Qt::TabFocusReason);
    QTest::keyClick(close, Qt::Key_Return);
    QVERIFY(!dialog->isVisible());
  }

  void findInViewFollowsOnlyItsOwnSourceDocument() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "tab-sync-paged.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView("source");
    auto *code = view->text();
    QTRY_VERIFY(code->complete());
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    bench.action(ActionId::SearchInView)->trigger();
    auto *dialog = bench.window->findChild<FindInViewDialog *>();
    QVERIFY(dialog);
    auto *input = dialog->findChild<QLineEdit *>("findInViewText");
    auto *status = dialog->findChild<QLabel *>("findInViewStatus");
    // The hit is on the third page, beyond the first loaded source batch.
    input->setText("code line 550");
    QTRY_COMPARE(status->text(), QStringLiteral("1 of 1"));
    QCOMPARE(code->selectedText(), input->text());
    const auto assemblyAddress = bench.window->disassembly()->currentAddress();
    // An independent pane loading a different function cannot retarget Find.
    CodeView other(bench.session, "source");
    other.show();
    other.showFunction(Base);
    QTRY_VERIFY(other.text()->complete());
    const auto otherSelection = other.text()->searchSelection();
    QTest::keyClick(input, Qt::Key_Return);
    QCOMPARE(other.text()->searchSelection(), otherSelection);
    QCOMPARE(code->function(), std::optional<Address>(Base + 0x140));
    // Retire the old complete snapshot immediately when this pane reloads.
    view->showFunction(Base + 0x180);
    QVERIFY(code->loading());
    QCOMPARE(status->text(), QStringLiteral("Waiting for source…"));
    QVERIFY(!dialog->findChild<QPushButton *>("findInViewNext")->isEnabled());
    input->setText("code line 551");
    QTRY_VERIFY(code->complete());
    QTRY_COMPARE(status->text(), QStringLiteral("1 of 1"));
    QCOMPARE(code->selectedText(), input->text());
    QCOMPARE(code->function(), std::optional<Address>(Base + 0x180));
    QCOMPARE(bench.window->disassembly()->currentAddress(), assemblyAddress);
    dialog->reject();
  }

  void findInViewSearchesLargeSourceWithoutReanalysis() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "pseudocode-large.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QTRY_VERIFY(bench.window->disassembly()->currentFunction().has_value());
    bench.action(ActionId::ViewLLVMC)->trigger();
    auto *code = bench.codeView("llvmc")->text();
    // Loading is outside the search measurement; allow the complete fixture
    // to arrive even when other native tests are using the same machine.
    QTRY_VERIFY_WITH_TIMEOUT(code->complete(), NativeOpenTimeoutMs);
    QVERIFY(code->allText().contains("code line 19999"));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    const auto version = code->documentVersion();
    bench.action(ActionId::SearchInView)->trigger();
    auto *dialog = bench.window->findChild<FindInViewDialog *>();
    QVERIFY(dialog);
    auto *input = dialog->findChild<QLineEdit *>("findInViewText");
    auto *status = dialog->findChild<QLabel *>("findInViewStatus");
    QElapsedTimer latency;
    latency.start();
    input->setText("code line");
    QTRY_VERIFY(status->text().endsWith(" of 20000"));
    qInfo() << "20,000-match search including input debounce ms:"
            << latency.elapsed();
    input->setText("code line 19999");
    // Enter flushes the debounce, selecting a new query's first hit once.
    QTest::keyClick(input, Qt::Key_Return);
    QCOMPARE(status->text(), QStringLiteral("1 of 1"));
    QCOMPARE(code->selectedText(), input->text());
    QCOMPARE(code->documentVersion(), version);
    dialog->reject();
  }

  void findInViewOnOptionalNativeInput() {
    const auto worker = qEnvironmentVariable("NEVERD_FIND_WORKER");
    const auto input = qEnvironmentVariable("NEVERD_FIND_INPUT");
    const auto name = qEnvironmentVariable("NEVERD_FIND_TARGET");
    if (worker.isEmpty() || input.isEmpty() || name.isEmpty())
      QSKIP("Set NEVERD_FIND_WORKER, NEVERD_FIND_INPUT and NEVERD_FIND_TARGET");
    QTemporaryDir directory;
    const auto path = directory.filePath(QFileInfo(input).fileName());
    QVERIFY(QFile::copy(input, path));
    const auto pdb = qEnvironmentVariable("NEVERD_FIND_PDB");
    if (!pdb.isEmpty())
      QVERIFY(QFile::copy(pdb, directory.filePath(QFileInfo(pdb).fileName())));
    Session session(worker);
    LoadOptions options;
    options.analysis = false;
    session.open(path, options);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), NativeOpenTimeoutMs);
    std::optional<Address> function;
    session.read("resolve", {{"query", name}}, this,
                 [&](const QJsonObject &reply) {
                   function = addressValue(reply.value("address"));
                 });
    QTRY_VERIFY_WITH_TIMEOUT(function.has_value(), NativeOpenTimeoutMs);
    CodeView view(session, "source");
    view.resize(1000, 800);
    view.show();
    view.showFunction(*function);
    auto *code = view.text();
    QTRY_VERIFY_WITH_TIMEOUT(code->complete(), NativeOpenTimeoutMs);
    const QString term =
        qEnvironmentVariable("NEVERD_FIND_TEXT", "__readgsqword");
    QVERIFY(code->allText().contains(term));
    const auto version = code->documentVersion();
    QSignalSpy locations(code, &CodeText::locationChanged);
    FindInViewDialog dialog(&view);
    dialog.setAttribute(Qt::WA_DeleteOnClose, false);
    dialog.search(code, nullptr);
    auto *edit = dialog.findChild<QLineEdit *>("findInViewText");
    auto *status = dialog.findChild<QLabel *>("findInViewStatus");
    QElapsedTimer latency;
    latency.start();
    edit->setText(term);
    QTRY_VERIFY(status->text().contains(" of "));
    qInfo() << "Native source search including input debounce ms:"
            << latency.elapsed();
    QCOMPARE(code->selectedText(), term);
    QTest::keyClick(edit, Qt::Key_F3);
    QCOMPARE(code->selectedText(), term);
    QCOMPARE(code->documentVersion(), version);
    QVERIFY(locations.isEmpty());
    const auto capture = qEnvironmentVariable("NEVERD_FIND_CAPTURE");
    if (!capture.isEmpty()) {
      QVERIFY(view.grab().save(capture + "/source.png"));
      QVERIFY(dialog.grab().save(capture + "/find-dialog.png"));
    }
    dialog.reject();
  }

  void findInViewSurvivesTargetDestruction_data() {
    QTest::addColumn<bool>("source");
    QTest::addColumn<bool>("pending");
    QTest::newRow("source-idle") << true << false;
    QTest::newRow("source-pending") << true << true;
    QTest::newRow("listing-idle") << false << false;
    QTest::newRow("listing-pending") << false << true;
  }

  void findInViewSurvivesTargetDestruction() {
    QFETCH(bool, source);
    QFETCH(bool, pending);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "code-folding.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    QWidget *target = assembly->listing();
    if (source) {
      bench.action(ActionId::ViewPseudocode)->trigger();
      auto *code = bench.codeView("source")->text();
      QTRY_VERIFY(code->complete());
      target = code;
    }
    target->setFocus();
    QTRY_VERIFY(target->hasFocus());
    bench.action(ActionId::SearchInView)->trigger();
    QPointer<FindInViewDialog> dialog =
        bench.window->findChild<FindInViewDialog *>();
    QVERIFY(dialog);
    if (pending)
      dialog->findChild<QLineEdit *>("findInViewText")->setText("return");
    // A pane can disappear without closing its modeless search first.
    // Exercise direct owner teardown, including a pending debounce callback.
    bench.window.reset();
    QVERIFY(!dialog);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents();
  }

  void findInViewSearchesAssemblyAddressesAndRetargets() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "code-folding.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    // Fix the document generation for the navigation checks below. A separate
    // refresh phase then exercises invalidation at an exact request boundary.
    QTRY_COMPARE_WITH_TIMEOUT(
        bench.session.background().value("state").toString(),
        QStringLiteral("ready"), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *code = bench.codeView("source")->text();
    QTRY_VERIFY(code->complete());
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    bench.action(ActionId::SearchInView)->trigger();
    auto *dialog = bench.window->findChild<FindInViewDialog *>();
    QVERIFY(dialog);
    auto *input = dialog->findChild<QLineEdit *>("findInViewText");
    input->setText("--v7");
    QTRY_COMPARE(code->selectedText(), QStringLiteral("--v7"));
    const auto sourceSelection = code->searchSelection();
    const auto version = code->documentVersion();
    bench.window->activateWindow();
    auto *listing = assembly->listing();
    listing->setFocus();
    QTRY_VERIFY(listing->hasFocus());
    QTRY_VERIFY(listing->searchReady());
    QTest::keyClick(listing, Qt::Key_F, Qt::ControlModifier);
    QCOMPARE(bench.window->findChildren<FindInViewDialog *>().size(), 1);
    QVERIFY(dialog->findChild<QLabel *>("findInViewScope")
                ->text()
                .startsWith("Disassembly:"));
    const QString text = listing->searchText();
    const int firstColon = text.indexOf(':');
    QVERIFY(firstColon >= 0);
    const QString address = text.mid(firstColon + 1, 16);
    QVERIFY(address.contains(QRegularExpression("^[0-9A-Fa-f]{16}$")));
    input->setText(address);
    auto *status = dialog->findChild<QLabel *>("findInViewStatus");
    QTRY_VERIFY(status->text().contains(" of "));
    QCOMPARE(listing->selectedText(), address);
    const auto first = listing->searchSelection();
    QTest::keyClick(input, Qt::Key_Return);
    QVERIFY(listing->searchSelection() != first || text.count(address) == 1);
    QCOMPARE(code->searchSelection(), sourceSelection);
    QCOMPARE(code->documentVersion(), version);
    listing->refresh();
    QVERIFY(!listing->searchReady());
    QCOMPARE(status->text(), QStringLiteral("No searchable text available"));
    QVERIFY(!dialog->findChild<QPushButton *>("findInViewNext")->isEnabled());
    QTRY_VERIFY(listing->searchReady());
    QTRY_VERIFY(
        dialog->findChild<QPushButton *>("findInViewNext")->isEnabled());
    QTest::keyClick(input, Qt::Key_Return);
    QCOMPARE(listing->selectedText(), address);
    QPointer<FindInViewDialog> retired = dialog;
    bench.action(ActionId::FileClose)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.loaded(), OpenTimeoutMs);
    QTRY_VERIFY(!retired);
  }

  void sourceExportWaitsForItsOwnCompleteDocument_data() {
    QTest::addColumn<QString>("fixture");
    QTest::addColumn<bool>("failure");
    QTest::newRow("delayed-new-function") << "source-export.bin" << false;
    QTest::newRow("preparation-failed") << "source-export-fail.bin" << true;
    QTest::newRow("all-pages") << "source-cache-budget.bin" << false;
  }

  void sourceExportWaitsForItsOwnCompleteDocument() {
    QFETCH(QString, fixture);
    QFETCH(bool, failure);
    QTemporaryDir directory;
    const auto path = writeFixture(directory, fixture);
    const auto destination = directory.filePath(QStringLiteral("export.c"));
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(bench.window->disassembly()->currentFunction(),
                              std::optional<Address>(Base), OpenTimeoutMs);
    bench.action(ActionId::ViewPseudocode)->trigger();
    CodeView *code = nullptr;
    QTRY_VERIFY((code = bench.codeView(QStringLiteral("source"))));
    QTRY_VERIFY_WITH_TIMEOUT(code->text()->complete(), NativeOpenTimeoutMs);
    QVERIFY(code->text()->allText().contains(QStringLiteral("function_0")));
    bench.action(ActionId::ViewDisassembly)->trigger();
    auto *origin = bench.window->disassembly();
    origin->focusContent();
    origin->navigate(Base + 16);
    QTRY_COMPARE(origin->currentItem(), std::optional<Address>(Base + 16));
    // A failed export must preserve the existing destination.
    if (failure) {
      QFile existing(destination);
      QVERIFY(existing.open(QIODevice::WriteOnly));
      existing.write("previous export");
    }
    const bool native =
        QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    const auto restore = qScopeGuard([native] {
      QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, native);
    });
    bool accepted = false;
    QTimer files;
    connect(&files, &QTimer::timeout, &files, [&] {
      if (auto *dialog =
              qobject_cast<QFileDialog *>(QApplication::activeModalWidget())) {
        accepted = true;
        dialog->setOption(QFileDialog::DontConfirmOverwrite);
        dialog->selectFile(destination);
        if (auto *name =
                dialog->findChild<QLineEdit *>(QStringLiteral("fileNameEdit")))
          name->setText(destination);
        static_cast<QDialog *>(dialog)->accept();
      } else if (auto *box = qobject_cast<QMessageBox *>(
                     QApplication::activeModalWidget()))
        box->button(QMessageBox::Yes)->click();
    });
    files.start(10);
    bench.action(ActionId::FileExportPseudocode)->trigger();
    files.stop();
    QVERIFY(accepted);
    // Moving the pane while the export runs must not change its target.
    origin->navigate(Base + 32);
    if (failure) {
      QTest::qWait(500);
      QCOMPARE(readAll(destination), QByteArray("previous export"));
    } else {
      QTRY_VERIFY_WITH_TIMEOUT(readAll(destination).contains("function_1"),
                               NativeOpenTimeoutMs);
      QVERIFY(!readAll(destination).contains("function_0"));
      QVERIFY(readAll(destination).contains("return value;"));
      if (fixture == QLatin1String("source-cache-budget.bin"))
        QVERIFY(readAll(destination).size() > 4 * 1024 * 1024);
    }
  }

  void sourceExportWritesTheSupportFilesItsNoteNames() {
    // C that calls into NeverD's C support library names its files; the
    // export writes them beside the source, as the engine hands them out.
    QTemporaryDir directory;
    const auto path =
        writeFixture(directory, QStringLiteral("pseudocode-support.bin"));
    const auto destination = directory.filePath(QStringLiteral("export.c"));
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(bench.window->disassembly()->currentFunction(),
                              std::optional<Address>(Base), OpenTimeoutMs);
    bench.action(ActionId::ViewPseudocode)->trigger();
    CodeView *code = nullptr;
    QTRY_VERIFY((code = bench.codeView(QStringLiteral("source"))));
    QTRY_VERIFY_WITH_TIMEOUT(code->text()->complete(), NativeOpenTimeoutMs);
    QVERIFY(code->text()->allText().contains(QStringLiteral("neverd.support")));
    const bool native =
        QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    const auto restore = qScopeGuard([native] {
      QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, native);
    });
    bool accepted = false;
    QTimer files;
    connect(&files, &QTimer::timeout, &files, [&] {
      if (auto *dialog =
              qobject_cast<QFileDialog *>(QApplication::activeModalWidget())) {
        accepted = true;
        dialog->selectFile(destination);
        if (auto *name =
                dialog->findChild<QLineEdit *>(QStringLiteral("fileNameEdit")))
          name->setText(destination);
        static_cast<QDialog *>(dialog)->accept();
      }
    });
    files.start(10);
    bench.action(ActionId::FileExportPseudocode)->trigger();
    files.stop();
    QVERIFY(accepted);
    QTRY_VERIFY_WITH_TIMEOUT(readAll(destination).contains("neverd_go_end"),
                             NativeOpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(
        readAll(directory.filePath(QStringLiteral("neverd_go.c"))),
        QByteArray("/* fixture neverd_go.c */\n"), NativeOpenTimeoutMs);
    QCOMPARE(readAll(directory.filePath(QStringLiteral("neverd_go.h"))),
             QByteArray("/* fixture neverd_go.h */\n"));
  }

  void searchResultsClearOnFailureCloseAndProjectSwitch() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("search-first.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    const auto search = [&](const QString &pattern) {
      QTimer input;
      connect(&input, &QTimer::timeout, &input, [&] {
        if (auto *dialog = qobject_cast<QInputDialog *>(
                QApplication::activeModalWidget())) {
          dialog->setTextValue(pattern);
          dialog->accept();
        }
      });
      input.start(5);
      bench.action(ActionId::SearchText)->trigger();
    };
    const auto results = [&]() -> ChooserView * {
      for (auto *view : bench.window->findChildren<ChooserView *>())
        if (view->model().kind() == ChooserKind::SearchResults)
          return view;
      return nullptr;
    };
    search(QStringLiteral("string 42"));
    QTRY_VERIFY_WITH_TIMEOUT(results() && results()->model().total() > 0,
                             OpenTimeoutMs);
    search(QStringLiteral("does-not-exist"));
    QTRY_COMPARE(results()->model().total(), 0);
    search(QStringLiteral("string 7"));
    QTRY_VERIFY(results()->model().total() > 0);
    // Closing a dock can detach it from the main window's QObject tree.
    const QPointer<ChooserView> view = results();
    bench.session.closeFile();
    QTRY_VERIFY(!bench.session.loaded());
    QVERIFY(view);
    QVERIFY(!view->isVisible());
    QCOMPARE(view->model().total(), 0);
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("search-second.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(view);
    QVERIFY(!view->isVisible());
    QCOMPARE(view->model().total(), 0);
  }

  void searchBeforeTheListingHasACursorKeepsItsResults() {
    // A search started while the listing still waited for its first rows
    // dropped its results when those rows placed the cursor, taking that for
    // a move away from the search.
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("search-first.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *listing = bench.window->disassembly()->listing();
    QTRY_VERIFY_WITH_TIMEOUT(listing->cursorLine() && !listing->jumpPending(),
                             OpenTimeoutMs);
    const auto results = [&]() -> ChooserView * {
      for (auto *view : bench.window->findChildren<ChooserView *>())
        if (view->model().kind() == ChooserKind::SearchResults)
          return view;
      return nullptr;
    };
    // The listing as a file just opened shows it, with no cursor yet.
    listing->clear();
    QVERIFY(!listing->currentAddress());
    QTimer input;
    connect(&input, &QTimer::timeout, &input, [&] {
      if (auto *dialog =
              qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) {
        dialog->setTextValue(QStringLiteral("string 42"));
        dialog->accept();
      }
    });
    input.start(5);
    bench.action(ActionId::SearchText)->trigger();
    input.stop();
    // Its first rows, and with them the cursor, arrive before the search
    // answers.
    ListingView::Line line;
    line.item = line.address = Base;
    line.itemSize = 1;
    line.kind = QStringLiteral("insn");
    ListingViewTestAccess::showOnly(*listing, line, 0);
    QCOMPARE(listing->currentItem(), std::optional<Address>(Base));
    QTRY_VERIFY_WITH_TIMEOUT(results() && results()->model().total() > 0,
                             OpenTimeoutMs);
  }

  void aListingJumpFetchesEarlierRowsWhenScrolledUp() {
    using Access = ListingViewTestAccess;
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("chooser-refresh.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.analysisComplete(), OpenTimeoutMs);
    auto *listing = bench.window->disassembly()->listing();
    QTRY_VERIFY_WITH_TIMEOUT(Access::settled(*listing), OpenTimeoutMs);
    std::optional<bool> fetchingAtJump;
    std::pair<Address, int> first{};
    connect(listing, &ListingView::jumpSettled, this, [&] {
      fetchingAtJump = Access::fetchingBefore(*listing);
      if (Access::rows(*listing))
        first = Access::first(*listing);
    });
    const auto target = Base + 0x600;
    listing->jumpTo(target);
    QTRY_VERIFY_WITH_TIMEOUT(fetchingAtJump.has_value(), OpenTimeoutMs);
    QCOMPARE(listing->currentAddress(), std::optional<Address>(target));
    QVERIFY(first.first > Base && first.first < target);
    QVERIFY(!*fetchingAtJump);
    Access::scroll(*listing, -Access::rows(*listing));
    QTRY_VERIFY_WITH_TIMEOUT(Access::settled(*listing) &&
                                 Access::first(*listing).first < first.first,
                             OpenTimeoutMs);
    QCOMPARE(listing->currentAddress(), std::optional<Address>(target));
  }

  void searchDuringAJumpStartsWhereTheJumpLands() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("search-jump.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    const auto results = [&]() -> ChooserView * {
      for (auto *view : bench.window->findChildren<ChooserView *>())
        if (view->model().kind() == ChooserKind::SearchResults)
          return view;
      return nullptr;
    };
    QTimer input;
    connect(&input, &QTimer::timeout, &input, [&] {
      if (auto *dialog =
              qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) {
        dialog->setTextValue(QStringLiteral("string 42"));
        dialog->accept();
      }
    });
    input.start(5);
    bench.action(ActionId::SearchText)->trigger();
    input.stop();
    QTRY_VERIFY_WITH_TIMEOUT(results() && results()->model().total() > 0,
                             OpenTimeoutMs);
    auto *listing = bench.window->disassembly()->listing();
    QTRY_VERIFY_WITH_TIMEOUT(!listing->jumpPending(), OpenTimeoutMs);
    // The listing answers this jump before the search: the search starts
    // where the jump lands, and the landing does not drop its reply.
    // Request the asynchronous path explicitly; current prefetched rows can
    // otherwise satisfy ordinary navigation without a pending jump.
    listing->jumpTo(Base + 3);
    QVERIFY(listing->jumpPending());
    bench.action(ActionId::SearchNextText)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(results()->model().total() > 0, OpenTimeoutMs);
    // From the old cursor at the first match, Next would skip that match.
    QCOMPARE(results()->model().addressAt(0),
             std::optional<Address>(Base + 42));
  }

  void sortingLongStringsKeepsTheTableWithinTheTransportBudget() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("strings-preview.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.action(ActionId::ViewStrings)->trigger();
    ChooserView *strings = nullptr;
    for (auto *view : bench.window->findChildren<ChooserView *>())
      if (view->model().kind() == ChooserKind::Strings)
        strings = view;
    QVERIFY(strings);
    strings->model().sort(1, Qt::DescendingOrder);
    QTRY_COMPARE_WITH_TIMEOUT(strings->model().total(), 4, NativeOpenTimeoutMs);
    QTRY_VERIFY(strings->model().addressAt(0).has_value());
    const auto first = strings->model().rowObject(0);
    QVERIFY(first.value("length").toInt() > 3 * 1024 * 1024);
    QVERIFY(first.value("text_truncated").toBool());
    QVERIFY(first.value("text").toString().size() <= 400);
    QCOMPARE(strings->model().addressAt(0), std::optional<Address>(Base + 3));
  }

  void newDisassemblyWindowKeepsIndependentCursorAndHistory() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("new-window.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *origin = bench.window->disassembly();
    origin->navigate(Base + 8);
    origin->focusContent();
    QTRY_COMPARE(origin->currentItem(), std::optional<Address>(Base + 8));
    QTRY_COMPARE(origin->operandTarget(), std::optional<Address>(Base));
    bench.window->activateWindow();
    QTest::keyClick(origin->listing(), Qt::Key_Return, Qt::AltModifier);
    QTRY_COMPARE(bench.window->findChildren<DisassemblyView *>().size(), 2);
    auto *second = bench.window->disassembly();
    QVERIFY(second != origin);
    QTRY_COMPARE(second->currentItem(), std::optional<Address>(Base));
    QCOMPARE(origin->currentItem(), std::optional<Address>(Base + 8));
    bench.action(ActionId::JumpNextFunction)->trigger();
    QTRY_COMPARE(second->currentItem(), std::optional<Address>(Base + 16));
    QCOMPARE(origin->currentItem(), std::optional<Address>(Base + 8));
    bench.action(ActionId::JumpBack)->trigger();
    QTRY_COMPARE(second->currentItem(), std::optional<Address>(Base));
    QCOMPARE(origin->currentItem(), std::optional<Address>(Base + 8));
    bench.session.closeFile();
    QTRY_VERIFY(!bench.session.loaded());
    QVERIFY(!origin->currentItem());
    QVERIFY(!second->currentItem());
  }

  void recoveredDatabaseStaysDirtyAcrossReopenUntilSaved() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("recovery.bin"));
    const auto database = directory.filePath(QStringLiteral("recovery.nddb"));
    {
      Workbench bench;
      bench.window->openFile(path);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      bench.session.setComment(Base, QStringLiteral("packed"));
      QTRY_VERIFY(bench.session.dirty());
      bench.session.save();
      QTRY_VERIFY(!bench.session.dirty());
      QSignalSpy saved(&bench.session, &Session::databaseSaved);
      bench.session.packDatabase(database);
      QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, OpenTimeoutMs);
      QVERIFY(saved.first().first().toBool());
    }
    QString error;
    const auto working = ProjectDatabase::unpack(
        database, ProjectDatabase::workingDirectory(database), &error);
    QVERIFY2(!working.isEmpty(), qPrintable(error));
    const auto historyPath =
        working + QStringLiteral(".neverd/local/history.json");
    const auto beforeHistory =
        QJsonDocument::fromJson(readAll(historyPath)).object();
    QVERIFY(!beforeHistory.isEmpty());
    const auto before = beforeHistory.value("state").toObject();
    auto after = before;
    const QJsonArray notes{
        QJsonObject{{"addr", hexAddress(Base)}, {"text", "recovered newest"}}};
    after["annotations"] = notes;
    auto afterHistory = beforeHistory;
    afterHistory["state"] = after;
    afterHistory["cursor"] = 1;
    afterHistory["commands"] =
        QJsonArray{QJsonObject{{"kind", "annotation"},
                               {"address", hexAddress(Base)},
                               {"before", "packed"},
                               {"after", "recovered newest"}}};
    const QJsonObject journal{
        {"schema_version", 1},
        {"source_sha256", beforeHistory.value("source_sha256")},
        {"before", before},
        {"after", after},
        {"before_history", beforeHistory},
        {"after_history", afterHistory}};
    QFile pending(working + QStringLiteral(".neverd/local/journal.json"));
    QVERIFY(pending.open(QIODevice::WriteOnly));
    pending.write(QJsonDocument(journal).toJson());
    pending.close();
    {
      Workbench bench;
      bench.window->openFile(database);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      QCOMPARE(commentAt(bench, Base), QStringLiteral("recovered newest"));
      QVERIFY(bench.session.databaseOutOfDate());
      QVERIFY(bench.session.dirty());
      // Simulate a second interruption after the worker consumed its journal.
      QVERIFY(!QFileInfo::exists(pending.fileName()));
    }
    Workbench bench;
    bench.window->openFile(database);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QCOMPARE(commentAt(bench, Base), QStringLiteral("recovered newest"));
    QVERIFY(bench.session.databaseOutOfDate());
    QString question;
    QTimer answer;
    connect(&answer, &QTimer::timeout, &answer, [&] {
      if (auto *box =
              qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
        question = box->text();
        box->button(QMessageBox::Cancel)->click();
      }
    });
    answer.start(5);
    bench.session.closeFile();
    QTRY_VERIFY(!question.isEmpty());
    QVERIFY(bench.session.loaded());
    answer.stop();
    bench.session.save();
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.dirty(), OpenTimeoutMs);
    bench.session.closeFile();
    QTRY_VERIFY(!bench.session.loaded());
    bench.window->openFile(database);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(!bench.session.databaseOutOfDate());
    QCOMPARE(commentAt(bench, Base), QStringLiteral("recovered newest"));
  }

  void nestedPseudocodeBlocksFoldWithoutMovingAssembly_data() {
    QTest::addColumn<QString>("representation");
    QTest::newRow("pseudocode") << QStringLiteral("source");
    QTest::newRow("explicit-c") << QStringLiteral("c");
    QTest::newRow("llvm-c") << QStringLiteral("llvmc");
  }

  void nestedPseudocodeBlocksFoldWithoutMovingAssembly() {
    QFETCH(QString, representation);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    // An explicit C view is offered beside another language only.
    bench.window->openFile(
        writeFixture(directory, representation == QLatin1String("c")
                                    ? QStringLiteral("code-folding-cpp.bin")
                                    : QStringLiteral("code-folding.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench
        .action(representation == QLatin1String("llvmc")
                    ? ActionId::ViewLLVMC
                    : ActionId::ViewPseudocode)
        ->trigger();
    auto *view = bench.codeView(representation == QLatin1String("llvmc")
                                    ? QStringLiteral("llvmc")
                                    : QStringLiteral("source"));
    QVERIFY(view);
    view->setRepresentation(representation);
    QCOMPARE(view->representation(), representation);
    auto *code = view->text();
    QTRY_VERIFY(settled(code) && code->lineCount() == 19);
    const QString original = code->allText();
    QVERIFY(activateTestWindow(bench.window.get()));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    assembly->navigate(Base + 0x180);
    QTRY_COMPARE(assembly->currentItem(), std::optional<Address>(Base + 0x180));

    // The while arrow uses the fixed line-number gutter, without selecting
    // code or changing assembly. Its parent retains the child's fold state.
    code->setCursorLine(4);
    const QFontMetricsF metrics(Theme::instance().codeFont());
    const int height = int(std::ceil(metrics.lineSpacing()));
    const QPoint arrow(int(6 + 4.25 * metrics.horizontalAdvance('M')),
                       (4 - code->verticalScrollBar()->value()) * height +
                           height / 2);
    QSignalSpy locations(code, &CodeText::locationChanged);
    QTest::mouseClick(code->viewport(), Qt::LeftButton, Qt::NoModifier, arrow);
    QCOMPARE(code->lineCount(), 18);
    QVERIFY(locations.isEmpty());
    // The header stays visible: finding its text or clicking past the end of
    // its row neither expands the block nor offers a fold control there.
    code->setCursorLine(1);
    QVERIFY(code->findText(QStringLiteral("while (v7)"), true));
    QCOMPARE(code->lineCount(), 18);
    const QPoint pastHeader(code->viewport()->width() - 4, arrow.y());
    QTest::mouseMove(code->viewport(), arrow);
    QTRY_COMPARE(code->viewport()->cursor().shape(), Qt::PointingHandCursor);
    QTest::mouseMove(code->viewport(), pastHeader);
    QTRY_COMPARE(code->viewport()->cursor().shape(), Qt::IBeamCursor);
    QTest::mouseClick(code->viewport(), Qt::LeftButton, Qt::NoModifier,
                      pastHeader);
    QCOMPARE(code->lineCount(), 18);
    code->setCursorLine(3);
    QTest::keyClick(code, Qt::Key_BracketLeft,
                    Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(code->lineCount(), 16);
    QTest::keyClick(code, Qt::Key_BracketRight,
                    Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(code->lineCount(), 18);
    QCOMPARE(assembly->currentItem(), std::optional<Address>(Base + 0x180));

    // Folding restored the cursor to the if header; search starts below it.
    code->setCursorLine(1);
    QVERIFY(code->findText(QStringLiteral("v7 = v0"), true));
    const auto target = code->renameTarget();
    QVERIFY(target);
    const auto references = code->localReferences(*target);
    const auto hidden =
        std::find_if(references.cbegin(), references.cend(),
                     [](const auto &ref) { return ref.line == 5; });
    QVERIFY(hidden != references.cend());
    code->setCursorLine(1);
    QVERIFY(code->setCurrentBlockFolded(true));
    QCOMPARE(code->lineCount(), 3);
    QVERIFY(
        !code->currentAddress()); // The body cannot supply a header address.
    QTest::keyClick(code, Qt::Key_Home, Qt::ControlModifier);
    QTest::keyClick(code, Qt::Key_End, Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(code->selectedText(), original);
    QCOMPARE(code->allText(), original);
    code->setCursorLine(1);
    QVERIFY(code->findText(QStringLiteral("--v7"), true));
    QCOMPARE(code->lineCount(), 19);
    QVERIFY(code->commentTarget());
    QCOMPARE(code->commentTarget()->value("line").toInt(), 5);
    code->setCursorLine(1);
    QVERIFY(code->setCurrentBlockFolded(true));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    QVERIFY(code->selectLocalReference(*target, *hidden));
    QCOMPARE(code->lineCount(), 19);
    QCOMPARE(code->selectedText(), QStringLiteral("v7"));
    QVERIFY(code->commentTarget());
    QCOMPARE(code->commentTarget()->value("line").toInt(), 5);
    // Selecting a mapped reference moves the source cursor and its
    // synchronized assembly, independently of unfolding the reference.
    QCOMPARE(code->currentAddress(), std::optional<Address>(Base + 0x142));
    QTRY_COMPARE(assembly->currentItem(), std::optional<Address>(Base + 0x142));

    // A refresh preserves folds, and explicit instruction navigation expands
    // all blocks hiding its mapped original row.
    code->setCursorLine(3);
    QVERIFY(code->setCurrentBlockFolded(true));
    code->load(Base + 0x140, representation);
    QTRY_VERIFY(settled(code) && code->lineCount() == 16);
    code->selectAddress(Base + 0x142);
    QCOMPARE(code->lineCount(), 19);
    QCOMPARE(code->currentAddress(), std::optional<Address>(Base + 0x142));
    QVERIFY(code->commentTarget());
    QCOMPARE(code->commentTarget()->value("line").toInt(), 5);
  }

  void localVariableReferencesStayInTheirCodeWindow_data() {
    QTest::addColumn<QString>("representation");
    QTest::addColumn<bool>("renamed");
    QTest::addColumn<bool>("floating");
    QTest::addColumn<QString>("finish");
    for (const bool floating : {false, true}) {
      const auto suffix = floating ? "-floating" : "-docked";
      QTest::newRow(qPrintable(QStringLiteral("pseudocode") + suffix))
          << QStringLiteral("source") << false << floating
          << QStringLiteral("ok");
      QTest::newRow(qPrintable(QStringLiteral("explicit-c") + suffix))
          << QStringLiteral("c") << false << floating
          << QStringLiteral("enter");
      QTest::newRow(qPrintable(QStringLiteral("llvm-c") + suffix))
          << QStringLiteral("llvmc") << false << floating
          << QStringLiteral("double");
      QTest::newRow(qPrintable(QStringLiteral("renamed-local") + suffix))
          << QStringLiteral("source") << true << floating
          << QStringLiteral("escape");
    }
  }

  void localVariableReferencesStayInTheirCodeWindow() {
    QFETCH(QString, representation);
    QFETCH(bool, renamed);
    QFETCH(bool, floating);
    QFETCH(QString, finish);
    Theme::instance().apply();
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, representation == QLatin1String("c")
                                    ? QStringLiteral("local-references-cpp.bin")
                                    : QStringLiteral("local-references.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench
        .action(representation == QLatin1String("llvmc")
                    ? ActionId::ViewLLVMC
                    : ActionId::ViewPseudocode)
        ->trigger();
    auto *view = bench.codeView(representation == QLatin1String("llvmc")
                                    ? QStringLiteral("llvmc")
                                    : QStringLiteral("source"));
    QVERIFY(view);
    view->setRepresentation(representation);
    QCOMPARE(view->representation(), representation);
    auto *code = view->text();
    QTRY_VERIFY(settled(code) && code->allText().contains("return v7 + v7"));
    if (floating) {
      auto *dock = bench.dockFor(view);
      QVERIFY(dock);
      dock->setFloating(true);
      QTRY_VERIFY(dock->isFloating());
    }
    view->window()->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(view->window()));
    for (auto *button : view->findChildren<QToolButton *>())
      if (button->toolTip().startsWith(QStringLiteral("Keep this function")))
        button->setChecked(true);
    QVERIFY(view->locked());
    assembly->navigate(Base + 0x180);
    QTRY_COMPARE(assembly->currentItem(), std::optional<Address>(Base + 0x180));
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x180));
    QVERIFY(code->findText(QStringLiteral("v7 = 0"), true));
    if (renamed) {
      const auto target = code->renameTarget();
      QVERIFY(target);
      auto edit = *target;
      edit["address"] = hexAddress(Base + 0x140);
      edit["representation"] = representation;
      edit["kind"] = "name";
      edit["name"] = "counter";
      bench.session.editCode(edit, bench.session.epoch());
      QTRY_VERIFY(settled(code) &&
                  code->allText().contains("return counter + counter"));
    }
    const auto name =
        renamed ? QStringLiteral("counter") : QStringLiteral("v7");
    // Search continues below the cursor, which is on the earlier match.
    code->setCursorLine(0);
    QVERIFY(code->findText(name + QStringLiteral(" = 0"), true));
    const auto target = code->renameTarget();
    QVERIFY(target);
    QCOMPARE(target->value("kind").toString(), QStringLiteral("local"));
    const auto references = code->localReferences(*target);
    // The complete function spans three pages. Its similarly named v70,
    // Box::v7 member, strings and comments are not this local's occurrences.
    QCOMPARE(references.size(), 5);
    QCOMPARE(references[0].line, 3);
    QCOMPARE(references[1].line, 9);
    QVERIFY(references[1].text.contains(QStringLiteral("中文")));
    QCOMPARE(references[2].line, 550);
    QCOMPARE(references[2].column, 2);
    QCOMPARE(references[3].line, 700);
    QCOMPARE(references[4].line, 700);
    QVERIFY(references[3].column < references[4].column);
    code->setFolded(true);
    QVERIFY(code->libraryFolded());
    code->setCursorLine(0);
    QVERIFY(code->findText(name + QStringLiteral(" = 0"), true));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    const auto dialog = openLocalReferences(bench, view);
    QVERIFY(dialog);
    QVERIFY(dialog->windowTitle().contains(name));
    QCOMPARE(dialog->parentWidget(), view);
    QCOMPARE(dialog->windowModality(), Qt::NonModal);
    QVERIFY(!QApplication::activeModalWidget());
    QVERIFY(QTest::qWaitForWindowActive(dialog));
    auto *table =
        dialog->findChild<QTableView *>(QStringLiteral("localReferencesTable"));
    QVERIFY(table);
    QTRY_VERIFY(table->hasFocus());
    QVERIFY(dialog->windowHandle());
    QCOMPARE(dialog->windowHandle()->transientParent(),
             view->window()->windowHandle());
    QSignalSpy finished(dialog, &QDialog::finished);
    const auto *model = table->model();
    QCOMPARE(model->rowCount(), 5);
    QCOMPARE(model->index(2, 0).data().toInt(), 551);
    QCOMPARE(model->index(2, 1).data().toInt(), 3);
    // Clicking the initially selected row must also reveal its exact token.
    QTest::mouseClick(table->viewport(), Qt::LeftButton, Qt::NoModifier,
                      table->visualRect(model->index(0, 0)).center());
    QCOMPARE(code->selectedText(), name);
    QCOMPARE(code->searchSelection(),
             std::pair(references[0].begin, references[0].end));
    QVERIFY(table->hasFocus());
    QVERIFY(dialog->isVisible());

    // A single click unfolds the distant use immediately, without closing
    // the list or moving the independent assembly cursor.
    QTest::mouseClick(table->viewport(), Qt::LeftButton, Qt::NoModifier,
                      table->visualRect(model->index(2, 2)).center());
    QCOMPARE(code->searchSelection(),
             std::pair(references[2].begin, references[2].end));
    QVERIFY(!code->libraryFolded());
    QVERIFY(table->hasFocus());
    QVERIFY(dialog->isVisible());
    QCOMPARE(assembly->currentItem(), std::optional<Address>(Base + 0x180));

    const auto captures = qEnvironmentVariable("NEVERD_SHORTCUT_CAPTURES");
    if (!captures.isEmpty() && representation == QLatin1String("source") &&
        !renamed) {
      auto &theme = Theme::instance();
      const auto mode = theme.mode();
      const auto restore = qScopeGuard([&] { theme.setMode(mode); });
      QDir().mkpath(captures);
      for (const bool dark : {false, true}) {
        theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
        theme.apply();
        QApplication::processEvents();
        const QString suffix = QString(floating ? "-floating" : "-docked") +
                               (dark ? "-dark.png" : "-light.png");
        QVERIFY(view->grab().save(captures + "/local-xrefs-code" + suffix));
        QVERIFY(dialog->grab().save(captures + "/local-xrefs-list" + suffix));
      }
    }

    // Two uses on the same line have distinct columns; keyboard selection
    // must preview each occurrence, even when its source line is unchanged.
    QTest::keyClick(table, Qt::Key_Down);
    QCOMPARE(code->searchSelection(),
             std::pair(references[3].begin, references[3].end));
    QTest::keyClick(table, Qt::Key_Down);
    QCOMPARE(code->searchSelection(),
             std::pair(references[4].begin, references[4].end));
    QTest::keyClick(table, Qt::Key_Up);
    QCOMPARE(code->searchSelection(),
             std::pair(references[3].begin, references[3].end));
    QTest::keyClick(table, Qt::Key_Up);
    QCOMPARE(code->searchSelection(),
             std::pair(references[2].begin, references[2].end));
    QVERIFY(table->hasFocus());
    if (finish == QLatin1String("ok")) {
      auto *buttons = dialog->findChild<QDialogButtonBox *>();
      QVERIFY(buttons);
      QTest::mouseClick(buttons->button(QDialogButtonBox::Ok), Qt::LeftButton);
    } else if (finish == QLatin1String("enter")) {
      QTest::keyClick(table, Qt::Key_Return);
    } else if (finish == QLatin1String("double")) {
      // QTest's double-click sends only the second press. Supply the first
      // click too, as a native double-click does after keyboard navigation.
      const auto point = table->visualRect(model->index(2, 0)).center();
      QTest::mouseClick(table->viewport(), Qt::LeftButton, Qt::NoModifier,
                        point);
      QTest::mouseDClick(table->viewport(), Qt::LeftButton, Qt::NoModifier,
                         point);
    } else {
      QTest::keyClick(table, Qt::Key_Escape);
    }
    QTRY_COMPARE(finished.size(), 1);
    QCOMPARE(finished.first().first().toInt(), finish == QLatin1String("escape")
                                                   ? int(QDialog::Rejected)
                                                   : int(QDialog::Accepted));
    QTRY_VERIFY(!dialog);
    QCOMPARE(code->selectedText(), name);
    QCOMPARE(code->currentToken(), name);
    QCOMPARE(code->function(), std::optional<Address>(Base + 0x140));
    QCOMPARE(view->representation(), representation);
    QVERIFY(view->locked());
    QVERIFY(!code->libraryFolded());
    QVERIFY(code->preludeFolded());
    const auto row = code->commentTarget();
    QVERIFY(row);
    QCOMPARE(row->value("line").toInt(), 550);
    QCOMPARE(assembly->currentItem(), std::optional<Address>(Base + 0x180));
  }

  void localReferencesAllowWorkbenchInteraction_data() {
    QTest::addColumn<bool>("floating");
    QTest::newRow("docked") << false;
    QTest::newRow("floating") << true;
    // Each data row constructs fresh native owners. Repeated ownership
    // transitions must preserve the browser and its keyboard focus.
    for (unsigned Repeat = 2; Repeat <= 5; ++Repeat) {
      QTest::newRow(qPrintable(QStringLiteral("docked-repeat-%1").arg(Repeat)))
          << false;
      QTest::newRow(
          qPrintable(QStringLiteral("floating-repeat-%1").arg(Repeat)))
          << true;
    }
  }

  void localReferencesAllowWorkbenchInteraction() {
    QFETCH(bool, floating);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("local-references.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(code->complete());
    auto *dock = bench.dockFor(view);
    auto *assemblyDock = bench.dockFor(assembly);
    QVERIFY(dock && assemblyDock);
    if (floating)
      dock->setFloating(true);
    for (auto *button : view->findChildren<QToolButton *>())
      if (button->toolTip().startsWith(QStringLiteral("Keep this function")))
        button->setChecked(true);
    QVERIFY(view->locked());
    QVERIFY(activateTestWindow(view->window()));
    QVERIFY(code->findText(QStringLiteral("v7 = 0"), true));
    const auto target = code->renameTarget();
    QVERIFY(target);
    const auto references = code->localReferences(*target);
    QCOMPARE(references.size(), 5);
    const auto version = code->documentVersion();
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    const auto dialog = openLocalReferences(bench, view);
    QVERIFY(dialog);
    auto *table =
        dialog->findChild<QTableView *>(QStringLiteral("localReferencesTable"));
    QVERIFY(table);
    QVERIFY(activateTestWindow(dialog));
    QTRY_VERIFY(table->hasFocus());
    QCOMPARE(dialog->windowModality(), Qt::NonModal);
    QVERIFY(!QApplication::activeModalWidget());

    // Real input must reach the source and another analysis pane while the
    // reference list remains open, including controller-level navigation.
    QVERIFY(activateTestWindow(view->window()));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    const auto line = code->cursorLine();
    QTest::keyClick(code, Qt::Key_Down);
    QCOMPARE(code->cursorLine(), line + 1);
    const auto top = code->verticalScrollBar()->value();
    QTest::keyClick(code, Qt::Key_PageDown);
    QVERIFY(code->verticalScrollBar()->value() > top);
    QVERIFY(dialog->isVisible());

    QVERIFY(activateTestWindow(bench.window.get()));
    assembly->focusContent();
    QTRY_VERIFY(assembly->listing()->hasFocus());
    auto *functions = bench.functions();
    QVERIFY(functions);
    QTRY_COMPARE(functions->model().addressAt(24),
                 std::optional<Address>(Base + 0x180));
    functions->table()->setCurrentIndex(functions->model().index(24, 0));
    functions->table()->setFocus();
    QTRY_VERIFY(functions->table()->hasFocus());
    QTest::keyClick(functions->table(), Qt::Key_Return);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x180));
    QCOMPARE(code->function(), std::optional<Address>(Base + 0x140));
    QCOMPARE(code->documentVersion(), version);
    QVERIFY(activateTestWindow(dialog));
    table->setFocus();
    QTRY_VERIFY(table->hasFocus());
    QTest::mouseClick(table->viewport(), Qt::LeftButton, Qt::NoModifier,
                      table->visualRect(table->model()->index(1, 0)).center());
    QCOMPARE(code->searchSelection(),
             std::pair(references[1].begin, references[1].end));

    // Floating and docking replace the native owner, not the source or list.
    // The actual dock button must still receive its click behind the list.
    dock->setFloating(true);
    QTRY_VERIFY(dock->isFloating());
    QVERIFY(dialog && dialog->isVisible());
    QTRY_COMPARE(dialog->windowHandle()->transientParent(),
                 view->window()->windowHandle());
    QVERIFY(activateTestWindow(view->window()));
    QAbstractButton *dockButton = nullptr;
    for (auto *bar :
         view->window()->findChildren<KDDockWidgets::QtWidgets::TitleBar *>())
      if (bar->isVisible())
        for (auto *button : bar->findChildren<QAbstractButton *>())
          if (button->isVisible() &&
              button->toolTip() == QStringLiteral("Dock window"))
            dockButton = button;
    QVERIFY(dockButton);
    QTest::mouseClick(dockButton, Qt::LeftButton);
    QTRY_VERIFY(!dock->isFloating());
    QCOMPARE(view->window(), bench.window.get());
    QVERIFY(dialog && dialog->isVisible());
    QTRY_COMPARE(dialog->windowHandle()->transientParent(),
                 bench.window->windowHandle());
    QCOMPARE(code->documentVersion(), version);

    // Switching tabs also leaves the document intact. A reference click
    // reveals its source tab without taking keyboard focus from the list.
    assemblyDock->addDockWidgetAsTab(dock);
    assemblyDock->setAsCurrentTab();
    QTRY_VERIFY(!view->isVisible());
    QVERIFY(dialog && dialog->isVisible());
    QVERIFY(activateTestWindow(dialog));
    table->setFocus();
    QTRY_VERIFY(table->hasFocus());
    QTest::mouseClick(table->viewport(), Qt::LeftButton, Qt::NoModifier,
                      table->visualRect(table->model()->index(4, 0)).center());
    QTRY_VERIFY(view->isVisible());
    QCOMPARE(code->searchSelection(),
             std::pair(references[4].begin, references[4].end));
    QCOMPARE(code->documentVersion(), version);
    QVERIFY(table->hasFocus());
    QVERIFY(dialog->isVisible());
    QTest::keyClick(table, Qt::Key_Escape);
    QTRY_VERIFY(!dialog);
  }

  void changedSourceDismissesLocalReferences_data() {
    QTest::addColumn<QString>("change");
    QTest::addColumn<bool>("floating");
    for (const bool floating : {false, true})
      for (const auto *change : {"reload", "function", "representation",
                                 "close", "replace", "window"})
        QTest::newRow(qPrintable(QString::fromLatin1(change) +
                                 (floating ? "-floating" : "-docked")))
            << QString::fromLatin1(change) << floating;
  }

  void changedSourceDismissesLocalReferences() {
    QFETCH(QString, change);
    QFETCH(bool, floating);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("local-references.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(code->complete());
    auto *dock = bench.dockFor(view);
    QVERIFY(dock);
    if (floating)
      dock->setFloating(true);
    view->window()->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(view->window()));
    QVERIFY(code->findText(QStringLiteral("v7 = 0"), true));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    const auto dialog = openLocalReferences(bench, view);
    QVERIFY(dialog);
    if (change == QLatin1String("reload"))
      view->showFunction(Base + 0x140);
    else if (change == QLatin1String("function"))
      view->showFunction(Base + 0x160);
    else if (change == QLatin1String("representation"))
      view->setRepresentation(QStringLiteral("llvmc"));
    else if (change == QLatin1String("close"))
      dock->forceClose();
    else if (change == QLatin1String("window"))
      bench.window.reset();
    else {
      view->window()->activateWindow();
      QVERIFY(QTest::qWaitForWindowActive(view->window()));
      code->setFocus();
      QTRY_VERIFY(code->hasFocus());
      const auto replacement = openLocalReferences(bench, view);
      QVERIFY(replacement && replacement != dialog);
      QTRY_VERIFY(!dialog);
      QVERIFY(replacement->isVisible());
      QCOMPARE(
          view->findChildren<QDialog *>(QStringLiteral("localReferencesDialog"))
              .size(),
          1);
      replacement->reject();
      QTRY_VERIFY(!replacement);
    }
    QTRY_VERIFY(!dialog);
  }

  void closingFileDismissesLocalVariableReferences() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("local-references.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(settled(code) && code->allText().contains("v7 = 0"));
    QVERIFY(code->findText(QStringLiteral("v7 = 0"), true));
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    const auto dialog = openLocalReferences(bench, view);
    QVERIFY(dialog);
    auto *table =
        dialog->findChild<QTableView *>(QStringLiteral("localReferencesTable"));
    QVERIFY(table);
    table->setCurrentIndex(table->model()->index(2, 0));
    QVERIFY(code->commentTarget());
    QCOMPARE(code->commentTarget()->value("line").toInt(), 550);
    bench.session.closeFile();
    QTRY_VERIFY(!dialog);
    QVERIFY(!bench.session.loaded());
    QVERIFY(!code->function());
    QVERIFY(code->selectedText().isEmpty());
  }

  void xrefsReturnToTheOriginatingCodeWindow_data() {
    QTest::addColumn<QString>("scenario");
    for (const auto *scenario :
         {"source", "llvmc", "low", "secondary-source", "published-address",
          "call-token", "unmapped", "assembly"})
      QTest::newRow(scenario) << QString::fromLatin1(scenario);
  }

  void xrefsReturnToTheOriginatingCodeWindow() {
    QFETCH(QString, scenario);
    QTemporaryDir directory;
    Workbench bench;
    const auto path = writeFixture(
        directory, scenario == "unmapped"            ? "xrefs-unmapped.bin"
                   : scenario == "published-address" ? "xrefs-address.bin"
                                                     : "xrefs-code.bin");
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *primary = bench.codeView(QStringLiteral("source"));
    QVERIFY(primary);
    bench.action(ActionId::ViewLowIR)->trigger();
    auto *secondary = bench.codeView(QStringLiteral("low"));
    QVERIFY(secondary);
    const bool useSecondary = scenario == "llvmc" || scenario == "low" ||
                              scenario == "secondary-source";
    auto *origin = useSecondary ? secondary : primary;
    auto *other = useSecondary ? primary : secondary;
    auto *originDock = bench.dockFor(origin);
    auto *otherDock = bench.dockFor(other);
    QVERIFY(originDock && otherDock);
    // Code documents share a tab group. Select the tab before sending input
    // to its viewport, just as a user must do in the workbench.
    originDock->setAsCurrentTab();
    QTRY_VERIFY(origin->isVisible());
    const QString representation = scenario == "llvmc" || scenario == "low"
                                       ? scenario
                                       : QStringLiteral("source");
    origin->setRepresentation(representation);
    origin->showFunction(scenario == "call-token" ? Base + 0x160
                                                  : Base + 0x140);
    other->showFunction(Base + 0x180);
    QTRY_VERIFY(!origin->text()->loading() && !other->text()->loading());
    for (auto *button : origin->findChildren<QToolButton *>())
      if (button->toolTip().startsWith(QStringLiteral("Keep this function")))
        button->setChecked(true);
    QVERIFY(origin->locked());
    // Assembly has an independent location when the source query starts.
    assembly->navigate(Base + 0x1a0);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x1a0));
    originDock->setAsCurrentTab();
    QVERIFY(activateTestWindow(origin->window()));
    auto *code = origin->text();
    const int row = scenario == "call-token" ? 1 : 0;
    code->setCursorLine(row);
    const QString line = code->selectedText();
    const QString token = scenario == "published-address"
                              ? QStringLiteral("display_function")
                              : QStringLiteral("function_20");
    const int column = int(line.indexOf(token));
    QVERIFY(column >= 0);
    const QFontMetricsF metrics(Theme::instance().codeFont());
    const QPoint point(qRound(6 + (5 + column + 2) * metrics.horizontalAdvance(
                                                         QLatin1Char('M'))),
                       qRound((row - code->verticalScrollBar()->value() + 0.5) *
                              std::ceil(metrics.lineSpacing())));
    QTest::mouseClick(code->viewport(), Qt::LeftButton, {}, point);
    QCOMPARE(code->currentToken(), token);
    QTRY_VERIFY(code->hasFocus());
    if (scenario == "published-address") {
      const auto target = code->renameTarget();
      QVERIFY(target);
      QCOMPARE(addressValue(target->value("address")),
               std::optional<Address>(Base + 0x140));
    }
    QSignalSpy mapped(code, &CodeText::addressSelected);
    bool chosen = false, correctTarget = false;
    QString dialogState;
    QTimer chooser;
    connect(&chooser, &QTimer::timeout, this, [&] {
      QPointer<QDialog> dialog =
          visibleDialog(QStringLiteral("referencesDialog"));
      auto *list = dialog ? dialog->findChild<ChooserView *>() : nullptr;
      if (!list || list->model().kind() != ChooserKind::CrossReferences ||
          !dialog->isActiveWindow() || !list->table()->hasFocus())
        return;
      dialogState = QStringLiteral("%1, %2 rows")
                        .arg(dialog->windowTitle())
                        .arg(list->model().total());
      for (auto *label : list->findChildren<QLabel *>())
        dialogState += QLatin1Char('\n') + label->text();
      correctTarget =
          dialog->windowTitle().contains(displayAddress(Base + 0x140, 16));
      for (int i = 0; i < list->model().total(); ++i)
        if (list->model().addressAt(i) == Base + 0x163) {
          chooser.stop();
          // Browsing elsewhere must not redirect acceptance to that pane.
          otherDock->setAsCurrentTab();
          QTRY_VERIFY(other->isVisible());
          QVERIFY(activateTestWindow(other->window()));
          other->text()->setFocus();
          QTRY_VERIFY(other->text()->hasFocus());
          QVERIFY(dialog->isVisible());
          QVERIFY(activateTestWindow(dialog));
          list->table()->setFocus();
          QTRY_VERIFY(list->table()->hasFocus());
          chosen = true;
          list->table()->setCurrentIndex(list->model().index(i, 0));
          QTest::keyClick(list->table(), Qt::Key_Return);
          return;
        }
    });
    chooser.start(5);
    QTimer timeout;
    connect(&timeout, &QTimer::timeout, this, [] {
      if (auto *dialog = visibleDialog(QStringLiteral("referencesDialog")))
        dialog->reject();
    });
    timeout.setSingleShot(true);
    timeout.start(OpenTimeoutMs);
    if (scenario == "assembly") {
      assembly->navigate(Base + 0x140);
      QTRY_COMPARE(assembly->currentFunction(),
                   std::optional<Address>(Base + 0x140));
      assembly->focusContent();
      QTRY_VERIFY(assembly->listing()->hasFocus());
      QTest::keyClick(assembly->listing(), Qt::Key_X);
    } else {
      QTest::keyClick(code, Qt::Key_X);
    }
    QTRY_VERIFY2_WITH_TIMEOUT(
        chosen,
        qPrintable(dialogState + QLatin1Char('\n') +
                   bench.window->findChild<OutputWindow *>()
                       ->findChild<QPlainTextEdit *>()
                       ->toPlainText()),
        OpenTimeoutMs);
    QVERIFY(correctTarget);
    if (scenario == "assembly") {
      QTRY_COMPARE(assembly->currentAddress(),
                   std::optional<Address>(Base + 0x163));
      QTRY_VERIFY(assembly->listing()->hasFocus());
      QCOMPARE(code->function(), std::optional<Address>(Base + 0x140));
      QVERIFY(mapped.isEmpty());
      return;
    }
    QTRY_COMPARE(code->function(), std::optional<Address>(Base + 0x160));
    QTRY_VERIFY(settled(code) && !mapped.isEmpty());
    QCOMPARE(origin->representation(), representation);
    QVERIFY(origin->locked());
    QTRY_VERIFY(code->hasFocus());
    QCOMPARE(other->text()->function(), std::optional<Address>(Base + 0x180));
    if (scenario == "unmapped") {
      QVERIFY(!mapped.back().at(1).toBool());
      QVERIFY(!code->currentAddress());
      QVERIFY(bench.window->findChild<OutputWindow *>()
                  ->findChild<QPlainTextEdit *>()
                  ->toPlainText()
                  .contains(QStringLiteral(
                      "This instruction has no source-line address mapping.")));
    } else {
      QCOMPARE(code->currentAddress(), std::optional<Address>(Base + 0x163));
      QVERIFY(code->selectedText().contains(QStringLiteral("return ") + token));
    }
  }

  void changedSourceDismissesReferenceBrowsers_data() {
    QTest::addColumn<QString>("change");
    QTest::addColumn<bool>("floating");
    for (const bool floating : {false, true})
      for (const QString change :
           {QStringLiteral("reload"), QStringLiteral("function"),
            QStringLiteral("representation")})
        QTest::newRow(qPrintable(change + (floating ? "-floating" : "-docked")))
            << change << floating;
  }

  void changedSourceDismissesReferenceBrowsers() {
    QFETCH(QString, change);
    QFETCH(bool, floating);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "xrefs-code.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    QTRY_VERIFY(view->text()->complete());
    auto *dock = bench.dockFor(view);
    QVERIFY(dock);
    if (floating)
      dock->setFloating(true);
    QVERIFY(activateTestWindow(view->window()));
    view->text()->setFocus();
    QTRY_VERIFY(view->text()->hasFocus());
    bench.action(ActionId::JumpXrefsFrom)->trigger();
    QPointer<QDialog> dialog = visibleDialog("referencesDialog");
    QVERIFY(dialog);
    QCOMPARE(dialog->parentWidget(), view);
    if (change == "representation")
      view->setRepresentation(QStringLiteral("llvmc"));
    else
      view->showFunction(change == "reload" ? Base + 0x140 : Base + 0x160);
    QTRY_VERIFY(!dialog);
  }

  void pseudocodeStartsFullAndItsFastToggleShowsFastPseudocode() {
    // Every start of the workbench begins with the full decompilation: the
    // fast text is less exact, so it waits for the toggle or for Options.
    QVERIFY(!startedFast_);
    QVERIFY(!SourceDefaults::instance().fast());
    const QScopeGuard full([] { SourceDefaults::instance().setFast(false); });
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "fast-code.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *fast = view->findChild<QToolButton *>(QStringLiteral("codeFastMode"));
    QVERIFY(fast);
    auto *optimization =
        view->findChild<QToolButton *>(QStringLiteral("sourceOptimization"));
    QVERIFY(optimization);
    auto *lock = view->findChild<QToolButton *>(QStringLiteral("codeLock"));
    QVERIFY(lock);
    QTRY_VERIFY(view->text()->complete());
    QCOMPARE(view->text()->representation(), QStringLiteral("source"));
    QCOMPARE(view->shownRepresentation(), QStringLiteral("source"));
    QVERIFY(!view->text()->allText().contains(QStringLiteral("return 7;")));
    QVERIFY(fast->isVisible());
    QVERIFY(fast->isEnabled());
    QVERIFY(!fast->isChecked());
    QTRY_VERIFY(optimization->isVisible());
    // The padlock stands apart at the row's end, after the toggle and the
    // transformations.
    QTRY_VERIFY(lock->geometry().left() > optimization->geometry().right() &&
                lock->geometry().left() > fast->geometry().right());
    QVERIFY(lock->parentWidget()->width() - lock->geometry().right() < 16);
    // The toggle's fill keeps clear of the selector's field.
    auto *selector = view->findChild<QComboBox *>();
    QVERIFY(selector);
    QVERIFY(fast->geometry().left() - selector->geometry().right() >
            ::neverd::limits::gui_config::kCodeViewSelectorGap);
    // On, the window is still the pseudocode window; what it shows is the
    // fast text, said so on its status line, with its toggle on.
    fast->click();
    QVERIFY(SourceDefaults::instance().fast());
    QTRY_VERIFY(view->text()->complete() &&
                view->text()->representation() == QLatin1String("fast"));
    QCOMPARE(view->representation(), QStringLiteral("source"));
    QCOMPARE(view->shownRepresentation(), QStringLiteral("fast"));
    QVERIFY(view->text()->allText().contains(QStringLiteral("return 7;")));
    QVERIFY(view->text()->status().startsWith(
        QStringLiteral("Fast pseudocode, for reading")));
    QVERIFY(fast->isChecked());
    QTRY_VERIFY(!optimization->isVisible());
    withCodeMenu(view->text(), [](QMenu *menu) {
      QVERIFY(!menu->findChild<QMenu *>("codeOptimization"));
      QVERIFY(!menu->findChild<QMenu *>("codeVariables"));
    });
    // The line of a statement leads to its instruction.
    view->text()->setCursorLine(3);
    QCOMPARE(view->text()->currentAddress(), std::optional<Address>(Base + 3));
    // A name in the fast text is renamed as a name of the image, which the
    // worker resolves; the text declares nothing of its own.
    view->text()->setCursorLine(1);
    const auto target = view->text()->renameTarget();
    QVERIFY(target);
    QCOMPARE(target->value("query").toString(), QStringLiteral("function_0"));
    // Off again, the full decompilation of the same function comes back,
    // with its transformations.
    fast->click();
    QVERIFY(!SourceDefaults::instance().fast());
    QTRY_VERIFY(view->text()->complete() &&
                view->text()->representation() == QLatin1String("source"));
    QVERIFY(!view->text()->allText().contains(QStringLiteral("return 7;")));
    QTRY_VERIFY(optimization->isVisible());
    // An IR is no place for the toggle.
    fast->click();
    QTRY_VERIFY(view->text()->complete() &&
                view->text()->representation() == QLatin1String("fast"));
    view->setRepresentation(QStringLiteral("low"));
    QTRY_VERIFY(!fast->isVisible());
    QCOMPARE(view->text()->representation(), QStringLiteral("low"));
  }

  void fastPseudocodeIsReadAheadOfItsPages() {
    // The fast text of a large program takes seconds to read whole, which a
    // first page waited for: with the code windows in fast pseudocode, the
    // replica reads it as soon as the file is open.
    const auto restore =
        qScopeGuard([] { SourceDefaults::instance().setFast(false); });
    SourceDefaults::instance().setFast(true);
    QTemporaryDir directory;
    Workbench bench;
    QStringList diagnostics;
    connect(&bench.session, &Session::message, this,
            [&](const QString &text, int) { diagnostics.append(text); });
    const auto prepared = [&] {
      return diagnostics.join('\n').count(
          QStringLiteral("fixture fast view prepared"));
    };
    bench.window->openFile(writeFixture(directory, "fast-ahead.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(prepared(), 1, OpenTimeoutMs);
    // Its pages follow, and nothing reads the same state again.
    bench.window->disassembly()->navigate(Base);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    QTRY_VERIFY_WITH_TIMEOUT(view->text()->complete() &&
                                 view->text()->representation() ==
                                     QLatin1String("fast"),
                             OpenTimeoutMs);
    view->showFunction(Base + 16);
    QTRY_VERIFY_WITH_TIMEOUT(view->text()->complete(), OpenTimeoutMs);
    SourceDefaults::instance().setFast(false);
    SourceDefaults::instance().setFast(true);
    QTest::qWait(200);
    QCOMPARE(prepared(), 1);
    // A new name is in the fast text: the replica takes it in place and reads
    // the text again.
    const auto revision = bench.session.revision();
    bench.session.rename(Base + 16, QStringLiteral("read_ahead_again"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.revision() != revision,
                             OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(prepared(), 2, OpenTimeoutMs);
  }

  void aReadLetGoOfWhileTheFastTextIsReadKeepsTheReplica() {
    // A read that waits behind the whole read of the fast text and is let go
    // of had its replica started over once its grace ran out, which would
    // only lose the read ahead and read it all again.
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    QStringList diagnostics;
    connect(&session, &Session::message, this,
            [&](const QString &text, int) { diagnostics.append(text); });
    const auto count = [&](const char *marker) {
      return diagnostics.join('\n').count(QLatin1String(marker));
    };
    session.setFastViews(true);
    session.open(writeFixture(directory, "fast-slow-ahead.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(count("fixture fast view preparing"), 1,
                              OpenTimeoutMs);
    QObject owner;
    session.read("decompile",
                 {{"address", hexAddress(Base)},
                  {"representation", "fast"},
                  {"limit", 8}},
                 &owner, [](const QJsonObject &) {});
    QTest::qWait(100);
    session.cancelAnalysisReads(&owner);
    QTRY_COMPARE_WITH_TIMEOUT(count("fixture fast view prepared"), 1,
                              OpenTimeoutMs);
    QTest::qWait(500);
    QCOMPARE(count("fixture fast view preparing"), 1);
  }

#ifdef TEST_REAL_WORKER
  void fastOnUnmarkedArmMachO() {
    QTemporaryDir directory;
    const auto path = directory.filePath(QStringLiteral("add7.o"));
    const auto assembler = QString::fromLocal8Bit(TEST_FAST_LLVM_MC);
    if (!QFileInfo::exists(assembler))
      QSKIP("llvm-mc is required to assemble the AArch32 Mach-O fixture");
    QProcess mc;
    mc.start(assembler,
             {QStringLiteral("-triple=armv7-apple-ios"),
              QStringLiteral("-filetype=obj"), QStringLiteral("-o"), path});
    QVERIFY(mc.waitForStarted());
    mc.write(".text\n.arm\n.globl _add7\n_add7:\n add r0, r0, #7\n bx lr\n");
    mc.closeWriteChannel();
    QVERIFY(mc.waitForFinished());
    QVERIFY2(mc.exitCode() == 0, mc.readAllStandardError().constData());

    LoadFileDialog dialog(path, QJsonArray{QJsonObject {
                            {"loader", "macho"},
                            {"processor", "arm"},
                            { "loadable",
                              true }
                          }});
    auto *modes =
        dialog.findChild<QLineEdit *>(QStringLiteral("armFunctionModes"));
    auto *ok = dialog.findChild<QPushButton *>(QStringLiteral("ok"));
    QVERIFY(modes && !modes->isHidden() && ok);
    modes->setText(QStringLiteral("0:arm,0x0:thumb"));
    QVERIFY(!ok->isEnabled());
    modes->setText(QStringLiteral("0:arm"));
    QVERIFY(ok->isEnabled());

    SourceDefaults::instance().setFast(false);
    const QScopeGuard full([] { SourceDefaults::instance().setFast(false); });
    Workbench bench(QString::fromLocal8Bit(TEST_REAL_WORKER));
    bench.window->setAsksForDebugInfo(false);
    bench.session.open(path, dialog.options());
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QCOMPARE(bench.session.loadOptionsJson()
                 .value("arm_function_modes")
                 .toObject()
                 .value("0x0")
                 .toString(),
             QStringLiteral("arm"));
    bench.window->disassembly()->navigate(0);
    QTRY_COMPARE_WITH_TIMEOUT(bench.window->disassembly()->currentFunction(),
                              std::optional<Address>(0), OpenTimeoutMs);
    bench.action(ActionId::ViewPseudocode)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(bench.codeView(QStringLiteral("source")),
                             OpenTimeoutMs);
    auto *view = bench.codeView(QStringLiteral("source"));
    auto *fast = view->findChild<QToolButton *>(QStringLiteral("codeFastMode"));
    QVERIFY(fast);
    QTest::mouseClick(fast, Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(view->text()->complete() &&
                                 view->text()->representation() ==
                                     QLatin1String("fast"),
                             OpenTimeoutMs);
    QVERIFY2(view->text()->allText().contains(QStringLiteral("+ 7")),
             qPrintable(view->text()->allText()));
    QCOMPARE(view->text()->function(), std::optional<Address>(0));
  }

  void fastToggleOnLinkedArm64_data() {
    QTest::addColumn<QString>("fixture");
    QTest::addColumn<quint64>("function");
    QTest::newRow("ELF") << QStringLiteral(
                                "neverc-linux/arm64/original-callback.elf")
                         << quint64(0x40092c);
    QTest::newRow("Mach-O")
        << QStringLiteral(
               "additional-processes/originals/macos-arm64-abi.macho")
        << quint64(0x100001328);
    QTest::newRow("PE")
        << QStringLiteral(
               "additional-processes/originals/windows-arm64-original-eh.exe")
        << quint64(0x140001044);
  }

  void fastToggleOnLinkedArm64() {
    QFETCH(QString, fixture);
    QFETCH(quint64, function);
    SourceDefaults::instance().setFast(false);
    const QScopeGuard full([] { SourceDefaults::instance().setFast(false); });
    Workbench bench(QString::fromLocal8Bit(TEST_REAL_WORKER));
    bench.window->setAsksForDebugInfo(false);
    QTemporaryDir directory;
    const auto path = directory.filePath(QFileInfo(fixture).fileName());
    QVERIFY(QFile::copy(
        QDir(QString::fromUtf8(TEST_SOURCE_PATCH_INPUTS)).filePath(fixture),
        path));
    bench.session.open(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(function);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(function));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *fast = view->findChild<QToolButton *>(QStringLiteral("codeFastMode"));
    QVERIFY(fast);
    QTest::mouseClick(fast, Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(view->text()->complete() &&
                                 view->text()->representation() ==
                                     QLatin1String("fast"),
                             OpenTimeoutMs);
    QVERIFY2(view->text()->allText().contains(QStringLiteral("+ 1")),
             qPrintable(view->text()->allText()));
    QVERIFY(fast->isEnabled() && fast->isChecked());
    QTest::mouseClick(fast, Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(view->text()->complete() &&
                                 view->text()->representation() ==
                                     QLatin1String("source"),
                             OpenTimeoutMs);
    QCOMPARE(view->text()->function(), std::optional<Address>(function));
  }
#endif

  void optionsSayWhetherEachStartIsFast() {
    // Each start begins as Options > General says, with the full
    // decompilation unless it says otherwise; a window's toggle changes the
    // mode for the session alone.
    QVERIFY(!SourceDefaults::startsFast());
    const QScopeGuard forget([] {
      QSettings().remove(settings::FastPseudocode);
      SourceDefaults::instance().setFast(false);
    });
    Workbench bench;
    bool shownOn = false;
    QTimer dialogProbe;
    const auto answer = [&](bool start) {
      connect(&dialogProbe, &QTimer::timeout, this, [&, start] {
        auto *dialog =
            qobject_cast<QDialog *>(QApplication::activeModalWidget());
        auto *box = dialog ? dialog->findChild<QCheckBox *>(
                                 QStringLiteral("optionsFastPseudocode"))
                           : nullptr;
        if (!box)
          return;
        dialogProbe.stop();
        dialogProbe.disconnect();
        shownOn = box->isChecked();
        box->setChecked(start);
        dialog->findChild<QDialogButtonBox *>()
            ->button(QDialogButtonBox::Ok)
            ->click();
      });
      dialogProbe.start(10);
      bench.action(ActionId::OptionsGeneral)->trigger();
    };
    answer(true);
    QVERIFY(!shownOn);
    QVERIFY(QSettings().value(settings::FastPseudocode).toBool());
    QVERIFY(SourceDefaults::startsFast());
    QVERIFY(SourceDefaults::instance().fast());
    // The toggle leaves the starts to come as they were.
    SourceDefaults::instance().setFast(false);
    QVERIFY(SourceDefaults::startsFast());
    // An answer that changes nothing leaves the session's mode alone.
    answer(true);
    QVERIFY(shownOn);
    QVERIFY(!SourceDefaults::instance().fast());
    answer(false);
    QVERIFY(!SourceDefaults::startsFast());
    QVERIFY(!SourceDefaults::instance().fast());
  }

  void theDeclarationsFoldFromTheGutterBothWays() {
    // The includes and declarations above the definition open from the
    // gutter's triangle on their summary, and fold back from the triangle on
    // their first line, as a block does.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "code-numbers.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(settled(code) && code->complete());
    QVERIFY(code->hasPrelude());
    QVERIFY(code->preludeFolded());
    QCOMPARE(CodeTextTestAccess::foldOf(*code, 0), QStringLiteral("prelude"));
    QVERIFY(CodeTextTestAccess::shownLines(*code).front().contains(
        QStringLiteral("includes and declarations")));
    QTest::mouseClick(code->viewport(), Qt::LeftButton, {},
                      CodeTextTestAccess::foldTriangle(*code, 0));
    QVERIFY(!code->preludeFolded());
    QVERIFY(CodeTextTestAccess::shownLines(*code).front().startsWith(
        QStringLiteral("#include")));
    QCOMPARE(CodeTextTestAccess::foldOf(*code, 0), QStringLiteral("prelude"));
    QTest::mouseClick(code->viewport(), Qt::LeftButton, {},
                      CodeTextTestAccess::foldTriangle(*code, 0));
    QVERIFY(code->preludeFolded());
    QVERIFY(CodeTextTestAccess::shownLines(*code).front().contains(
        QStringLiteral("includes and declarations")));
  }

  void fastPseudocodeGivesWayWhereItHasNoText() {
    SourceDefaults::instance().setFast(true);
    const QScopeGuard full([] { SourceDefaults::instance().setFast(false); });
    QTemporaryDir directory;
    {
      // A function the fast route leaves out shows its full decompilation,
      // and the status line says why; the next function is fast again.
      Workbench bench;
      LoadDialogAcceptor loads;
      bench.window->openFile(writeFixture(directory, "fast-left-out.bin"));
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      bench.window->disassembly()->navigate(Base + 16);
      QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                   std::optional<Address>(Base + 16));
      bench.action(ActionId::ViewPseudocode)->trigger();
      auto *view = bench.codeView(QStringLiteral("source"));
      QVERIFY(view);
      QTRY_VERIFY(view->text()->complete() &&
                  view->text()->representation() == QLatin1String("source"));
      const auto said = [view](const QString &text) {
        for (auto *label : view->findChildren<QLabel *>())
          if (label->text().contains(text))
            return true;
        return false;
      };
      QTRY_VERIFY(said(QStringLiteral(
          "Fast pseudocode leaves this function out: it uses the x87 "
          "register stack. Showing the full decompilation.")));
      auto *fast =
          view->findChild<QToolButton *>(QStringLiteral("codeFastMode"));
      QVERIFY(fast && fast->isChecked() && fast->isEnabled());
      view->showFunction(Base);
      QTRY_VERIFY(view->text()->complete() &&
                  view->text()->representation() == QLatin1String("fast"));
      QVERIFY(!said(QStringLiteral("leaves this function out")));
    }
    {
      // A program the fast route does not read shows the full
      // decompilation; the toggle cannot act there, and says why.
      Workbench bench;
      LoadDialogAcceptor loads;
      bench.window->openFile(writeFixture(directory, "fast-unread.bin"));
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      bench.window->disassembly()->navigate(Base);
      QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                   std::optional<Address>(Base));
      bench.action(ActionId::ViewPseudocode)->trigger();
      auto *view = bench.codeView(QStringLiteral("source"));
      QVERIFY(view);
      QTRY_VERIFY(view->text()->complete() &&
                  view->text()->representation() == QLatin1String("source"));
      auto *fast =
          view->findChild<QToolButton *>(QStringLiteral("codeFastMode"));
      QVERIFY(fast);
      QTRY_VERIFY(!fast->isEnabled());
      QVERIFY(!fast->isChecked());
      QVERIFY(SourceDefaults::instance().fast());
      QVERIFY(fast->toolTip().contains(
          QStringLiteral("fast decompile reads x86-64 code only")));
      const auto labels = view->findChildren<QLabel *>();
      QVERIFY(std::any_of(labels.cbegin(), labels.cend(),
                          [fast](const QLabel *label) {
                            return label->text().contains(fast->toolTip());
                          }));
      QCOMPARE(view->shownRepresentation(), QStringLiteral("source"));
    }
  }

  void staleCodeXrefQueriesDoNotOpenDialogs_data() {
    QTest::addColumn<QString>("change");
    for (const auto *change :
         {"function", "representation", "navigation", "session", "hidden"})
      QTest::newRow(change) << QString::fromLatin1(change);
  }

  void staleCodeXrefQueriesDoNotOpenDialogs() {
    QFETCH(QString, change);
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(writeFixture(directory, "xrefs-delayed.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    // IR has no pre-resolved source edit targets, so X resolves the name
    // asynchronously rather than using an address published with the text.
    bench.action(ActionId::ViewLowIR)->trigger();
    auto *view = bench.codeView(QStringLiteral("low"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(settled(code));
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    const QFontMetricsF metrics(Theme::instance().codeFont());
    code->setCursorLine(1);
    const int column = int(code->selectedText().indexOf("delayed_function"));
    QVERIFY(column >= 0);
    QTest::mouseClick(
        code->viewport(), Qt::LeftButton, {},
        QPoint(qRound(6 + (5 + column + 2) * metrics.horizontalAdvance('M')),
               qRound((1 - code->verticalScrollBar()->value() + 0.5) *
                      std::ceil(metrics.lineSpacing()))));
    QCOMPARE(code->currentToken(), QStringLiteral("delayed_function"));
    QTRY_VERIFY(code->hasFocus());
    QSignalSpy messages(&bench.session, &Session::message);
    bool dialogOpened = false;
    QTimer guard;
    connect(&guard, &QTimer::timeout, this, [&] {
      if (auto *dialog = visibleDialog(QStringLiteral("referencesDialog"))) {
        dialogOpened = true;
        dialog->reject();
      }
    });
    guard.start(5);
    bench.action(ActionId::JumpXrefOperand)->trigger();
    const auto started = [&] {
      for (const auto &row : messages)
        if (row.first().toString().contains("fixture delayed lookup started"))
          return true;
      return false;
    };
    QTRY_VERIFY(started());
    if (change == "function")
      view->showFunction(Base + 0x180);
    else if (change == "representation")
      view->setRepresentation(QStringLiteral("llvmc"));
    else if (change == "navigation")
      assembly->navigate(Base + 0x180);
    else if (change == "session")
      bench.session.closeFile();
    else
      view->hide();
    QTest::qWait(600);
    QVERIFY(!dialogOpened);
    QVERIFY(!QApplication::activeModalWidget());
    if (change == "session") {
      QVERIFY(!bench.session.loaded());
    } else {
      QCOMPARE(code->function(),
               std::optional<Address>(change == "function" ? Base + 0x180
                                                           : Base + 0x140));
      // Navigation reads its page from the worker; a slow runner may still
      // be on the way there.
      QTRY_COMPARE(assembly->currentFunction(),
                   std::optional<Address>(
                       change == "navigation" ? Base + 0x180 : Base + 0x140));
    }
  }

  void copyingCharacterSelections_data() {
    QTest::addColumn<QString>("view");
    QTest::addColumn<bool>("reverse");
    for (const QString view :
         {QStringLiteral("address"), QStringLiteral("assembly"),
          QStringLiteral("source"), QStringLiteral("go"),
          QStringLiteral("llvmc")}) {
      QTest::newRow(qPrintable(view + "-forward")) << view << false;
      QTest::newRow(qPrintable(view + "-reverse")) << view << true;
    }
  }

  void outputLogClearsFromItsMenu() {
    Workbench bench;
    auto *output = bench.window->findChild<OutputWindow *>();
    QVERIFY(output);
    auto *log = output->findChild<QPlainTextEdit *>();
    QVERIFY(log);
    QCOMPARE(log->contextMenuPolicy(), Qt::CustomContextMenu);
    output->append(QStringLiteral("first line"));
    const auto action = [](const std::unique_ptr<QMenu> &menu,
                           const char *name) {
      return menu->findChild<QAction *>(QLatin1String(name));
    };
    std::unique_ptr<QMenu> menu(output->createLogMenu());
    QVERIFY(action(menu, "outputCopy") && action(menu, "outputSelectAll"));
    QVERIFY(!action(menu, "outputCopy")->isEnabled());
    QVERIFY(action(menu, "outputClear")->isEnabled());
    action(menu, "outputSelectAll")->trigger();
    QVERIFY(log->textCursor().hasSelection());
    menu.reset(output->createLogMenu());
    QVERIFY(action(menu, "outputCopy")->isEnabled());
    action(menu, "outputClear")->trigger();
    QVERIFY(log->document()->isEmpty());
    // An empty log has nothing to clear.
    menu.reset(output->createLogMenu());
    QVERIFY(!action(menu, "outputClear")->isEnabled());
  }

  void outputButtonsLeaveTheCommandDraftAndHistoryAlone() {
    Workbench bench;
    auto *output = bench.window->findChild<OutputWindow *>();
    QVERIFY(output);
    auto *log = output->findChild<QPlainTextEdit *>();
    auto *line = output->findChild<QLineEdit *>("outputCommand");
    auto *help = output->findChild<QToolButton *>("outputHelp");
    auto *clear = output->findChild<QToolButton *>("outputClearButton");
    QVERIFY(log && line && help && clear);
    QVERIFY(!help->accessibleName().isEmpty() &&
            !clear->accessibleName().isEmpty());
    QVERIFY(!help->icon().isNull() && !clear->icon().isNull());
    const auto history = QSettings().value("output/history");
    const auto draft = QStringLiteral("42 + 17");
    line->setText(draft);
    log->clear();
    QVERIFY(!clear->isEnabled());
    help->click();
    QVERIFY(log->toPlainText().contains("Commands:"));
    QVERIFY(clear->isEnabled());
    QCOMPARE(line->text(), draft);
    clear->click();
    QVERIFY(log->document()->isEmpty());
    QVERIFY(!clear->isEnabled());
    QCOMPARE(line->text(), draft);
    QCOMPARE(QSettings().value("output/history"), history);
    output->run("help");
    QVERIFY(log->toPlainText().startsWith("> help\nCommands:"));
    QCOMPARE(log->document()
                 ->begin()
                 .begin()
                 .fragment()
                 .charFormat()
                 .foreground()
                 .color(),
             Theme::instance().chrome("RowIconNavigation"));
    output->run("clear");
    QVERIFY(!clear->isEnabled());
  }

  void statusBarKeepsTheFileWithTemporaryMessages() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "status-labels.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *bar = bench.window->statusBar();
    auto *direction = bar->findChild<QLabel *>("searchDirectionStatus");
    auto *disk = bar->findChild<QLabel *>("diskStatus");
    auto *file = bar->findChild<QLabel *>("fileStatus");
    QVERIFY(direction && disk && file);
    QTRY_VERIFY(!disk->text().isEmpty());
    QTRY_VERIFY(!file->text().isEmpty());
    QVERIFY(!file->toolTip().isEmpty());
    const auto summary = file->text();
    bar->showMessage("Saving");
    QTRY_VERIFY(!direction->isVisible() && !disk->isVisible());
    QVERIFY(file->isVisible());
    QCOMPARE(file->text(), summary);
    bar->clearMessage();
    QTRY_VERIFY(direction->isVisible() && disk->isVisible());
    const int minimum = bar->minimumSizeHint().width();
    const auto longName = QString(300, 'x') + QStringLiteral(" · read-only");
    file->setText(longName);
    bench.window->resize(640, 600);
    QTRY_VERIFY(file->width() < file->sizeHint().width());
    QCOMPARE(file->text(), longName);
    QVERIFY(bar->minimumSizeHint().width() <= minimum);
    QVERIFY(direction->width() >= direction->sizeHint().width());
    QVERIFY(disk->width() >= disk->sizeHint().width());
  }

  void outputLogFollowsTheTheme_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("dark-to-light") << true;
    QTest::newRow("light-to-dark") << false;
  }

  void outputLogFollowsTheTheme() {
    // Lines written before a theme change take the new theme's colors: the
    // dark theme's light gray all but vanished on the light theme's white.
    QFETCH(bool, dark);
    auto &theme = Theme::instance();
    const auto previous = theme.mode();
    const auto restoreTheme = qScopeGuard([&] { theme.setMode(previous); });
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    theme.apply();
    Workbench bench;
    auto *output = bench.window->findChild<OutputWindow *>();
    QVERIFY(output);
    auto *log = output->findChild<QPlainTextEdit *>();
    QVERIFY(log);
    log->clear();
    output->append(QStringLiteral("plain"));
    output->append(QStringLiteral("warning\ncontinued"), 1);
    output->append(QStringLiteral("error"), 2);
    // Icons are painted alongside the log, never inserted into its text.
    const auto original = QStringLiteral("plain\nwarning\ncontinued\nerror");
    QCOMPARE(log->toPlainText(), original);
    const auto written = [log] {
      QList<QColor> colors;
      for (auto block = log->document()->begin(); block.isValid();
           block = block.next())
        colors << block.begin().fragment().charFormat().foreground().color();
      return colors;
    };
    const auto levels = [&theme] {
      return QList<QColor>{
          theme.color(ColorRole::CodeDefault), theme.chrome("IconWarning"),
          theme.chrome("IconWarning"), theme.chrome("IconError")};
    };
    QCOMPARE(written(), levels());
    const auto before = written();
    theme.setMode(dark ? Theme::Mode::Light : Theme::Mode::Dark);
    QCOMPARE(written(), levels());
    QVERIFY(written() != before);
    QCOMPARE(log->toPlainText(), original);
  }

  void copyingCharacterSelections() {
    QFETCH(QString, view);
    QFETCH(bool, reverse);
    QTemporaryDir directory;
    Workbench bench;
    const auto path = writeFixture(directory, view == QLatin1String("go")
                                                  ? "pseudocode-go.bin"
                                                  : "fixture.bin");
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    const QFont font = Theme::instance().codeFont();
    const QFontMetricsF metrics(font);
    const int height = int(std::ceil(metrics.lineSpacing()));
    const qreal width = metrics.horizontalAdvance(QLatin1Char('M'));
    QAbstractScrollArea *text = nullptr;
    QString row;
    int first = 0, last = 0, y = 0, left = 0;
    if (view == QLatin1String("address") || view == QLatin1String("assembly")) {
      auto *listing = bench.window->disassembly()->listing();
      QTRY_VERIFY(listing->cursorLine());
      listing->setShowPrefixes(view == QLatin1String("address"));
      listing->horizontalScrollBar()->setValue(0);
      left = int(std::ceil(width * 7)) + 6;
      // Pick a visible row by the same native mouse input a user uses.
      for (y = height / 2; y < listing->viewport()->height(); y += height) {
        QTest::mouseClick(listing->viewport(), Qt::LeftButton, Qt::NoModifier,
                          QPoint(left, y));
        if (!listing->cursorLine())
          continue;
        row = view == QLatin1String("address")
                  ? listing->cursorLine()->prefix
                  : listing->cursorLine()->styled.text;
        if (row.size() >= 8)
          break;
      }
      QVERIFY(row.size() >= 8);
      first = view == QLatin1String("address") ? int(row.size()) - 8 : 2;
      last = view == QLatin1String("address") ? int(row.size()) : 6;
      text = listing;
    } else {
      const QString representation = view == QLatin1String("llvmc")
                                         ? QStringLiteral("llvmc")
                                         : QStringLiteral("source");
      bench.action(ActionId::ViewPseudocode)->trigger();
      auto *codeView = bench.codeView(QStringLiteral("source"));
      QVERIFY(codeView);
      codeView->setRepresentation(representation);
      auto *code = codeView->text();
      QTRY_VERIFY_WITH_TIMEOUT(settled(code) && code->lineCount() > 3,
                               OpenTimeoutMs);
      if (view == QLatin1String("llvmc"))
        QVERIFY(code->preludeFolded());
      const QString token = view == QLatin1String("go")
                                ? QStringLiteral("int64")
                                : QStringLiteral("code");
      int line = 1;
      for (; line < std::min(50, code->lineCount()); ++line) {
        code->setCursorLine(line);
        row = code->selectedText();
        first = int(row.indexOf(token));
        if (first >= 0)
          break;
      }
      QVERIFY(first >= 0);
      last = first + int(token.size());
      y = (line - code->verticalScrollBar()->value()) * height + height / 2;
      left = 6 +
             int((std::max(3, int(QString::number(code->lineCount()).size())) +
                  2) *
                 width) -
             code->horizontalScrollBar()->value();
      text = code;
    }
    QTextLayout layout(row, font);
    layout.beginLayout();
    const auto line = layout.createLine();
    layout.endLayout();
    const QPoint begin(left + qRound(line.cursorToX(first)), y);
    const QPoint end(left + qRound(line.cursorToX(last)), y);
    dragText(text->viewport(), reverse ? end : begin, reverse ? begin : end);
    const QString expected = row.mid(first, last - first);
    clearClipboard();
    QTest::keyClick(text, Qt::Key_C, Qt::ControlModifier);
    QCOMPARE(clipboardText(), expected);
    clearClipboard();
    bench.action(ActionId::EditCopy)->trigger();
    QCOMPARE(clipboardText(), expected);
    // A right click must keep the selection for context-menu copying.
    QTest::mouseClick(text->viewport(), Qt::RightButton, Qt::NoModifier, end);
    bench.action(ActionId::EditCopy)->trigger();
    QCOMPARE(clipboardText(), expected);
    // Keyboard selection uses the same character boundaries as mouse dragging.
    QTest::keyClick(text, Qt::Key_Home);
    for (int i = 0; i < 3; ++i)
      QTest::keyClick(
          text, view == QLatin1String("address") ? Qt::Key_Left : Qt::Key_Right,
          Qt::ShiftModifier);
    QTest::keyClick(text, Qt::Key_C, Qt::ControlModifier);
    QCOMPARE(clipboardText(), view == QLatin1String("address")
                                  ? (row + QLatin1Char(' ')).right(3)
                                  : row.left(3));
    if (view != QLatin1String("address")) {
      QTest::keyClick(text, Qt::Key_Home);
      QTest::keyClick(text, Qt::Key_Right);
      QTest::keyClick(text, Qt::Key_Right);
      QTest::keyClick(text, Qt::Key_Down);
      const QString next =
          qobject_cast<CodeText *>(text)
              ? qobject_cast<CodeText *>(text)->selectedText()
              : qobject_cast<ListingView *>(text)->selectedText();
      QTest::keyClick(text, Qt::Key_Up);
      QTest::keyClick(text, Qt::Key_Home);
      QTest::keyClick(text, Qt::Key_Right);
      QTest::keyClick(text, Qt::Key_Right);
      QTest::keyClick(text, Qt::Key_Down, Qt::ShiftModifier);
      QTest::keyClick(text, Qt::Key_C, Qt::ControlModifier);
      QCOMPARE(clipboardText(), row.mid(2) + QLatin1Char('\n') + next.left(2));
    }
  }

  void clickingAnAddressPrefixSelectsItsWord() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(writeFixture(directory, "fixture.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    auto *listing = bench.window->disassembly()->listing();
    QTRY_VERIFY(listing->cursorLine());
    listing->horizontalScrollBar()->setValue(0);
    auto *viewport = listing->viewport();
    const QFontMetricsF metrics(Theme::instance().codeFont());
    const int height = int(std::ceil(metrics.lineSpacing()));
    const qreal width = metrics.horizontalAdvance(QLatin1Char('M'));
    const int gutter = int(std::ceil(width * 7));
    const qreal left =
        gutter + ::neverd::limits::gui_config::kListingViewTextMargin;
    // The boundary before character \p at of \p text drawn from the prefix's
    // left, and the middle of that character.
    const auto before = [&](const QString &text, int at, int y) {
      return QPoint(qRound(left + metrics.horizontalAdvance(text.left(at))), y);
    };
    const auto on = [&](const QString &text, int at, int y) {
      return QPoint(
          qRound(left + (metrics.horizontalAdvance(text.left(at)) +
                         metrics.horizontalAdvance(text.left(at + 1))) /
                            2),
          y);
    };
    const auto click = [viewport](Qt::MouseButton button, QPoint at) {
      QTest::mouseClick(viewport, button, Qt::NoModifier, at);
    };
    // What Copy leaves on the clipboard, which holds `kept` before.
    const QString kept = QStringLiteral("clipboard before Copy");
    const auto copied = [&] {
      setClipboard(kept);
      QTest::keyClick(listing, Qt::Key_C, Qt::ControlModifier);
      const QString keyed = clipboardText();
      setClipboard(kept);
      bench.action(ActionId::EditCopy)->trigger();
      const QString command = clipboardText();
      return keyed == command ? keyed : keyed + QStringLiteral(" | ") + command;
    };
    const auto rowAt = [&](int y) {
      click(Qt::LeftButton, QPoint(gutter / 2, y));
      return listing->cursorLine() ? listing->cursorLine()->prefix : QString();
    };
    const int y = height / 2 + height;
    const QString prefix = rowAt(y);
    const int colon = int(prefix.lastIndexOf(QLatin1Char(':')));
    QVERIFY2(colon > 0, qPrintable(prefix));
    const QString region = prefix.left(colon);
    const QString address = prefix.mid(colon + 1);
    QVERIFY2(address.contains(QRegularExpression("^[0-9A-F]{16}$")),
             qPrintable(prefix));
    QVERIFY(std::all_of(region.begin(), region.end(), isTokenCharacter));
    // The gutter click that picked the row selects nothing.
    QCOMPARE(listing->selectedText(), listing->currentLineText());

    click(Qt::LeftButton, on(prefix, colon + 1 + int(address.size()) / 2, y));
    QCOMPARE(listing->selectedText(), address);
    QCOMPARE(copied(), address);
    click(Qt::LeftButton, on(prefix, colon / 2, y));
    QCOMPARE(listing->selectedText(), region);
    QCOMPARE(copied(), region);
    // Beside the words, the colon and the gap before the body select
    // nothing, and Copy leaves the clipboard as it was.
    click(Qt::LeftButton, on(prefix, colon, y));
    QCOMPARE(listing->selectedText(), listing->currentLineText());
    QCOMPARE(copied(), kept);
    click(Qt::LeftButton, on(prefix + QLatin1Char(' '), int(prefix.size()), y));
    QCOMPARE(listing->selectedText(), listing->currentLineText());
    QCOMPARE(copied(), kept);

    // A right click selects the address for the context menu's Copy.
    const int next = y + height;
    const QString nextPrefix = rowAt(next);
    QCOMPARE(nextPrefix.lastIndexOf(QLatin1Char(':')), colon);
    click(Qt::RightButton, on(nextPrefix, int(nextPrefix.size()) - 1, next));
    QCOMPARE(listing->selectedText(), nextPrefix.mid(colon + 1));
    QCOMPARE(copied(), nextPrefix.mid(colon + 1));
    // A drag inside the address keeps just the characters it covers.
    dragText(viewport, before(nextPrefix, colon + 2, next),
             before(nextPrefix, colon + 5, next));
    QCOMPARE(listing->selectedText(), nextPrefix.mid(colon + 2, 3));
    QCOMPARE(copied(), nextPrefix.mid(colon + 2, 3));
  }

  void copyTakesTheHighlightedWord_data() {
    QTest::addColumn<QString>("view");
    for (const QString view :
         {QStringLiteral("listing"), QStringLiteral("graph"),
          QStringLiteral("pseudocode")})
      QTest::newRow(qPrintable(view)) << view;
  }

  void copyTakesTheHighlightedWord() {
    // As in IDA, Copy without a selection takes the word under the cursor,
    // which the highlight marks as the cursor moves by mouse or keys; on
    // blank space it leaves the clipboard as it was.
    QFETCH(QString, view);
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(writeFixture(directory, "fixture.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    // function_5's blocks hold instructions with operands (`push rbx`).
    const Address function =
        Base + (view == QLatin1String("graph") ? 0x50 : 0x140);
    assembly->navigate(function);
    QTRY_COMPARE(assembly->currentFunction(), std::optional<Address>(function));
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    QWidget *text = nullptr, *surface = nullptr;
    std::function<QString()> row, selected;
    std::function<QRect()> caret;
    std::function<void()> home;
    ListingView *listing = nullptr;
    if (view == QLatin1String("listing")) {
      listing = assembly->listing();
      QTRY_VERIFY(listing->cursorLine());
      text = listing;
      surface = listing->viewport();
      row = [listing] { return listing->cursorLine()->styled.text; };
      selected = [listing] { return listing->selectedText(); };
      caret = [listing] { return listing->cursorViewportRect(); };
      home = [listing] { QTest::keyClick(listing, Qt::Key_Home); };
    } else if (view == QLatin1String("graph")) {
      assembly->setGraphMode(true);
      auto *graph = assembly->graph();
      QTRY_VERIFY(assembly->graphMode() && graph->loaded());
      text = surface = graph;
      row = [graph] { return graph->currentRowText(); };
      caret = [graph] { return graph->cursorViewportRect(); };
      // A graph row has no Home of its own; Left stops at its start.
      home = [graph] {
        for (int i = 0; i < 200; ++i)
          QTest::keyClick(graph, Qt::Key_Left);
      };
    } else {
      bench.action(ActionId::ViewPseudocode)->trigger();
      auto *code = bench.codeView("source")->text();
      QTRY_VERIFY_WITH_TIMEOUT(code->complete(), OpenTimeoutMs);
      text = code;
      surface = code->viewport();
      row = [code] { return code->selectedText(); };
      selected = [code] { return code->selectedText(); };
      caret = [code] { return code->cursorViewportRect(); };
      home = [code] { QTest::keyClick(code, Qt::Key_Home); };
    }
    text->setFocus();
    QTRY_VERIFY(text->hasFocus());
    if (view == QLatin1String("graph"))
      QTest::keyClick(text, Qt::Key_1);
    // What Copy leaves on the clipboard, which holds `kept` before.
    const QString kept = QStringLiteral("clipboard before Copy");
    const auto copied = [&] {
      setClipboard(kept);
      QTest::keyClick(text, Qt::Key_C, Qt::ControlModifier);
      const QString keyed = clipboardText();
      setClipboard(kept);
      bench.action(ActionId::EditCopy)->trigger();
      const QString command = clipboardText();
      return keyed == command ? keyed : keyed + QStringLiteral(" | ") + command;
    };
    // Words are runs of token characters; a blank column has none beside it.
    const auto words = [](const QString &shown) {
      QList<std::pair<int, int>> found;
      for (int at = 0; at < shown.size();) {
        int end = at;
        while (end < shown.size() && isTokenCharacter(shown.at(end)))
          ++end;
        if (end - at >= 2)
          found.append({at, end});
        at = std::max(end, at + 1);
      }
      return found;
    };
    const auto blankColumn = [](const QString &shown) {
      for (int at = 1; at < shown.size(); ++at)
        if (!isTokenCharacter(shown.at(at - 1)) &&
            !isTokenCharacter(shown.at(at)))
          return at;
      return -1;
    };
    QString current;
    for (int i = 0; i < 40; ++i) {
      current = row();
      if (words(current).size() >= 2 && blankColumn(current) > 0)
        break;
      QTest::keyClick(text, Qt::Key_Down);
    }
    const auto found = words(current);
    const int blank = blankColumn(current);
    QVERIFY2(found.size() >= 2 && blank > 0, qPrintable(current));
    const QString first =
        current.mid(found[0].first, found[0].second - found[0].first);
    const QString second =
        current.mid(found[1].first, found[1].second - found[1].first);
    // The caret's place at a column of the row, reached by keys.
    const auto place = [&](int column) {
      home();
      for (int i = 0; i < column; ++i)
        QTest::keyClick(text, Qt::Key_Right);
      return caret();
    };
    const auto click = [&](Qt::MouseButton button, const QRect &at) {
      home();
      QTest::mouseClick(surface, button, Qt::NoModifier,
                        QPoint(at.x() + 1, at.center().y()));
    };
    const QRect onFirst = place(found[0].first + 1);
    const QRect onSecond = place(found[1].first + 1);
    const QRect onBlank = place(blank);

    click(Qt::LeftButton, onFirst);
    QCOMPARE(copied(), first);
    if (listing)
      QCOMPARE(ListingViewTestAccess::highlight(*listing), first);
    // Keys carry the highlight, and Copy, to the word they reach.
    for (int i = found[0].first; i < found[1].first; ++i)
      QTest::keyClick(text, Qt::Key_Right);
    QCOMPARE(copied(), second);
    if (listing)
      QCOMPARE(ListingViewTestAccess::highlight(*listing), second);
    // Blank space, reached by keys or by a click, copies nothing.
    place(blank);
    QCOMPARE(copied(), kept);
    if (listing)
      QVERIFY(ListingViewTestAccess::highlight(*listing).isEmpty());
    click(Qt::LeftButton, onBlank);
    QCOMPARE(copied(), kept);
    // A right click marks the word for the context menu's Copy.
    click(Qt::RightButton, onSecond);
    QCOMPARE(copied(), second);
    // A selection wins over the word.
    if (selected) {
      click(Qt::LeftButton, onFirst);
      QTest::keyClick(text, Qt::Key_End, Qt::ShiftModifier);
      const QString selection = selected();
      QVERIFY(selection.size() > first.size());
      QCOMPARE(copied(), selection);
    }
  }

  void pseudocodeSplitsMemberAccesses_data() {
    QTest::addColumn<QString>("fixture");
    QTest::addColumn<QString>("access");
    QTest::newRow("c") << QStringLiteral("local-types.bin")
                       << QStringLiteral("Links.Flink");
    QTest::newRow("go") << QStringLiteral("pseudocode-go.bin")
                        << QStringLiteral("main.main");
  }

  void pseudocodeSplitsMemberAccesses() {
    // Each word of a member access or qualified name copies alone, whatever
    // language the pseudocode reads in.
    QFETCH(QString, fixture);
    QFETCH(QString, access);
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(writeFixture(directory, fixture));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    // function_7 reads its parameter's members once it is a _DEVICE *.
    const bool device = fixture == QLatin1String("local-types.bin");
    const Address entry = Base + (device ? 0x70 : 0x140);
    if (device)
      bench.session.editFunction(
          entry,
          {{"type", "int64_t function_7(_DEVICE *Device, int64_t arg1)"}});
    auto *assembly = bench.window->disassembly();
    assembly->navigate(entry);
    QTRY_COMPARE(assembly->currentFunction(), std::optional<Address>(entry));
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY_WITH_TIMEOUT(
        code->complete() && code->allText().contains(access), OpenTimeoutMs);
    // Ctrl+C with the cursor in the row holding the access, at a column of
    // \p needle.
    const auto copyAt = [&](const QString &needle, int offset) {
      code->setFocus();
      for (int line = 0; line < code->lineCount(); ++line) {
        code->setCursorLine(line);
        if (code->selectedText().contains(access))
          break;
      }
      const int column = int(code->selectedText().indexOf(needle)) + offset;
      QTest::keyClick(code, Qt::Key_Home);
      for (int i = 0; i < column; ++i)
        QTest::keyClick(code, Qt::Key_Right);
      clearClipboard();
      QTest::keyClick(code, Qt::Key_C, Qt::ControlModifier);
      return clipboardText();
    };
    const int dot = int(access.indexOf(QLatin1Char('.')));
    QCOMPARE(copyAt(access, 1), access.left(dot));
    QCOMPARE(copyAt(access, dot + 2), access.mid(dot + 1));
    if (device)
      QCOMPARE(copyAt(QStringLiteral("Device->"), 1), QStringLiteral("Device"));
  }

  void lockedHighlightsStayAcrossMovesAndViews() {
    // IDA's Lock highlight keeps words colored as the cursor moves on:
    // Ctrl+Alt+1..8 lock or free a color and Ctrl+Alt+0 takes the first free
    // one, from the disassembly or a code window.
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(writeFixture(directory, "fixture.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x50);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x50));
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    auto *listing = assembly->listing();
    QTRY_VERIFY(listing->cursorLine());
    listing->setFocus();
    QTRY_VERIFY(listing->hasFocus());
    const auto &locks = bench.session.highlightLocks();
    const auto key = [](QWidget *view, Qt::Key digit) {
      QTest::keyClick(view, digit, Qt::ControlModifier | Qt::AltModifier);
    };
    // The cursor on `rbx` of function_5's `push rbx`.
    for (int i = 0; i < 40 && !listing->cursorLine()->styled.text.contains(
                                  QStringLiteral("rbx"));
         ++i)
      QTest::keyClick(listing, Qt::Key_Down);
    const QString row = listing->cursorLine()->styled.text;
    const int at = int(row.indexOf(QStringLiteral("rbx")));
    QVERIFY2(at >= 0, qPrintable(row));
    QTest::keyClick(listing, Qt::Key_Home);
    for (int i = 0; i <= at; ++i)
      QTest::keyClick(listing, Qt::Key_Right);
    QCOMPARE(listing->currentToken(), QStringLiteral("rbx"));
    key(listing, Qt::Key_1);
    QCOMPARE(locks.word(0), QStringLiteral("rbx"));
    // The word keeps its color with the cursor gone from it.
    const QRect onWord = listing->cursorViewportRect();
    QTest::keyClick(listing, Qt::Key_Home);
    const QImage shown = listing->viewport()->grab().toImage();
    const qreal ratio = shown.devicePixelRatio();
    QCOMPARE(shown.pixelColor(int(onWord.x() * ratio),
                              int((onWord.y() + 1) * ratio)),
             Theme::instance().color(ColorRole::HighlightLock1));
    QTest::keyClick(listing, Qt::Key_Down);
    QCOMPARE(locks.word(0), QStringLiteral("rbx"));
    key(listing, Qt::Key_1);
    QVERIFY(locks.word(0).isEmpty());
    QTest::keyClick(listing, Qt::Key_Up);
    QTest::keyClick(listing, Qt::Key_Home);
    for (int i = 0; i <= at; ++i)
      QTest::keyClick(listing, Qt::Key_Right);
    QCOMPARE(listing->currentToken(), QStringLiteral("rbx"));
    key(listing, Qt::Key_0);
    QCOMPARE(locks.word(0), QStringLiteral("rbx"));

    // A code window locks the word under its own cursor.
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *code = bench.codeView(QStringLiteral("source"))->text();
    QTRY_VERIFY_WITH_TIMEOUT(code->complete(), OpenTimeoutMs);
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    code->setCursorLine(0);
    const int word = int(code->selectedText().indexOf(QStringLiteral("code")));
    QVERIFY2(word >= 0, qPrintable(code->selectedText()));
    QTest::keyClick(code, Qt::Key_Home);
    for (int i = 0; i <= word; ++i)
      QTest::keyClick(code, Qt::Key_Right);
    QCOMPARE(code->cursorWord(), QStringLiteral("code"));
    key(code, Qt::Key_2);
    QCOMPARE(locks.word(1), QStringLiteral("code"));
    QCOMPARE(locks.word(0), QStringLiteral("rbx"));

    // Search > Lock highlight lists the commands, each color with its swatch.
    auto *menu =
        bench.window->findChild<QMenu *>(QStringLiteral("menuLockHighlight"));
    QVERIFY(menu);
    QStringList commands;
    for (auto *action : menu->actions())
      if (!action->isSeparator()) {
        commands.append(
            action->shortcut().toString(QKeySequence::PortableText));
        QVERIFY(!action->icon().isNull());
      }
    QCOMPARE(commands, (QStringList{"Ctrl+Alt+0", "Ctrl+Alt+1", "Ctrl+Alt+2",
                                    "Ctrl+Alt+3", "Ctrl+Alt+4", "Ctrl+Alt+5",
                                    "Ctrl+Alt+6", "Ctrl+Alt+7", "Ctrl+Alt+8"}));

    // Closing the file frees every color.
    bench.session.closeFile();
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(locks.word(0).isEmpty());
    QVERIFY(locks.word(1).isEmpty());
  }

  void graphEdgesSelectAndShowTheirOtherEnd() {
    // As in IDA, a click on a graph edge selects it and a hover shows the
    // block at its far end: where it comes from beside its arrow, where it
    // goes elsewhere.
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(writeFixture(directory, "fixture.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    // function_6 branches around a push and joins again.
    assembly->navigate(Base + 0x60);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x60));
    assembly->setGraphMode(true);
    auto *graph = assembly->graph();
    QTRY_VERIFY(assembly->graphMode() && graph->loaded());
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    graph->setFocus();
    QTest::keyClick(graph, Qt::Key_1);
    // The middle of the longest segment of an edge with both ends.
    int chosen = -1;
    QPointF first, second;
    qreal longest = 0;
    for (int e = 0; e < graph->edges().size(); ++e) {
      const auto &edge = graph->edges()[e];
      if (edge.from < 0 || edge.to < 0)
        continue;
      for (int i = 1; i < edge.points.size(); ++i) {
        const QPointF step = edge.points[i] - edge.points[i - 1];
        if (const qreal length = std::hypot(step.x(), step.y());
            length > longest) {
          longest = length;
          chosen = e;
          first = edge.points[i - 1];
          second = edge.points[i];
        }
      }
    }
    QVERIFY(chosen >= 0 && longest > 20);
    const auto edge = graph->edges()[chosen];
    // A scene point, brought into view, in the graph's coordinates.
    const auto widgetOf = [graph](QPointF scene) {
      graph->centerOn(scene);
      const QRectF view = graph->visibleScene();
      const qreal scale = graph->width() / view.width();
      return QPoint(qRound((scene.x() - view.left()) * scale),
                    qRound((scene.y() - view.top()) * scale));
    };
    // A point on the edge a little way from \p end toward \p next.
    const auto beside = [](QPointF end, QPointF next) {
      QPointF along = next - end;
      const qreal length = std::hypot(along.x(), along.y());
      return end + along / length * std::min<qreal>(12, length / 2);
    };
    QTest::mouseClick(graph, Qt::LeftButton, Qt::NoModifier,
                      widgetOf((first + second) / 2));
    QCOMPARE(graph->selectedEdge(), std::optional<int>(chosen));

    const auto &source = graph->nodes()[edge.from];
    const auto &target = graph->nodes()[edge.to];
    const QString from = graph->hintAt(widgetOf(
        beside(edge.points.back(), edge.points[edge.points.size() - 2])));
    QVERIFY2(from.startsWith(QStringLiteral("<b>From ")), qPrintable(from));
    QVERIFY2(from.contains(source.rows.back().styled.text.toHtmlEscaped()),
             qPrintable(from));
    const QString to =
        graph->hintAt(widgetOf(beside(edge.points.front(), edge.points[1])));
    QVERIFY2(to.startsWith(QStringLiteral("<b>To ") +
                           displayAddress(target.start, 16)),
             qPrintable(to));
    QVERIFY2(to.contains(target.rows.front().styled.text.toHtmlEscaped()),
             qPrintable(to));
    // A hover asks for the same hint.
    const QPoint near = widgetOf(beside(edge.points.front(), edge.points[1]));
    QHelpEvent help(QEvent::ToolTip, near, graph->mapToGlobal(near));
    QApplication::sendEvent(graph, &help);
    QVERIFY(help.isAccepted());

    // A click on a block lets the edge go.
    QTest::mouseClick(graph, Qt::LeftButton, Qt::NoModifier,
                      widgetOf(source.box.center()));
    QVERIFY(!graph->selectedEdge());
  }

  void tabFromCodeUsesSelectedInstruction_data() {
    QTest::addColumn<QString>("representation");
    QTest::addColumn<bool>("native");
    QTest::addColumn<bool>("graph");
    QTest::newRow("pseudocode") << QStringLiteral("source") << false << false;
    QTest::newRow("llvm-c") << QStringLiteral("llvmc") << false << false;
    QTest::newRow("low-ir") << QStringLiteral("low") << false << false;
    QTest::newRow("high-ir") << QStringLiteral("high") << false << false;
    QTest::newRow("pseudocode-graph")
        << QStringLiteral("source") << false << true;
    if (!qEnvironmentVariable("NEVERD_CODE_NAV_WORKER").isEmpty() &&
        !qEnvironmentVariable("NEVERD_CODE_NAV_FILE").isEmpty()) {
      QTest::newRow("native-pseudocode")
          << QStringLiteral("source") << true << false;
      QTest::newRow("native-llvm-c")
          << QStringLiteral("llvmc") << true << false;
      QTest::newRow("native-high-ir")
          << QStringLiteral("high") << true << false;
      QTest::newRow("native-pseudocode-graph")
          << QStringLiteral("source") << true << true;
    }
  }

  void tabFromCodeUsesSelectedInstruction() {
    QFETCH(QString, representation);
    QFETCH(bool, native);
    QFETCH(bool, graph);
    QTemporaryDir directory;
    Workbench bench(native ? qEnvironmentVariable("NEVERD_CODE_NAV_WORKER")
                           : QString::fromLocal8Bit(TEST_WORKER));
    const auto path =
        native
            ? qEnvironmentVariable("NEVERD_CODE_NAV_FILE")
            : writeFixture(directory, QStringLiteral("code-edits-mapped.bin"));
    if (native)
      bench.window->setAsksForDebugInfo(false);
    LoadDialogAcceptor acceptLoad;
    bench.window->openFile(path);
    QTRY_VERIFY2_WITH_TIMEOUT(bench.session.loaded(),
                              qPrintable(bench.session.lastError()),
                              native ? NativeOpenTimeoutMs : OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    auto *functions = bench.functions();
    QTRY_VERIFY(functions && functions->model().total() >= 2);
    const auto function =
        native ? *functions->model().addressAt(0) : Base + 0x140;
    const auto other = native ? *functions->model().addressAt(1) : Base + 0x180;
    assembly->navigate(function);
    QTRY_COMPARE(assembly->currentFunction(), std::optional<Address>(function));
    if (graph) {
      assembly->setGraphMode(true);
      QTRY_VERIFY(assembly->graphMode() && assembly->graph()->loaded());
    }
    bench
        .action(representation == QLatin1String("low")    ? ActionId::ViewLowIR
                : representation == QLatin1String("high") ? ActionId::ViewHighIR
                : representation == QLatin1String("llvmc")
                    ? ActionId::ViewLLVMC
                    : ActionId::ViewPseudocode)
        ->trigger();
    auto *view = bench.codeView(representation);
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(settled(code) && code->lineCount() > 2);
    code->setPreludeFolded(false);
    bool queryRow = false;
    if (native) {
      code->setCursorLine(0);
      queryRow = code->findText(representation == QLatin1String("llvmc")
                                    ? QStringLiteral("\"cpuid\"")
                                    : QStringLiteral("__cpuid"),
                                true);
      QVERIFY(queryRow || code->findText(QStringLiteral("return "), true));
    } else
      code->setCursorLine(2);
    const auto target = code->currentAddress();
    QVERIFY(target.has_value());
    QVERIFY(*target != function);
    if (native) {
      bool decoded = false;
      bench.session.read(
          "disasm", {{"address", hexAddress(*target)}, {"limit", 1}}, code,
          [&](const QJsonObject &p) {
            const auto rows = p.value("items").toArray();
            decoded = !rows.isEmpty() &&
                      addressValue(rows.first().toObject().value("address")) ==
                          target;
            if (queryRow)
              decoded = decoded && rows.first().toObject().value("mnemonic") ==
                                       QLatin1String("cpuid");
          });
      QTRY_VERIFY(decoded);
    } else
      QCOMPARE(target, std::optional<Address>(function + 2));
    // Clicks and arrow keys move the source cursor and take the assembly
    // cursor to the row's instruction, leaving the focus and the jump
    // history where they are.
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    const bool back = assembly->canGoBack();
    const bool forward = assembly->canGoForward();
    if (!native) {
      code->setCursorLine(0);
      assembly->navigate(function, false);
      QTRY_COMPARE(assembly->currentAddress(),
                   std::optional<Address>(function));
      const int height = int(
          std::ceil(QFontMetricsF(Theme::instance().codeFont()).lineSpacing()));
      QTest::mouseClick(code->viewport(), Qt::LeftButton, {},
                        QPoint(100, 2 * height + height / 2));
      QCOMPARE(code->currentAddress(), target);
      QTRY_COMPARE(assembly->currentAddress(), target);
    }
    assembly->navigate(function, false);
    QTRY_COMPARE(assembly->currentAddress(), std::optional<Address>(function));
    QTest::keyClick(code, Qt::Key_Right);
    QTRY_COMPARE(assembly->currentAddress(), target);
    QVERIFY(code->hasFocus());
    QCOMPARE(assembly->canGoBack(), back);
    QCOMPARE(assembly->canGoForward(), forward);
    // Assembly navigation leaves this unpinned source on its own function.
    assembly->navigate(other);
    QTRY_COMPARE(assembly->currentFunction(), std::optional<Address>(other));
    QTest::qWait(300);
    QCOMPARE(code->function(), std::optional<Address>(function));
    QCOMPARE(code->currentAddress(), target);
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    QTest::keyClick(code, Qt::Key_Tab);
    QTRY_COMPARE(assembly->currentAddress(), target);
    QTRY_VERIFY(!code->hasFocus());
    QCOMPARE(code->function(), std::optional<Address>(function));
    // A reverse Tab must select the mapped row, rather than simply show the
    // function. Changing the source cursor first disproves a focus-only fix.
    code->setCursorLine(0);
    QVERIFY(!code->currentAddress());
    QCOMPARE(assembly->currentAddress(), target);
    assembly->focusContent();
    QTRY_VERIFY(assembly->isAncestorOf(QApplication::focusWidget()));
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
    QTRY_VERIFY(code->hasFocus());
    QTRY_COMPARE(code->currentAddress(), target);
    QCOMPARE(view->representation(), representation);
    if (native) {
      const auto capture = qEnvironmentVariable("NEVERD_CODE_NAV_CAPTURE_DIR");
      if (!capture.isEmpty())
        QVERIFY(bench.window->grab().save(capture + "/tab-" + representation +
                                          ".png"));
    }

    // A declaration has no instruction anchor; the fallback is explicit and
    // belongs to this source function, not the hidden assembly's function.
    code->setCursorLine(0);
    QVERIFY(!code->currentAddress());
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    QTest::keyClick(code, Qt::Key_Tab);
    QTRY_COMPARE(assembly->currentAddress(), std::optional<Address>(function));
  }

  void codeMenusKeepFrequentActionsOneClickAway() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(writeFixture(directory, "code-menu.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    const Address function = Base + 0x140;
    bench.window->disassembly()->navigate(function);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(function));
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    for (const auto id : {ActionId::ViewPseudocode, ActionId::ViewLowIR}) {
      const bool source = id == ActionId::ViewPseudocode;
      bench.window->disassembly()->focusContent();
      bench.action(id)->trigger();
      auto *view = bench.codeView(source ? QStringLiteral("source")
                                         : QStringLiteral("low"));
      QVERIFY(view);
      auto *code = view->text();
      QTRY_VERIFY(settled(code) && code->lineCount());
      code->setFocus();
      QTRY_VERIFY(code->hasFocus());
      bool seen = false;
      withCodeMenu(code, [&](QMenu *menu) {
        seen = true;
        const auto root = menu->actions();
        for (const auto command :
             {ActionId::JumpOperand, ActionId::EditRename,
              ActionId::EditSetType, ActionId::EditRepeatableComment,
              ActionId::EditBookmark, ActionId::EditCopy,
              ActionId::EditCopyAddress, ActionId::EditCopyLink})
          QVERIFY(root.contains(bench.action(command)));
        QVERIFY(
            root.contains(menu->findChild<QAction *>("codeJumpDisassembly")));
        QVERIFY(root.contains(menu->findChild<QAction *>("codeSelectAll")));
        QVERIFY(!root.contains(bench.action(ActionId::EditExportData)));
        QVERIFY(bench.action(ActionId::EditCopy)->icon().cacheKey() !=
                bench.action(ActionId::EditCopyAddress)->icon().cacheKey());
        auto *refs = menu->findChild<QMenu *>("codeReferences");
        QVERIFY(refs && root.contains(refs->menuAction()));
        for (const auto command :
             {ActionId::JumpXrefOperand, ActionId::JumpXrefsTo,
              ActionId::JumpXrefsFrom}) {
          QVERIFY(!root.contains(bench.action(command)));
          QVERIFY(refs->actions().contains(bench.action(command)));
        }
        auto *display = menu->findChild<QMenu *>("codeViewMenu");
        QVERIFY(display && root.contains(display->menuAction()));
        QVERIFY(
            display->actions().contains(bench.action(ActionId::OptionsFont)));
        QVERIFY(display->actions().contains(
            menu->findChild<QAction *>("codeSynchronize")));
        auto *variables = menu->findChild<QMenu *>("codeVariables");
        auto *optimization = menu->findChild<QMenu *>("codeOptimization");
        QCOMPARE(variables != nullptr, source);
        QCOMPARE(optimization != nullptr, source);
        if (source) {
          QVERIFY(root.contains(variables->menuAction()));
          QVERIFY(root.contains(optimization->menuAction()));
          const auto items = variables->actions();
          const auto call = items.indexOf(bench.action(ActionId::EditCallType));
          const auto reset =
              items.indexOf(bench.action(ActionId::EditResetVariables));
          QVERIFY(call >= 0 && reset > call &&
                  items.at(reset - 1)->isSeparator());
          auto *symbolic = optimization->findChild<QAction *>("sourceSymbolic");
          QVERIFY(symbolic && symbolic->isCheckable());
          QVERIFY(!root.contains(symbolic));
        }
        for (auto *action : root)
          if (auto *group = action->menu()) {
            QVERIFY(!group->isEmpty());
            QVERIFY(!action->icon().isNull());
          }
      });
      QVERIFY(seen);
    }
  }

  void contextMenusOfferTabWithItsKey() {
    // Tab's switch to the other pane is in both context menus with its key:
    // a code window's as Jump to disassembly, the disassembly's as Jump
    // to pseudocode.
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("code-numbers.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    const Address function = Base + 0x140;
    assembly->navigate(function);
    QTRY_COMPARE(assembly->currentFunction(), std::optional<Address>(function));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(settled(code) && code->lineCount() > 3);
    code->setPreludeFolded(false);
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    code->setCursorLine(3);
    assembly->navigate(function, false);
    QTRY_COMPARE(assembly->currentAddress(), std::optional<Address>(function));
    QString shown;
    bool jumpOffered = true;
    withCodeMenu(code, [&](QMenu *menu) {
      auto *cross =
          menu->findChild<QAction *>(QStringLiteral("codeJumpDisassembly"));
      QVERIFY(cross);
      shown = cross->text();
      // The disassembly's own wording would point back at this window.
      jumpOffered =
          menu->actions().contains(bench.action(ActionId::JumpPseudocode));
      cross->trigger();
    });
    QCOMPARE(shown,
             QStringLiteral("Jump to disassembly\t") +
                 QKeySequence(Qt::Key_Tab).toString(QKeySequence::NativeText));
    QVERIFY(!jumpOffered);
    QTRY_VERIFY(assembly->isAncestorOf(QApplication::focusWidget()));
    QTRY_COMPARE(assembly->currentAddress(),
                 std::optional<Address>(function + 6));

    QStringList texts;
    QTimer probe;
    connect(&probe, &QTimer::timeout, this, [&] {
      auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
      if (!menu)
        return;
      probe.stop();
      for (const QAction *action : menu->actions())
        texts << action->text();
      menu->close();
    });
    probe.start(5);
    emit assembly->contextMenuRequested(assembly->mapToGlobal(QPoint(40, 40)));
    QVERIFY(texts.contains(bench.action(ActionId::JumpPseudocode)->text()));
    QCOMPARE(bench.action(ActionId::JumpPseudocode)->shortcut(),
             QKeySequence(Qt::Key_Tab));
  }

  void generationCreatesIndependentWindows_data() {
    QTest::addColumn<int>("command");
    QTest::addColumn<QString>("representation");
    for (const auto &[action, representation] :
         {std::pair{ActionId::ViewPseudocode, "source"},
          {ActionId::ViewLLVMC, "llvmc"},
          {ActionId::ViewLowIR, "low"},
          {ActionId::ViewMedIR, "med"},
          {ActionId::ViewHighIR, "high"},
          {ActionId::ViewLLVMIR, "llvm"}})
      QTest::newRow(representation)
          << int(action) << QString::fromLatin1(representation);
  }

  void generationCreatesIndependentWindows() {
    QFETCH(int, command);
    QFETCH(QString, representation);
    Theme::instance().apply();
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "code-numbers.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(activateTestWindow(bench.window.get()));
    auto *assembly = bench.window->disassembly();
    auto *action = bench.action(ActionId(command));
    const auto generate = [&](QWidget *target) {
      // Cocoa can deactivate the test between gestures. Establish the
      // intended input surface instead of sending a key to a null focus.
      QVERIFY(activateTestWindow(target->window()));
      target->setFocus();
      QTRY_VERIFY(target->hasFocus());
      if (action->shortcut().isEmpty())
        action->trigger();
      else
        QTest::keySequence(target, action->shortcut());
    };
    assembly->navigate(Base + 0x140);
    QTRY_VERIFY(ListingViewTestAccess::settled(*assembly->listing()));
    assembly->focusContent();
    generate(assembly->listing());
    QTRY_COMPARE(bench.window->findChildren<CodeView *>().size(), 1);
    auto *first = bench.codeView(representation);
    QVERIFY(first);
    QTRY_VERIFY(first->text()->complete());
    const auto original = first->text()->allText();
    auto *firstDock = bench.dockFor(first);

    assembly->focusContent();
    // Generate while the jump is pending: the second window must use its
    // destination, not the first window's function.
    assembly->navigate(Base + 0x160);
    generate(assembly->listing());
    QTRY_COMPARE(bench.window->findChildren<CodeView *>().size(), 2);
    auto views = bench.window->findChildren<CodeView *>();
    auto *second = views[0] == first ? views[1] : views[0];
    QTRY_VERIFY(second->text()->complete());
    QCOMPARE(second->representation(), representation);
    QCOMPARE(second->text()->function(), std::optional<Address>(Base + 0x160));
    QCOMPARE(first->text()->function(), std::optional<Address>(Base + 0x140));
    QCOMPARE(first->text()->allText(), original);
    auto *secondDock = bench.dockFor(second);
    QVERIFY(firstDock->uniqueName() != secondDock->uniqueName());
    QVERIFY(firstDock->title() != secondDock->title());
    QCOMPARE(firstDock->parentWidget(), secondDock->parentWidget());

    // Generate inside a code window refreshes only that document. Tab then
    // reuses it for another function without replacing the first document.
    QVERIFY(activateTestWindow(second->window()));
    QTRY_VERIFY(second->text()->hasFocus());
    generate(second->text());
    QTRY_VERIFY(second->text()->complete());
    QCOMPARE(bench.window->findChildren<CodeView *>().size(), 2);
    QTest::keyClick(second->text(), Qt::Key_Tab);
    QTRY_VERIFY(assembly->isAncestorOf(QApplication::focusWidget()));
    assembly->navigate(Base + 0x180);
    QTRY_VERIFY(ListingViewTestAccess::settled(*assembly->listing()));
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
    QTRY_COMPARE(second->text()->function(),
                 std::optional<Address>(Base + 0x180));
    QTRY_VERIFY(second->text()->complete());
    QCOMPARE(bench.window->findChildren<CodeView *>().size(), 2);
    QCOMPARE(first->text()->allText(), original);

    // An explicit generation from assembly may open the same function twice.
    assembly->focusContent();
    generate(assembly->listing());
    QTRY_COMPARE(bench.window->findChildren<CodeView *>().size(), 3);
    secondDock->forceClose();
    assembly->focusContent();
    generate(assembly->listing());
    QTRY_VERIFY(secondDock->isOpen() && second->isVisible());
    QTRY_VERIFY(second->text()->complete());
    QCOMPARE(bench.window->findChildren<CodeView *>().size(), 3);

    const auto capture = qEnvironmentVariable("NEVERD_SHORTCUT_CAPTURES");
    if (!capture.isEmpty()) {
      QDir().mkpath(capture);
      auto &theme = Theme::instance();
      const auto mode = theme.mode();
      const auto restore = qScopeGuard([&] { theme.setMode(mode); });
      for (const bool dark : {false, true}) {
        theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
        theme.apply();
        QApplication::processEvents();
        QVERIFY(bench.window->grab().save(capture + "/windows-" +
                                          representation +
                                          (dark ? "-dark.png" : "-light.png")));
      }
    }
  }

  void generationFromFloatingSourceKeepsItsFunctionAndLanguage() {
    Theme::instance().apply();
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "pseudocode-cpp.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    QTRY_VERIFY(ListingViewTestAccess::settled(*assembly->listing()));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *source = bench.codeView("source");
    QVERIFY(source);
    QTRY_VERIFY(source->text()->complete());
    source->setRepresentation("c");
    QTRY_VERIFY(source->text()->complete());
    QCOMPARE(source->representation(), QStringLiteral("c"));
    bench.dockFor(assembly)->setFloating(true);
    QVERIFY(activateTestWindow(bench.window.get()));
    source->text()->setFocus();
    QTRY_VERIFY(source->text()->hasFocus());
    bench.action(ActionId::ViewPseudocode)->trigger();
    QCOMPARE(source->window(), bench.window.get());
    auto *dock = bench.dockFor(source);
    dock->setFloating(true);
    auto *floating = source->window();
    QVERIFY(activateTestWindow(floating));
    source->text()->setFocus();
    QTRY_VERIFY(source->text()->hasFocus());
    assembly->navigate(Base + 0x180);
    QTRY_VERIFY(ListingViewTestAccess::settled(*assembly->listing()));
    bench.action(ActionId::ViewPseudocode)->trigger();
    QTRY_VERIFY(source->text()->complete());
    QCOMPARE(source->representation(), QStringLiteral("c"));
    QCOMPARE(source->text()->function(), std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewMedIR)->trigger();
    CodeView *med = nullptr;
    for (auto *view : floating->findChildren<CodeView *>())
      if (view->representation() == QLatin1String("med"))
        med = view;
    QVERIFY(med);
    QTRY_VERIFY(med->text()->complete());
    QCOMPARE(med->text()->function(), std::optional<Address>(Base + 0x140));
    QCOMPARE(med->window(), floating);
    QCOMPARE(source->representation(), QStringLiteral("c"));
  }

  void assemblyAndCodeCursorsFollowEachOther() {
    // A move in the disassembly takes a code window showing the same
    // function to the instruction's row and leaves the focus there; a code
    // window showing another function stays. "Synchronize with disassembly"
    // in the code's context menu lets both browse apart.
    QTemporaryDir directory;
    Workbench bench;
    const auto restore = qScopeGuard(
        [] { QSettings().remove(QStringLiteral("code/synchronize")); });
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("code-numbers.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    const Address function = Base + 0x140;
    assembly->navigate(function);
    QTRY_COMPARE(assembly->currentFunction(), std::optional<Address>(function));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(settled(code) && code->lineCount() > 3);
    code->setPreludeFolded(false);
    code->setCursorLine(1);
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    assembly->focusContent();
    QTRY_VERIFY(assembly->isAncestorOf(QApplication::focusWidget()));
    assembly->navigate(function + 6, false);
    QTRY_COMPARE(code->cursorLine(), 3);
    QCOMPARE(code->currentAddress(), std::optional<Address>(function + 6));
    QVERIFY(assembly->isAncestorOf(QApplication::focusWidget()));
    assembly->navigate(function + 2, false);
    QTRY_COMPARE(code->cursorLine(), 2);
    // An instruction no row maps leaves the cursor where it is.
    assembly->navigate(function + 9, false);
    QTRY_COMPARE(assembly->currentAddress(),
                 std::optional<Address>(function + 9));
    QTest::qWait(100);
    QCOMPARE(code->cursorLine(), 2);
    // Another function is not decompiled on the way.
    assembly->navigate(Base + 0x180, false);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 0x180));
    QTest::qWait(200);
    QCOMPARE(code->function(), std::optional<Address>(function));
    QCOMPARE(code->cursorLine(), 2);

    // Apart, the code's rows move neither the disassembly nor the other way.
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    withCodeMenu(code, [](QMenu *menu) {
      auto *synchronize =
          menu->findChild<QAction *>(QStringLiteral("codeSynchronize"));
      QVERIFY(synchronize && synchronize->isChecked());
      synchronize->trigger();
    });
    QVERIFY(
        !QSettings().value(QStringLiteral("code/synchronize"), true).toBool());
    code->setCursorLine(3);
    QTest::qWait(200);
    QCOMPARE(assembly->currentFunction(), std::optional<Address>(Base + 0x180));
    assembly->navigate(function, false);
    QTRY_COMPARE(assembly->currentAddress(), std::optional<Address>(function));
    assembly->focusContent();
    QTRY_VERIFY2(
        assembly->isAncestorOf(QApplication::focusWidget()),
        qPrintable(
            QStringLiteral("visible=%1 active=%2 focus=%3")
                .arg(assembly->isVisible())
                .arg(QApplication::activeWindow() ? QApplication::activeWindow()
                                                        ->metaObject()
                                                        ->className()
                                                  : "none")
                .arg(
                    QApplication::focusWidget()
                        ? QApplication::focusWidget()->metaObject()->className()
                        : "none")));
    assembly->navigate(function + 2, false);
    QTRY_COMPARE(assembly->currentAddress(),
                 std::optional<Address>(function + 2));
    QTest::qWait(100);
    QCOMPARE(code->cursorLine(), 3);
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    withCodeMenu(code, [](QMenu *menu) {
      auto *synchronize =
          menu->findChild<QAction *>(QStringLiteral("codeSynchronize"));
      QVERIFY(synchronize && !synchronize->isChecked());
      synchronize->trigger();
    });
    code->setCursorLine(2);
    QTRY_COMPARE(assembly->currentAddress(),
                 std::optional<Address>(function + 2));
    code->setCursorLine(3);
    QTRY_COMPARE(assembly->currentAddress(),
                 std::optional<Address>(function + 6));
  }

  void pseudocodeNumbersTakeTheBaseTheUserPicks() {
    // Hex-Rays' bases for a pseudocode number: H toggles between
    // hexadecimal and decimal, the context menu offers each base with what
    // the number would read in it, # gives the number back to the
    // decompiler, a base that would change its type is refused, and each
    // change is a step of the history.
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("code-numbers.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    const Address function = Base + 0x140;
    bench.window->disassembly()->navigate(function);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(function));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(settled(code) && code->lineCount() > 3);
    code->setPreludeFolded(false);
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    // A comment's digits are no number.
    code->setCursorLine(1);
    QVERIFY(code->findText(QStringLiteral("8 */"), true));
    QVERIFY(!code->numberTarget());
    code->setCursorLine(1);
    QVERIFY(code->findText(QStringLiteral("24"), true));
    const auto target = code->numberTarget();
    QVERIFY(target.has_value());
    QCOMPARE(target->line, 2);
    QCOMPARE(target->index, 0);
    QCOMPARE(target->literal.Text, std::string("24"));
    QCOMPARE(target->chosen, neverd::LiteralRadix::Number);

    auto *listing = bench.window->disassembly()->listing();
    QTRY_VERIFY(ListingViewTestAccess::settled(*listing) &&
                !bench.session.busy());
    const auto requests = ListingViewTestAccess::requests(*listing);
    const auto generation = bench.session.generation();
    auto *functions = bench.functions();
    QVERIFY(functions);
    bool refreshedFunctions = false;
    QObject observer;
    connect(&bench.session, &Session::revisionChanged, &observer,
            [&] { refreshedFunctions |= functions->model().loading(); });
    QVERIFY(bench.action(ActionId::EditOperandDecimal)->isEnabled());
    QVERIFY(!bench.action(ActionId::EditOperandOffset)->isEnabled());
    bench.action(ActionId::EditOperandDecimal)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(
        settled(code) &&
            code->allText().contains(QStringLiteral("v0 + 0x18; /* 8 */")),
        OpenTimeoutMs);
    QStringList offered;
    withCodeMenu(code, [&](QMenu *menu) {
      auto *formats = menu->findChild<QMenu *>("codeNumberFormat");
      QVERIFY(formats && menu->actions().contains(formats->menuAction()));
      for (const QAction *action : formats->actions())
        if (action->objectName().startsWith(QStringLiteral("codeNumber_")))
          offered << action->text();
      auto *hex = menu->findChild<QAction *>(QStringLiteral("codeNumber_hex"));
      QVERIFY(hex && hex->isChecked());
      auto *octal =
          menu->findChild<QAction *>(QStringLiteral("codeNumber_octal"));
      QVERIFY(octal && octal->isEnabled());
      octal->trigger();
    });
    QCOMPARE(offered, (QStringList{QStringLiteral("&Number\t24"),
                                   QStringLiteral("&Hexadecimal\t0x18"),
                                   QStringLiteral("&Decimal\t24"),
                                   QStringLiteral("Octa&l\t030"),
                                   QStringLiteral("&Binary\t0b11000"),
                                   QStringLiteral("&Character\t'\\030'")}));
    QTRY_VERIFY_WITH_TIMEOUT(
        settled(code) &&
            code->allText().contains(QStringLiteral("v0 + 030; /* 8 */")),
        OpenTimeoutMs);
    bench.action(ActionId::EditOperandNumber)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(
        settled(code) &&
            code->allText().contains(QStringLiteral("v0 + 24; /* 8 */")),
        OpenTimeoutMs);
    QTRY_VERIFY(bench.session.canUndo());
    bench.session.undo();
    QTRY_VERIFY_WITH_TIMEOUT(
        settled(code) &&
            code->allText().contains(QStringLiteral("v0 + 030; /* 8 */")),
        OpenTimeoutMs);

    // An unsigned int has no character constant; in decimal it keeps its
    // type with a suffix.
    code->setCursorLine(2);
    QVERIFY(code->findText(QStringLiteral("0xFFFFFFFF"), true));
    bench.action(ActionId::EditOperandChar)->trigger();
    QTest::qWait(200);
    QVERIFY(code->allText().contains(QStringLiteral("v1 & 0xFFFFFFFF;")));
    bench.action(ActionId::EditOperandDecimal)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(
        settled(code) &&
            code->allText().contains(QStringLiteral("v1 & 4294967295U;")),
        OpenTimeoutMs);
    QVERIFY(code->allText().contains(QStringLiteral("v0 + 030; /* 8 */")));
    QTRY_VERIFY(!bench.session.busy());
    QCOMPARE(bench.session.generation(), generation);
    QCOMPARE(ListingViewTestAccess::requests(*listing), requests);
    QVERIFY(!refreshedFunctions);
  }

  void codeTextSelectsLikeAnEditor_data() {
    QTest::addColumn<bool>("popupTakesFocus");
    QTest::newRow("mouse") << false;
    QTest::newRow("popup-focus") << true;
  }

  void codeTextSelectsLikeAnEditor() {
    QFETCH(bool, popupTakesFocus);
    // Ctrl+A selects the whole function, a drag held below the text scrolls
    // and extends the selection past the first screen, and a right click
    // inside the selection keeps it for Copy, as in an editor.
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("code-numbers-paged.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    const Address function = Base + 0x140;
    bench.window->disassembly()->navigate(function);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(function));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    // Ctrl+A while pages still arrive selects the whole function once the
    // last one is in, its folded prelude included.
    bool pressed = false;
    QObject context;
    connect(code->verticalScrollBar(), &QScrollBar::rangeChanged, &context,
            [&] {
              if (pressed || !code->loading() || code->lineCount() == 0)
                return;
              pressed = true;
              QTest::keyClick(code, Qt::Key_A, Qt::ControlModifier);
            });
    QTRY_VERIFY_WITH_TIMEOUT(settled(code) && code->lineCount() > 600,
                             OpenTimeoutMs);
    QVERIFY(pressed);
    QCOMPARE(code->selectedText(), code->allText());
    code->setPreludeFolded(false);
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());

    QTest::keyClick(code, Qt::Key_A, Qt::ControlModifier);
    QCOMPARE(code->selectedText(), code->allText());
    bench.action(ActionId::EditCopy)->trigger();
    QCOMPARE(clipboardText(), code->allText());

    code->setCursorLine(0);
    QCOMPARE(code->verticalScrollBar()->value(), 0);
    const int height = int(
        std::ceil(QFontMetricsF(Theme::instance().codeFont()).lineSpacing()));
    QTest::mousePress(code->viewport(), Qt::LeftButton, {},
                      QPoint(60, 2 * height + height / 2));
    const QPoint below(60, code->viewport()->height() + 3 * height);
    QTest::mouseMove(code->viewport(), below);
    QTRY_VERIFY(code->verticalScrollBar()->value() > 100);
    QTest::mouseRelease(code->viewport(), Qt::LeftButton, {}, below);
    const int last = code->cursorLine();
    QVERIFY(last > 100);
    const QString selected = code->selectedText();
    QCOMPARE(int(selected.count(QLatin1Char('\n'))), last - 2);

    // A right click inside the selection keeps it, and the menu's Copy,
    // beside Select all, copies it.
    QApplication::clipboard()->clear();
    const QPoint inside(60, code->viewport()->height() / 2);
    QTest::mousePress(code->viewport(), Qt::RightButton, {}, inside);
    QTest::mouseRelease(code->viewport(), Qt::RightButton, {}, inside);
    QCOMPARE(code->selectedText(), selected);
    auto *copy = bench.action(ActionId::EditCopy);
    bool clicked = false;
    QTimer clicker;
    connect(&clicker, &QTimer::timeout, this, [&] {
      auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
      if (!menu)
        return;
      clicker.stop();
      clicked = menu->actions().contains(copy) &&
                menu->findChild<QAction *>(QStringLiteral("codeSelectAll"));
      if (clicked) {
        if (popupTakesFocus) {
          // Native popups can take the focus before their action fires.
          code->clearFocus();
          QVERIFY(!code->hasFocus());
          copy->trigger();
        } else {
          QTest::mouseClick(menu, Qt::LeftButton, {},
                            menu->actionGeometry(copy).center());
        }
      }
      if (menu->isVisible())
        menu->close();
    });
    clicker.start(5);
    QContextMenuEvent request(QContextMenuEvent::Mouse, inside,
                              code->viewport()->mapToGlobal(inside));
    QApplication::sendEvent(code->viewport(), &request);
    QVERIFY(clicked);
    QCOMPARE(clipboardText(), selected);
    QCOMPARE(code->selectedText(), selected);
  }

  void gotoLabelsGoToTheirBlock() {
    // A double-click on a goto's label takes the code to the label and the
    // disassembly to the block the label names, Back returning to the goto.
    // The label's row maps to that block, not to the statement around it
    // the engine's rows give it, so the cursor on it takes the disassembly
    // there too.
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("code-labels.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    const Address function = Base + 0x140;
    const Address block = function + 0xA;
    bench.window->disassembly()->navigate(function);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(function));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(settled(code) && code->lineCount() > 6);
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    const QString label =
        QStringLiteral("L_") + QString::number(block, 16).toUpper();
    code->setCursorLine(0);
    QVERIFY(code->findText(QStringLiteral("goto ") + label, true));
    const int gotoRow = code->cursorLine();
    QTRY_COMPARE(bench.window->disassembly()->currentAddress(),
                 std::optional<Address>(function + 2));

    // The double-click acts on the token the cursor is on.
    code->setCursorLine(gotoRow - 1);
    QVERIFY(code->findText(label, true));
    QCOMPARE(code->cursorLine(), gotoRow);
    QCOMPARE(code->currentToken(), label);
    QSignalSpy names(code, &CodeText::nameActivated);
    const QPointF point(code->viewport()->width() / 2.0, 1);
    QMouseEvent click(QEvent::MouseButtonDblClick, point,
                      code->viewport()->mapToGlobal(point), Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(code->viewport(), &click);
    QTRY_COMPARE(bench.window->disassembly()->currentAddress(),
                 std::optional<Address>(block));
    QCOMPARE(names.size(), 0);
    QVERIFY(code->cursorLine() > gotoRow);
    const int labelRow = code->cursorLine();
    QCOMPARE(code->currentToken(), label);
    QCOMPARE(code->currentAddress(), std::optional<Address>(block));
    QVERIFY(code->hasFocus());
    QCOMPARE(code->function(), std::optional<Address>(function));

    bench.action(ActionId::JumpBack)->trigger();
    QTRY_COMPARE(bench.window->disassembly()->currentAddress(),
                 std::optional<Address>(function + 2));
    QTRY_COMPARE(code->cursorLine(), gotoRow);
    bench.action(ActionId::JumpForward)->trigger();
    QTRY_COMPARE(bench.window->disassembly()->currentAddress(),
                 std::optional<Address>(block));
    QTRY_COMPARE(code->cursorLine(), labelRow);

    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    code->setCursorLine(gotoRow);
    QTRY_COMPARE(bench.window->disassembly()->currentAddress(),
                 std::optional<Address>(function + 2));
    code->setCursorLine(labelRow);
    QTRY_COMPARE(bench.window->disassembly()->currentAddress(),
                 std::optional<Address>(block));
    // A note on the label stays the line's, where the code shows it, not
    // the block instruction's comment.
    const auto note = code->commentTarget();
    QVERIFY(note);
    QVERIFY(!note->contains(QStringLiteral("mapped_address")));
  }

  void gotoLabelReferencesUseTheBlockAddress_data() {
    QTest::addColumn<QString>("representation");
    QTest::addColumn<bool>("definition");
    QTest::addColumn<bool>("operand");
    for (const auto *representation : {"source", "c"})
      for (const bool definition : {false, true})
        for (const bool operand : {false, true})
          QTest::newRow(qPrintable(QString::fromLatin1(representation) +
                                   (definition ? "-definition" : "-goto") +
                                   (operand ? "-operand" : "-to")))
              << QString::fromLatin1(representation) << definition << operand;
  }

  void gotoLabelReferencesUseTheBlockAddress() {
    QFETCH(QString, representation);
    QFETCH(bool, definition);
    QFETCH(bool, operand);
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("code-labels.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    const Address function = Base + 0x140, block = function + 0xA;
    bench.window->disassembly()->navigate(function);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(function));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    view->setRepresentation(representation);
    auto *code = view->text();
    QTRY_VERIFY(!code->loading() && code->lineCount() > 6);
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    const QString label =
        QStringLiteral("L_") + QString::number(block, 16).toUpper();
    QVERIFY(code->addressLabel(label).has_value());
    code->setCursorLine(0);
    QVERIFY(code->findText(label, true));
    if (definition)
      QVERIFY(code->findText(label, true));
    QCOMPARE(code->currentToken(), label);
    // Both the goto's instruction and the engine's label-row mapping differ
    // from the target block. A reference query must use the local definition,
    // exactly as double-click does, not resolve its spelling as an image name.
    bench.action(operand ? ActionId::JumpXrefOperand : ActionId::JumpXrefsTo)
        ->trigger();
    QTRY_VERIFY(visibleDialog(QStringLiteral("referencesDialog")));
    auto *dialog = visibleDialog(QStringLiteral("referencesDialog"));
    QVERIFY(dialog->windowTitle().endsWith(displayAddress(block, 16)));
    dialog->reject();
  }

  void frameRecordsGoToTheirFunctionAndMembersToTheirUses_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("dark") << true;
    QTest::newRow("light") << false;
  }

  void frameRecordsGoToTheirFunctionAndMembersToTheirUses() {
    QFETCH(bool, dark);
    auto &theme = Theme::instance();
    const auto previous = theme.mode();
    const auto restoreTheme = qScopeGuard([&] { theme.setMode(previous); });
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    theme.apply();
    // The record HighC declares for a function's stack names the function:
    // a double-click on it, or on its storage, takes the disassembly to where
    // the function begins, and on a member to the instruction that first
    // reads or writes it, while the code stays; Back returns.
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("code-frame.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    const Address function = Base + 0x140;
    bench.window->disassembly()->navigate(function);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(function));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(settled(code) && code->lineCount() == 8);
    QVERIFY(code->allText().contains(QStringLiteral("gap0[54]")));
    QVERIFY(activateTestWindow(bench.window.get()));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    const auto capture = [&](const QString &state) {
      const QString captures = qEnvironmentVariable("NEVERD_SHORTCUT_CAPTURES");
      if (captures.isEmpty())
        return true;
      QDir().mkpath(captures);
      return view->grab().save(captures + "/frame-" + state +
                               (dark ? "-dark.png" : "-light.png"));
    };
    QVERIFY(capture(QStringLiteral("folded")));
    QSignalSpy names(code, &CodeText::nameActivated);
    const auto doubleClick = [&] {
      const QPointF point(code->viewport()->width() / 2.0, 1);
      QMouseEvent click(QEvent::MouseButtonDblClick, point,
                        code->viewport()->mapToGlobal(point), Qt::LeftButton,
                        Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(code->viewport(), &click);
    };
    code->setCursorLine(0);
    QVERIFY(code->findText(QStringLiteral("return stack_storage"), true));
    QTRY_COMPARE(bench.window->disassembly()->currentAddress(),
                 std::optional<Address>(function + 0xC));

    const QString record =
        QStringLiteral("frame_") + QString::number(function, 16).toUpper();
    code->setCursorLine(0);
    QVERIFY(code->findText(record, true));
    QCOMPARE(code->currentToken(), record);
    const int recordRow = code->cursorLine();
    doubleClick();
    QTRY_COMPARE(bench.window->disassembly()->currentAddress(),
                 std::optional<Address>(function));
    QCOMPARE(code->cursorLine(), recordRow);
    QVERIFY(code->hasFocus());
    bench.action(ActionId::JumpBack)->trigger();
    QTRY_COMPARE(bench.window->disassembly()->currentAddress(),
                 std::optional<Address>(function + 0xC));

    // A member's declaration goes to the statement that first writes it.
    code->setCursorLine(0);
    QVERIFY(code->findText(QStringLiteral("var_m30"), true));
    QCOMPARE(code->lineCount(), 12);
    QVERIFY(capture(QStringLiteral("expanded")));
    QCOMPARE(code->currentToken(), QStringLiteral("var_m30"));
    QVERIFY(code->cursorLine() < recordRow + 5);
    doubleClick();
    QTRY_COMPARE(bench.window->disassembly()->currentAddress(),
                 std::optional<Address>(function + 6));

    // The storage is the frame's too.
    code->setCursorLine(0);
    QVERIFY(code->findText(QStringLiteral("stack_storage"), true));
    QCOMPARE(code->currentToken(), QStringLiteral("stack_storage"));
    doubleClick();
    QTRY_COMPARE(bench.window->disassembly()->currentAddress(),
                 std::optional<Address>(function));
    QCOMPARE(names.size(), 0);
    QCOMPARE(code->function(), std::optional<Address>(function));
    // A refresh preserves an expanded layout as well as a collapsed one.
    code->load(function, QStringLiteral("source"));
    QTRY_VERIFY(settled(code) && code->lineCount() == 12);
    code->setCursorLine(0);
    QVERIFY(code->findText(record, true));
    QVERIFY(code->setCurrentBlockFolded(true));
    QCOMPARE(code->lineCount(), 8);
    code->load(function, QStringLiteral("source"));
    QTRY_VERIFY(settled(code) && code->lineCount() == 8);
    code->setCursorLine(0);
    QVERIFY(code->findText(QStringLiteral("gap0"), true));
    QCOMPARE(code->lineCount(), 12);
  }

  void codeEditKeepsThePlaceInALongFunction() {
    // An edit loads the function's pages again. The first page used to
    // clamp the cursor and the view, which then stayed near its end: the
    // cursor on a number of the third page jumped away from it.
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("code-numbers-paged.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    const Address function = Base + 0x140;
    bench.window->disassembly()->navigate(function);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(function));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY_WITH_TIMEOUT(settled(code) && code->lineCount() > 600,
                             OpenTimeoutMs);
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    code->setCursorLine(0);
    QVERIFY(code->findText(QStringLiteral("24"), true));
    const int line = code->cursorLine();
    const int top = code->verticalScrollBar()->value();
    QVERIFY(line > 512);
    QVERIFY(top > 256);
    bench.action(ActionId::EditOperandDecimal)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(
        settled(code) &&
            code->allText().contains(QStringLiteral("return v0 + 0x18;")),
        OpenTimeoutMs);
    QCOMPARE(code->cursorLine(), line);
    QCOMPARE(code->verticalScrollBar()->value(), top);
    const auto target = code->numberTarget();
    QVERIFY(target.has_value());
    QCOMPARE(target->shown, neverd::LiteralRadix::Hex);
  }

  void graphJumpDuringFunctionLoadKeepsLatestAddress() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("code-edits-mapped.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    const Address first = Base + 0x140;
    const Address second = Base + 0x180;
    const Address target = first + 2;
    assembly->navigate(first);
    QTRY_COMPARE(assembly->currentFunction(), std::optional<Address>(first));
    assembly->setGraphMode(true);
    QTRY_VERIFY(assembly->graphMode() && assembly->graph()->loaded());

    // Enter the interval after the next function was requested, before its
    // asynchronous layout arrives. A new jump must not use the old nodes as
    // though they belonged to the function being loaded.
    assembly->graph()->showFunction(second, second);
    assembly->navigate(target);
    QTRY_COMPARE(assembly->currentFunction(), std::optional<Address>(first));
    QTRY_COMPARE(assembly->currentAddress(), std::optional<Address>(target));
    QTest::qWait(100);
    QCOMPARE(assembly->currentFunction(), std::optional<Address>(first));
    QCOMPARE(assembly->currentAddress(), std::optional<Address>(target));
  }

  void graphRefreshKeepsLatestRequestedAddress_data() {
    QTest::addColumn<QString>("refresh");
    QTest::newRow("navigate-during-refresh") << QStringLiteral("navigate");
    QTest::newRow("keyboard-during-refresh") << QStringLiteral("keyboard");
    QTest::newRow("mouse-during-refresh") << QStringLiteral("mouse");
    QTest::newRow("generation-during-load") << QStringLiteral("generation");
    QTest::newRow("revision-during-load") << QStringLiteral("revision");
  }

  void graphJumpDuringFunctionResolutionKeepsLatestAddress() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("code-edits-mapped.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    const Address first = Base + 0x140;
    const Address second = Base + 0x180;
    const Address target = first + 2;
    assembly->navigate(first);
    QTRY_COMPARE(assembly->currentFunction(), std::optional<Address>(first));
    assembly->setGraphMode(true);
    QTRY_VERIFY(assembly->graphMode() && assembly->graph()->loaded());

    // Another function first resolves through the listing. A new jump within
    // the visible graph supersedes that still-pending resolution as well.
    assembly->navigate(second);
    QVERIFY(assembly->listing()->jumpPending());
    assembly->navigate(target);
    QCOMPARE(assembly->currentAddress(), std::optional<Address>(target));
    QTRY_VERIFY(!assembly->listing()->jumpPending());
    QTRY_VERIFY(assembly->graph()->loaded());
    QCOMPARE(assembly->currentFunction(), std::optional<Address>(first));
    QCOMPARE(assembly->currentAddress(), std::optional<Address>(target));
    QCOMPARE(assembly->listing()->currentAddress(),
             std::optional<Address>(target));
  }

  void graphRefreshKeepsLatestRequestedAddress() {
    QFETCH(QString, refresh);
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("code-edits-mapped.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    const Address first = Base + 0x140;
    const Address second = Base + 0x180;
    assembly->navigate(first);
    QTRY_COMPARE(assembly->currentFunction(), std::optional<Address>(first));
    assembly->setGraphMode(true);
    QTRY_VERIFY(assembly->graphMode() && assembly->graph()->loaded());
    auto *graph = assembly->graph();
    QSignalSpy status(graph, &GraphView::statusChanged);
    Address target;
    if (refresh != QLatin1String("generation") &&
        refresh != QLatin1String("revision")) {
      target = first + 2;
      // A refresh retains its current nodes, so navigation can succeed before
      // the replacement layout arrives. That layout must retain the new row.
      graph->showFunction(first, first);
      if (refresh == QLatin1String("navigate")) {
        assembly->navigate(target);
      } else if (refresh == QLatin1String("keyboard")) {
        QTest::keyClick(graph, Qt::Key_Down);
        QTest::keyClick(graph, Qt::Key_Down);
      } else {
        QVERIFY(graph->nodes().size() > 2);
        graph->centerOn(graph->nodes().at(2).box.center());
        QTest::mouseClick(graph, Qt::LeftButton, {},
                          QPoint(graph->width() / 2, graph->height() / 2));
      }
      QCOMPARE(assembly->currentAddress(), std::optional<Address>(target));
    } else {
      target = second + 2;
      graph->showFunction(second, target);
      QVERIFY(!graph->currentAddress());
      // Background discovery or edits can refresh a function whose graph has
      // not arrived. Preserve the requested instruction across that refresh.
      if (refresh == QLatin1String("generation"))
        emit bench.session.generationChanged();
      else
        emit bench.session.revisionChanged();
    }
    QTRY_VERIFY(!status.isEmpty() &&
                status.back().front().toString().isEmpty());
    QVERIFY(graph->loaded());
    QCOMPARE(assembly->currentAddress(), std::optional<Address>(target));
  }

  void tabFromAssemblyWaitsForPagesAndUnfoldsTarget() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("tab-sync-paged.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    const Address function = Base + 0x140, other = Base + 0x180;
    QVERIFY(activateTestWindow(bench.window.get()));
    assembly->navigate(function + 9);
    assembly->focusContent();
    // Tab during a listing jump also waits for the correct function to land.
    bench.action(ActionId::JumpPseudocode)->trigger();
    CodeView *view = nullptr;
    QTRY_VERIFY((view = bench.codeView(QStringLiteral("source"))));
    auto *code = view->text();
    QTRY_VERIFY(settled(code));
    QCOMPARE(code->function(), std::optional<Address>(function));
    QCOMPARE(code->currentAddress(), std::optional<Address>(function + 9));
    QCOMPARE(code->commentTarget()->value("line").toInt(), 550);
    QVERIFY(code->preludeFolded());
    QVERIFY(code->verticalScrollBar()->value() > 256);
    QTRY_VERIFY(code->hasFocus());

    // Reuse the complete function without a decompile and expand just the
    // target operation; the declaration prelude stays folded.
    code->setFolded(true);
    QVERIFY(code->libraryFolded());
    code->setCursorLine(0);
    assembly->focusContent();
    QTRY_VERIFY(assembly->listing()->hasFocus());
    QTest::keyClick(assembly->listing(), Qt::Key_Tab);
    QTRY_VERIFY(code->hasFocus());
    QVERIFY(!code->libraryFolded());
    QVERIFY(code->preludeFolded());
    QCOMPARE(code->commentTarget()->value("line").toInt(), 550);
    QCOMPARE(code->currentAddress(), std::optional<Address>(function + 9));
    // This row's primary mapping is +8: the selected secondary instruction
    // still survives the reverse Tab.
    QTest::keyClick(code, Qt::Key_Tab);
    QTRY_COMPARE(assembly->currentAddress(),
                 std::optional<Address>(function + 9));

    const auto oldScroll = code->verticalScrollBar()->value();
    assembly->navigate(other + 9);
    QTRY_COMPARE(assembly->currentFunction(), std::optional<Address>(other));
    QTest::qWait(300);
    QCOMPARE(code->function(), std::optional<Address>(function));
    QCOMPARE(code->verticalScrollBar()->value(), oldScroll);
    assembly->focusContent();
    QTRY_VERIFY(assembly->listing()->hasFocus());
    QTest::keyClick(assembly->listing(), Qt::Key_Tab);
    QTRY_VERIFY(settled(code) && code->function() == other);
    QCOMPARE(code->currentAddress(), std::optional<Address>(other + 9));
    QCOMPARE(code->commentTarget()->value("line").toInt(), 550);
    QTRY_VERIFY(code->hasFocus());

    // Missing mappings are reported without guessing a nearby source row.
    assembly->navigate(other + 5);
    QTRY_COMPARE(assembly->currentAddress(), std::optional<Address>(other + 5));
    assembly->focusContent();
    QSignalSpy selected(code, &CodeText::addressSelected);
    QTRY_VERIFY(assembly->listing()->hasFocus());
    QTest::keyClick(assembly->listing(), Qt::Key_Tab);
    QTRY_COMPARE(selected.size(), 1);
    QCOMPARE(selected.first().at(1).toBool(), false);
    QCOMPARE(code->currentAddress(), std::optional<Address>(other + 9));

    // Two code panes can display the same representation. Reverse Tab must
    // return to the actual pane used, rather than the default source dock.
    const auto originalVersion = code->documentVersion();
    bench.action(ActionId::ViewLowIR)->trigger();
    auto *second = bench.codeView(QStringLiteral("low"));
    QVERIFY(second && second != view);
    QTRY_VERIFY(!view->isVisible());
    QCOMPARE(code->documentVersion(), originalVersion);
    QCOMPARE(code->currentAddress(), std::optional<Address>(other + 9));
    second->setRepresentation(QStringLiteral("source"));
    QTRY_VERIFY(!second->text()->loading());
    second->text()->setFocus();
    QTRY_VERIFY(second->text()->hasFocus());
    assembly->navigate(function + 9);
    QTRY_COMPARE(assembly->currentAddress(),
                 std::optional<Address>(function + 9));
    assembly->focusContent();
    QTRY_VERIFY(assembly->listing()->hasFocus());
    QTest::keyClick(assembly->listing(), Qt::Key_Tab);
    QTRY_VERIFY(second->text()->hasFocus() && !second->text()->loading());
    QCOMPARE(second->text()->function(), std::optional<Address>(function));
    QCOMPARE(second->text()->currentAddress(),
             std::optional<Address>(function + 9));
    QCOMPARE(code->function(), std::optional<Address>(other));
    QCOMPARE(code->currentAddress(), std::optional<Address>(other + 9));
    // Returning to the retained tab keeps the secondary instruction mapping,
    // including a reverse Tab to assembly, without reloading the document.
    auto *originalDock = bench.dockFor(view);
    QVERIFY(originalDock);
    originalDock->setAsCurrentTab();
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    QCOMPARE(code->documentVersion(), originalVersion);
    QCOMPARE(code->currentAddress(), std::optional<Address>(other + 9));
    QTest::keyClick(code, Qt::Key_Tab);
    QTRY_COMPARE(assembly->currentAddress(), std::optional<Address>(other + 9));
  }

  void pseudocodeNamesAndCommentsEditTheirSource_data() {
    QTest::addColumn<QString>("representation");
    QTest::addColumn<bool>("native");
    QTest::addColumn<bool>("mapped");
    for (const auto &representation :
         {QStringLiteral("source"), QStringLiteral("c"),
          QStringLiteral("llvmc")})
      QTest::newRow(qPrintable(representation))
          << representation << false << false;
    QTest::newRow("mapped-source") << QStringLiteral("source") << false << true;
    if (!qEnvironmentVariable("NEVERD_CODE_NAV_WORKER").isEmpty() &&
        !qEnvironmentVariable("NEVERD_CODE_NAV_FILE").isEmpty()) {
      QTest::newRow("native-source")
          << QStringLiteral("source") << true << false;
      QTest::newRow("native-llvmc") << QStringLiteral("llvmc") << true << false;
    }
  }

  void savedSourceNoteRetainsItsOwnerOnAMappedRow() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("code-edits-mapped.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    const auto function = Base + 0x140;
    bench.window->disassembly()->navigate(function);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(function));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(settled(code));
    // Simulate a note saved while an older engine could not map this line.
    bench.session.editCode({{"address", hexAddress(function)},
                            {"representation", "source"},
                            {"kind", "comment"},
                            {"line", 2},
                            {"anchor", "  int32_t v1 = v0 + function_22();"},
                            {"text", "old source note"}},
                           bench.session.epoch());
    QTRY_VERIFY_WITH_TIMEOUT(settled(code) &&
                                 code->allText().contains("old source note"),
                             OpenTimeoutMs);
    code->setPreludeFolded(false);
    code->setCursorLine(2);
    QCOMPARE(code->currentAddress(), std::optional<Address>(function + 2));
    const auto target = code->commentTarget();
    QVERIFY(target.has_value());
    QVERIFY(!target->contains("mapped_address"));
    QCOMPARE(target->value("text").toString(),
             QStringLiteral("old source note"));
    auto edit = *target;
    edit["address"] = hexAddress(function);
    edit["representation"] = "source";
    edit["kind"] = "comment";
    edit["text"] = "updated source note";
    bench.session.editCode(edit, bench.session.epoch());
    QTRY_VERIFY_WITH_TIMEOUT(code->allText().contains("updated source note"),
                             OpenTimeoutMs);
    QVERIFY(!code->allText().contains("old source note"));
  }

  void pseudocodeNamesAndCommentsEditTheirSource() {
    QFETCH(QString, representation);
    QFETCH(bool, native);
    QFETCH(bool, mapped);
    QTemporaryDir directory;
    const auto input = qEnvironmentVariable("NEVERD_CODE_NAV_FILE");
    const auto path =
        native ? directory.filePath("acceptance.exe")
               : writeFixture(directory,
                              mapped ? QStringLiteral("code-edits-mapped.bin")
                              : representation == QLatin1String("c")
                                  ? QStringLiteral("code-edits-cpp.bin")
                                  : QStringLiteral("code-edits.bin"));
    if (native) {
      QVERIFY(QFile::copy(input, path));
      const auto pdb = QFileInfo(input).absolutePath() + "/" +
                       QFileInfo(input).completeBaseName() + ".pdb";
      if (QFileInfo::exists(pdb))
        QVERIFY(QFile::copy(pdb, directory.filePath("acceptance.pdb")));
    }
    Workbench bench(native ? qEnvironmentVariable("NEVERD_CODE_NAV_WORKER")
                           : QString::fromLocal8Bit(TEST_WORKER));
    QStringList diagnostics;
    connect(&bench.session, &Session::message, this,
            [&](const QString &text, int) { diagnostics.append(text); });
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    auto *functions = bench.functions();
    QVERIFY(functions);
    QTRY_VERIFY_WITH_TIMEOUT(functions->model().total() >= 2,
                             NativeOpenTimeoutMs);
    const auto function =
        native ? *functions->model().addressAt(0) : Base + 0x140;
    const auto elsewhere =
        native ? *functions->model().addressAt(1) : Base + 0x180;
    assembly->navigate(function);
    QTRY_COMPARE(assembly->currentFunction(), std::optional<Address>(function));
    bench
        .action(representation == QLatin1String("llvmc")
                    ? ActionId::ViewLLVMC
                    : ActionId::ViewPseudocode)
        ->trigger();
    auto *view = bench.codeView(representation == QLatin1String("llvmc")
                                    ? QStringLiteral("llvmc")
                                    : QStringLiteral("source"));
    QVERIFY(view);
    if (representation == QLatin1String("c")) {
      view->setRepresentation(representation);
      QCOMPARE(view->representation(), representation);
    }
    auto *code = view->text();
    QTRY_VERIFY_WITH_TIMEOUT(
        settled(code) &&
            code->allText().contains(native ? "value" : "int32_t v1"),
        NativeOpenTimeoutMs);
    for (auto *button : view->findChildren<QToolButton *>())
      if (button->toolTip().startsWith(QStringLiteral("Keep this function")))
        button->setChecked(true);
    QVERIFY(view->locked());
    assembly->navigate(elsewhere);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(elsewhere));

    int commentLine = -1;
    auto edit = [&](const QString &name, const QString &value,
                    bool comment = false) {
      bench.window->activateWindow();
      if (!QTest::qWaitForWindowActive(bench.window.get()))
        return false;
      code->setFocus();
      if (!QTest::qWaitFor([&] { return code->hasFocus(); }, OpenTimeoutMs))
        return false;
      code->setCursorLine(0);
      if (!code->findText(name, true))
        return false;
      if (comment) {
        const auto target = code->commentTarget();
        if (!target || !target->value("anchor").toString().contains(name))
          return false;
        commentLine = target->value("line").toInt(-1);
      }
      QTimer filler;
      bool accepted = false;
      connect(&filler, &QTimer::timeout, &filler, [&] {
        if (auto *dialog = qobject_cast<QInputDialog *>(
                QApplication::activeModalWidget())) {
          dialog->setTextValue(value);
          accepted = true;
          dialog->accept();
        }
      });
      filler.start(10);
      if (comment)
        QTest::keyClick(code->window()->windowHandle(), Qt::Key_Slash);
      else
        QTest::keyClick(code, Qt::Key_N);
      return QTest::qWaitFor([&] { return accepted; }, OpenTimeoutMs);
    };
    QVERIFY(edit(native ? QStringLiteral("value") : QStringLiteral("v0"),
                 QStringLiteral("input_value")));
    QTRY_VERIFY2_WITH_TIMEOUT(
        code->allText().contains(native ? "input_value" : "v1 = input_value +"),
        qPrintable(code->status() + '\n' + diagnostics.join('\n') + '\n' +
                   code->allText()),
        NativeOpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(settled(code), OpenTimeoutMs);
    if (!native)
      QVERIFY(code->allText().contains("\"v0 v1 function_22\""));
    QCOMPARE(assembly->currentFunction(), std::optional<Address>(elsewhere));

    QVERIFY(
        edit(native ? QStringLiteral("sample") : QStringLiteral("function_22"),
             QStringLiteral("renamed_callee")));
    QTRY_VERIFY_WITH_TIMEOUT(code->allText().contains("renamed_callee("),
                             NativeOpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(settled(code), OpenTimeoutMs);
    if (!native)
      QVERIFY(code->allText().contains("\"v0 v1 function_22\""));
    QVERIFY(edit(native ? QStringLiteral("return (") : QStringLiteral("v1 ="),
                 QString::fromUtf8("本行注释\nsecond */ line"), true));
    QTRY_VERIFY_WITH_TIMEOUT(
        code->allText().contains(QString::fromUtf8("本行注释")), OpenTimeoutMs);
    QVERIFY(code->allText().contains("second * / line"));
    QVERIFY(commentLine >= 0);
    QVERIFY(code->allText()
                .split('\n')
                .at(commentLine)
                .contains(QString::fromUtf8("本行注释")));
    QVERIFY(code->isVisible());
    QVERIFY(view->locked());
    if (mapped) {
      bool checked = false;
      bench.session.read("resolve", {{"query", hexAddress(function + 2)}}, code,
                         [&](const QJsonObject &p) {
                           checked = p.value("comment").toString().contains(
                               QString::fromUtf8("本行注释"));
                         });
      QTRY_VERIFY_WITH_TIMEOUT(checked, OpenTimeoutMs);
    }
    bench.action(ActionId::EditUndo)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(
        !code->allText().contains(QString::fromUtf8("本行注释")),
        OpenTimeoutMs);
    bench.action(ActionId::EditRedo)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(
        code->allText().contains(QString::fromUtf8("本行注释")), OpenTimeoutMs);
    // Save keeps the project beside the binary; packing writes a database.
    bench.session.save();
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.dirty(), OpenTimeoutMs);
    QVERIFY(!QFileInfo::exists(path + ".nddb"));
    // The file appears as the database starts to be written; the session
    // counts the write until it is done, and a restart before then asks to
    // save first.
    QSignalSpy packed(&bench.session, &Session::databaseSaved);
    bench.session.packDatabase(path + ".nddb");
    QTRY_COMPARE_WITH_TIMEOUT(packed.size(), 1, OpenTimeoutMs);
    QVERIFY(packed.first().first().toBool());
    QVERIFY(QFileInfo::exists(path + ".nddb"));
    QString databaseError;
    const auto stored = ProjectDatabase::read(path + ".nddb", &databaseError);
    QVERIFY2(stored.has_value(), qPrintable(databaseError));
    QVERIFY(stored->sidecars.contains(QStringLiteral(".neverd-code.json")));
    QVERIFY(stored->sidecars.value(QStringLiteral(".neverd-code.json"))
                .contains("input_value"));
    QTemporaryDir restored;
    const auto unpacked = ProjectDatabase::unpack(
        path + ".nddb", restored.path(), &databaseError);
    QVERIFY2(!unpacked.isEmpty(), qPrintable(databaseError));
    QCOMPARE(readAll(unpacked + ".neverd/code.json"),
             readAll(path + ".neverd/code.json"));
    bench.session.restart();
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.loaded(), OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    assembly->navigate(function);
    QTRY_COMPARE(assembly->currentFunction(), std::optional<Address>(function));
    view->showFunction(function);
    bench
        .action(representation == QLatin1String("llvmc")
                    ? ActionId::ViewLLVMC
                    : ActionId::ViewPseudocode)
        ->trigger();
    view->setRepresentation(representation);
    QTRY_VERIFY_WITH_TIMEOUT(
        code->allText().contains("input_value") &&
            code->allText().contains("renamed_callee(") &&
            code->allText().contains(QString::fromUtf8("本行注释")),
        NativeOpenTimeoutMs);
    if (native) {
      const auto capture = qEnvironmentVariable("NEVERD_CODE_NAV_CAPTURE_DIR");
      if (!capture.isEmpty()) {
        QFile source(capture + "/edits-" + representation + ".txt");
        QVERIFY(source.open(QIODevice::WriteOnly));
        QVERIFY(source.write(code->allText().toUtf8()) > 0);
        QVERIFY(bench.window->grab().save(capture + "/edits-" + representation +
                                          ".png"));
      }
    }
  }
  void localNameLatencyOnOptionalNativeInput() {
    const auto worker = qEnvironmentVariable("NEVERD_RENAME_BENCH_WORKER");
    const auto input = qEnvironmentVariable("NEVERD_RENAME_BENCH_INPUT");
    if (worker.isEmpty() || input.isEmpty())
      QSKIP("Set NEVERD_RENAME_BENCH_WORKER and NEVERD_RENAME_BENCH_INPUT");
    QTemporaryDir directory;
    const auto path = directory.filePath(QFileInfo(input).fileName());
    QVERIFY(QFile::copy(input, path));
    const auto pdb = qEnvironmentVariable("NEVERD_RENAME_BENCH_PDB");
    if (!pdb.isEmpty())
      QVERIFY(QFile::copy(pdb, directory.filePath(QFileInfo(pdb).fileName())));
    Session session(worker);
    LoadOptions options;
    options.analysis = false;
    session.open(path, options);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    std::optional<Address> function;
    session.read(
        "resolve",
        {{"query", qEnvironmentVariable("NEVERD_RENAME_BENCH_TARGET")}}, this,
        [&](const QJsonObject &reply) {
          function = addressValue(reply.value("address"));
        });
    QTRY_VERIFY_WITH_TIMEOUT(function.has_value(), OpenTimeoutMs);
    CodeText code(session);
    code.resize(900, 700);
    code.show();
    code.load(*function, "source", QJsonObject{});
    QTRY_VERIFY_WITH_TIMEOUT(!code.loading() && !code.allText().isEmpty(),
                             OpenTimeoutMs);
    code.setPreludeFolded(false);
    code.setCursorLine(0);
    QVERIFY(
        code.findText(qEnvironmentVariable("NEVERD_RENAME_BENCH_LOCAL"), true));
    const auto target = code.renameTarget();
    QVERIFY(target && target->value("kind") == "local");
    const auto uses = code.localReferences(*target);
    const auto gsRead =
        std::find_if(uses.cbegin(), uses.cend(), [](const auto &use) {
          return use.text.contains("__readgsqword") &&
                 use.text.contains("0x188");
        });
    QVERIFY(gsRead != uses.cend());
    code.setPreludeFolded(true);
    QVERIFY(code.selectLocalReference(*target, *gsRead));
    QCOMPARE(code.selectedText(), target->value("name").toString());
    const int cursor = code.cursorLine();
    const int top = code.verticalScrollBar()->value();
    auto edit = *target;
    edit["address"] = hexAddress(*function);
    edit["representation"] = "source";
    edit["kind"] = "name";
    edit["name"] = target->value("original");
    QElapsedTimer timer;
    timer.start();
    session.prepareCodeName(edit, session.epoch());
    QTRY_VERIFY_WITH_TIMEOUT(!session.queries().hasPending(), OpenTimeoutMs);
    qInfo() << "rename preparation during dialog ms:" << timer.elapsed();
    for (const auto &name : {QStringLiteral("qa_thread_current"),
                             QStringLiteral("qa_thread_value")}) {
      timer.restart();
      edit["name"] = name;
      session.editCode(edit, session.epoch());
      QTRY_VERIFY_WITH_TIMEOUT(!code.loading() && code.allText().contains(name),
                               OpenTimeoutMs);
      qInfo() << "rename to complete pseudocode refresh ms:" << timer.elapsed();
      QCOMPARE(code.cursorLine(), cursor);
      QCOMPARE(code.verticalScrollBar()->value(), top);
      QCOMPARE(code.selectedText(), name);
      QVERIFY(code.preludeFolded());
    }
  }

  void localNameRefreshKeepsEveryLineWhenTheBatchExceedsBytes() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    LoadOptions options;
    options.analysis = false;
    session.open(
        writeFixture(directory,
                     QStringLiteral("source-cache-refresh-budget.bin")),
        options);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    CodeText code(session);
    code.resize(800, 600);
    code.show();
    code.load(Base, "source");
    QTRY_VERIFY_WITH_TIMEOUT(!code.loading() && code.lineCount() == 600,
                             OpenTimeoutMs);
    const auto before = code.allText();
    const int beforeLines = code.lineCount();
    QStringList partialDocuments;
    QTimer observe;
    connect(&observe, &QTimer::timeout, this, [&] {
      if (code.loading() &&
          (code.allText() != before || code.lineCount() != beforeLines))
        partialDocuments.append(QString::number(code.lineCount()));
    });
    observe.start(1);
    code.setCursorLine(0);
    QVERIFY(code.findText("value", true));
    const auto target = code.renameTarget();
    QVERIFY(target && target->value("kind") == "local");
    const auto references = code.localReferences(*target);
    QVERIFY(!references.isEmpty());
    QVERIFY(code.selectLocalReference(*target, references.back()));
    QCOMPARE(code.selectedText(), QStringLiteral("value"));
    const int cursor = code.cursorLine();
    code.verticalScrollBar()->setValue(200);
    code.horizontalScrollBar()->setValue(70);
    const int top = code.verticalScrollBar()->value();
    const int across = code.horizontalScrollBar()->value();
    QSignalSpy rowsMoved(code.verticalScrollBar(), &QScrollBar::valueChanged);
    QSignalSpy columnsMoved(code.horizontalScrollBar(),
                            &QScrollBar::valueChanged);
    auto edit = *target;
    edit["address"] = hexAddress(Base);
    edit["representation"] = "source";
    edit["kind"] = "name";
    edit["name"] = "renamed_local";
    session.editCode(edit, session.epoch());
    QTRY_VERIFY_WITH_TIMEOUT(!code.loading() &&
                                 code.allText().contains("renamed_local"),
                             OpenTimeoutMs);
    auto expected = before;
    expected.replace("int value =", "int renamed_local =");
    expected.replace("return value;", "return renamed_local;");
    QCOMPARE(code.allText(), expected);
    QCOMPARE(code.lineCount(), 600);
    QVERIFY2(partialDocuments.isEmpty(),
             qPrintable(partialDocuments.join(',')));
    QCOMPARE(code.cursorLine(), cursor);
    QCOMPARE(code.verticalScrollBar()->value(), top);
    QCOMPARE(code.horizontalScrollBar()->value(), across);
    QCOMPARE(rowsMoved.count(), 0);
    QCOMPARE(columnsMoved.count(), 0);
    QCOMPARE(code.currentToken(), QStringLiteral("renamed_local"));
    QCOMPARE(code.selectedText(), QStringLiteral("renamed_local"));
  }

  void retiringANameRefreshCannotPublishItsBufferedPages_data() {
    QTest::addColumn<QString>("retirement");
    for (const auto *kind : {"cancel", "function", "close"})
      QTest::newRow(kind) << QString::fromLatin1(kind);
  }

  void retiringANameRefreshCannotPublishItsBufferedPages() {
    QFETCH(QString, retirement);
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    LoadOptions options;
    options.analysis = false;
    session.open(writeFixture(directory, "source-cache-refresh-budget.bin"),
                 options);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    CodeText code(session);
    code.resize(800, 600);
    code.show();
    code.load(Base, "source");
    QTRY_VERIFY_WITH_TIMEOUT(code.complete(), OpenTimeoutMs);
    const auto before = code.allText();
    QVERIFY(code.findText("value", true));
    const auto target = code.renameTarget();
    QVERIFY(target);
    auto edit = *target;
    edit["address"] = hexAddress(Base);
    edit["representation"] = "source";
    edit["kind"] = "name";
    edit["name"] = "retired_name";
    bool retired = false;
    connect(&session, &Session::transitionRequested, &session,
            [&] { session.resolveTransition(QStringLiteral("discard")); });
    connect(&session, &Session::revisionChanged, &code, [&] {
      if (!session.queries().localNamesOnly())
        return;
      QTimer::singleShot(0, &code, [&] {
        if (retirement == "cancel")
          code.cancel();
        else if (retirement == "function")
          code.load(Base + 16, "source");
        else
          session.closeFile();
        retired = true;
      });
    });
    session.editCode(edit, session.epoch());
    QTRY_VERIFY_WITH_TIMEOUT(retired, OpenTimeoutMs);
    if (retirement == "function") {
      QTRY_VERIFY_WITH_TIMEOUT(code.complete(), OpenTimeoutMs);
      QCOMPARE(code.function(), std::optional<Address>(Base + 16));
      QVERIFY(code.allText().startsWith("int function_1("));
    } else if (retirement == "cancel") {
      QCOMPARE(code.allText(), before);
      QVERIFY(!code.complete());
      QVERIFY(!code.renameTarget());
    } else {
      QTRY_VERIFY_WITH_TIMEOUT(!code.function(), OpenTimeoutMs);
      QVERIFY(code.allText().isEmpty());
    }
    QTest::qWait(100);
    QVERIFY(!code.allText().contains("retired_name"));
  }

  void localNameEditsReuseTheIdleAnalysisReplica() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("source-cache.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.analysisComplete(), OpenTimeoutMs);
    QObject reader;
    QJsonObject first;
    const QJsonObject payload{{"address", hexAddress(Base)},
                              {"representation", "source"}};
    bench.session.read("decompile", payload, &reader,
                       [&](const QJsonObject &page) { first = page; });
    QTRY_VERIFY_WITH_TIMEOUT(!first.isEmpty(), OpenTimeoutMs);
    QVERIFY(!first.value("fixture_instance").toString().isEmpty());
    QJsonObject target;
    for (const auto &value : first.value("code_names").toArray()) {
      const auto item = value.toObject();
      if (item.value("kind") == "local" && item.value("original") == "value") {
        target = item;
        break;
      }
    }
    QVERIFY(!target.isEmpty());
    QJsonObject edit{{"address", hexAddress(Base)},
                     {"representation", "source"},
                     {"kind", "name"},
                     {"original", target.value("original")},
                     {"identity", target.value("identity")},
                     {"name", "value"}};
    bench.session.prepareCodeName(edit, bench.session.epoch());
    // Preparation can run under the rename dialog; it commits no history.
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    QVERIFY(!bench.session.canUndo());
    auto *functions = bench.functions();
    QTRY_VERIFY_WITH_TIMEOUT(!functions->model().loading(), OpenTimeoutMs);
    functions->table()->setCurrentIndex(functions->model().index(20, 0));
    const auto selectedFunction = functions->currentAddress();
    auto *listing = bench.window->disassembly()->listing();
    GraphView graph(bench.session);
    graph.showFunction(Base);
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.loaded() && graph.currentAddress() == Base &&
            !bench.session.analysisQueries(payload, &graph).hasPending(),
        OpenTimeoutMs);
    // Count only changes caused by the rename. The initial listing can still
    // settle after the function model and graph have answered.
    QTRY_VERIFY_WITH_TIMEOUT(listing->currentItem().has_value() &&
                                 !listing->jumpPending() &&
                                 !bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    // Initial discovery and navigation may retire the first source replica,
    // and the owner answers what is kept until the next is ready: completed
    // discovery reconciles the loader's provisional functions, which a replica
    // restored before it does not take in place.  Establish the cache baseline
    // once discovery is complete and a replica is ready after it, then require
    // this same idle replica to survive both display-name commits.
    first = {};
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.session.background().value("discovery_complete").toBool() &&
            bench.session.analysisReplicaReady() &&
            !bench.session.queries().hasPending(),
        OpenTimeoutMs);
    bench.session.read("decompile", payload, &reader,
                       [&](const QJsonObject &page) { first = page; });
    QTRY_VERIFY_WITH_TIMEOUT(!first.isEmpty(), OpenTimeoutMs);
    // The owner answers first what it keeps of a view, which an edit's own
    // view often is.  Which replica runs, and what it rendered, a read only
    // the replica answers says: the owner keeps no C of the function.
    const QJsonObject engineRead{{"address", hexAddress(Base)},
                                 {"representation", "c"}};
    const auto replicaPage = [&] {
      QJsonObject page;
      bench.session.read("decompile", engineRead, &reader,
                         [&](const QJsonObject &read) { page = read; });
      (void)QTest::qWaitFor([&] { return !page.isEmpty(); }, OpenTimeoutMs);
      return page;
    };
    const auto replica = replicaPage();
    QVERIFY(!replica.value("fixture_instance").toString().isEmpty());
    QSignalSpy listResets(&functions->model(), &QAbstractItemModel::modelReset);
    QSignalSpy listingMoves(listing, &ListingView::jumpSettled);
    QSignalSpy graphChanges(&graph, &GraphView::viewChanged);
    for (const auto &name :
         {QStringLiteral("current_thread"), QStringLiteral("thread_state")}) {
      QTRY_VERIFY_WITH_TIMEOUT(
          !bench.session.queries().hasPending() &&
              !bench.session.analysisQueries(payload, &reader).hasPending(),
          OpenTimeoutMs);
      const auto revision = bench.session.revision();
      edit["name"] = name;
      bench.session.editCode(edit, bench.session.epoch());
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.revision() != revision,
                               OpenTimeoutMs);
      QJsonObject current;
      bench.session.read("decompile", payload, &reader,
                         [&](const QJsonObject &page) { current = page; });
      QTRY_VERIFY_WITH_TIMEOUT(!current.isEmpty(), OpenTimeoutMs);
      QVERIFY(current.value("text").toString().contains(name + " = 1"));
      // The same replica took the commit in place and rendered nothing anew.
      const auto after = replicaPage();
      for (const auto *field :
           {"fixture_instance", "fixture_prepares", "fixture_pages"})
        QCOMPARE(after.value(field), replica.value(field));
      QCOMPARE(listResets.count(), 0);
      QCOMPARE(listingMoves.count(), 0);
      QCOMPARE(graphChanges.count(), 0);
      QCOMPARE(functions->currentAddress(), selectedFunction);
    }
    // A source comment takes effect in the same replica.
    const auto revision = bench.session.revision();
    const auto row = first.value("rows").toArray().first().toObject();
    bench.session.editCode({{"address", hexAddress(Base)},
                            {"representation", "source"},
                            {"kind", "comment"},
                            {"line", 0},
                            {"anchor", row.value("code_anchor")},
                            {"text", "checked source comment"}},
                           bench.session.epoch());
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.revision() != revision,
                             OpenTimeoutMs);
    QJsonObject changed;
    bench.session.read("decompile", payload, &reader,
                       [&](const QJsonObject &page) { changed = page; });
    QTRY_VERIFY_WITH_TIMEOUT(!changed.isEmpty(), OpenTimeoutMs);
    QVERIFY(
        changed.value("text").toString().contains("checked source comment"));
    const auto commented = replicaPage();
    for (const auto *field :
         {"fixture_instance", "fixture_prepares", "fixture_pages"})
      QCOMPARE(commented.value(field), replica.value(field));
    // So does a new name of another function, and a comment on the image.
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    auto current = bench.session.revision();
    bench.session.rename(Base + 16, QStringLiteral("renamed_in_place"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.revision() != current,
                             OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    current = bench.session.revision();
    bench.session.setComment(Base, QStringLiteral("in place"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.revision() != current,
                             OpenTimeoutMs);
    QJsonObject kept;
    bench.session.read("decompile", payload, &reader,
                       [&](const QJsonObject &page) { kept = page; });
    QTRY_VERIFY_WITH_TIMEOUT(!kept.isEmpty(), OpenTimeoutMs);
    const auto renamed = replicaPage();
    for (const auto *field :
         {"fixture_instance", "fixture_prepares", "fixture_pages"})
      QCOMPARE(renamed.value(field), replica.value(field));
    // So does a note on a function, and a declaration, whose views start anew.
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    current = bench.session.revision();
    bench.session.editFunction(Base + 16, {{"color", "#204060"}});
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.revision() != current,
                             OpenTimeoutMs);
    QJsonObject noted;
    bench.session.read("decompile", payload, &reader,
                       [&](const QJsonObject &page) { noted = page; });
    QTRY_VERIFY_WITH_TIMEOUT(!noted.isEmpty(), OpenTimeoutMs);
    const auto colored = replicaPage();
    for (const auto *field :
         {"fixture_instance", "fixture_prepares", "fixture_pages"})
      QCOMPARE(colored.value(field), replica.value(field));
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    current = bench.session.revision();
    bench.session.editFunction(Base + 16,
                               {{"type", "int renamed_in_place(int value)"}});
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.revision() != current,
                             OpenTimeoutMs);
    QJsonObject declared;
    bench.session.read("decompile", payload, &reader,
                       [&](const QJsonObject &page) { declared = page; });
    QTRY_VERIFY_WITH_TIMEOUT(!declared.isEmpty(), OpenTimeoutMs);
    const auto redrawn = replicaPage();
    QCOMPARE(redrawn.value("fixture_instance"),
             replica.value("fixture_instance"));
    QVERIFY(redrawn.value("fixture_pages").toInteger() >
            replica.value("fixture_pages").toInteger());
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    bool typesDeclared = false;
    bench.session.declareTypes(
        QStringLiteral("c"), QStringLiteral("struct IN_PLACE { int value; };"),
        [&](const QJsonObject &) { typesDeclared = true; });
    QTRY_VERIFY_WITH_TIMEOUT(typesDeclared, OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    QJsonObject typed;
    bench.session.read("decompile", payload, &reader,
                       [&](const QJsonObject &page) { typed = page; });
    QTRY_VERIFY_WITH_TIMEOUT(!typed.isEmpty(), OpenTimeoutMs);
    QCOMPARE(replicaPage().value("fixture_instance"),
             replica.value("fixture_instance"));
    // An edit to what the engine reads restores a fresh replica.
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    current = bench.session.revision();
    bench.session.deleteFunction(Base + 32);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.revision() != current,
                             OpenTimeoutMs);
    QJsonObject fresh;
    bench.session.read("decompile", payload, &reader,
                       [&](const QJsonObject &page) { fresh = page; });
    QTRY_VERIFY_WITH_TIMEOUT(!fresh.isEmpty(), OpenTimeoutMs);
    QVERIFY(replicaPage().value("fixture_instance") !=
            replica.value("fixture_instance"));
  }

  void functionsClicksKeepTheLoadedListAndDocument_data() {
    QTest::addColumn<QString>("worker");
    QTest::addColumn<QString>("input");
    QTest::newRow("fixture")
        << QString::fromLocal8Bit(TEST_WORKER) << QString();
    const auto worker = qEnvironmentVariable("NEVERD_RENAME_BENCH_WORKER");
    const auto input = qEnvironmentVariable("NEVERD_RENAME_BENCH_INPUT");
    if (!worker.isEmpty() && !input.isEmpty())
      QTest::newRow("native") << worker << input;
  }

  void backgroundFunctionDiscoveryKeepsSelection_data() {
    QTest::addColumn<bool>("sorted");
    QTest::newRow("address-order") << false;
    QTest::newRow("sorted-filtered") << true;
  }

  void backgroundDiscoveryKeepsSelectionBeyondCachedPages_data() {
    QTest::addColumn<bool>("sorted");
    QTest::addColumn<bool>("retire");
    QTest::newRow("address-order") << false << false;
    QTest::newRow("sorted-filtered") << true << false;
    QTest::newRow("filter-retires-address-refresh") << false << true;
  }

  void backgroundDiscoveryKeepsSelectionBeyondCachedPages() {
    QFETCH(bool, sorted);
    QFETCH(bool, retire);
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    LoadOptions options;
    options.analysis = false;
    session.open(writeFixture(directory, "chooser-refresh.bin"), options);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    AddressSpace space;
    ChooserModel model(session, space, ChooserKind::Functions);
    model.reload();
    QTRY_COMPARE(model.total(), 600);
    QTRY_VERIFY(!model.loading());
    if (sorted) {
      model.setFilter("function_");
      model.sort(0, Qt::DescendingOrder);
      QTRY_COMPARE(model.total(), 600);
      QTRY_VERIFY(!model.loading());
    }
    // Only page zero is loaded. Discovery moves its final row onto page one.
    QPersistentModelIndex selected(model.index(255, 0));
    QItemSelectionModel selection(&model);
    selection.setCurrentIndex(model.index(5, 0), QItemSelectionModel::Select);
    selection.select(model.index(255, 0), QItemSelectionModel::Select);
    const auto address = model.addressAt(selected.row());
    QVERIFY(address);
    QVERIFY(model.rowObject(256).isEmpty());
    QSignalSpy resets(&model, &QAbstractItemModel::modelReset);
    bool retired = false;
    if (retire)
      connect(&model, &QAbstractItemModel::layoutChanged, this, [&] {
        if (!retired) {
          retired = true;
          model.setFilter("function_599");
        }
      });
    QVERIFY(!writeFixture(directory, "chooser-refresh.bin.discover").isEmpty());
    auto background = session.background();
    background["functions"] = 601;
    SessionTestAccess::receive(
        session, {{"type", "heartbeat"},
                  {"project_id", session.queries().projectId()},
                  {"background_sequence",
                   SessionTestAccess::nextBackgroundSequence(session)},
                  {"background", background}});
    if (retire) {
      QTRY_VERIFY(retired);
      QTRY_COMPARE(model.total(), 1);
      QTRY_VERIFY(!model.loading());
      QCOMPARE(model.addressAt(0), std::optional<Address>(Base + 599 * 16));
      return;
    }
    QTRY_COMPARE_WITH_TIMEOUT(model.total(), 601, OpenTimeoutMs);
    QTRY_VERIFY(!model.loading());
    QVERIFY(selected.isValid());
    QCOMPARE(selected.row(), 256);
    QCOMPARE(model.addressAt(selected.row()), address);
    QCOMPARE(selection.currentIndex().row(), 6);
    QVERIFY(selection.isSelected(model.index(6, 0)));
    QVERIFY(selection.isSelected(model.index(256, 0)));
    QCOMPARE(selection.selectedIndexes().size(), 2);
    QCOMPARE(resets.count(), 0);
  }

  void backgroundFunctionDiscoveryKeepsSelection() {
    QFETCH(bool, sorted);
    QTemporaryDir directory;
    Workbench bench;
    const auto path = writeFixture(directory, "chooser-refresh.bin");
    bench.session.open(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *view = bench.functions();
    auto &model = view->model();
    auto *table = view->table();
    QTRY_COMPARE(model.total(), 600);
    QTRY_VERIFY(!bench.session.busy());
    if (sorted) {
      model.setFilter("function_");
      model.sort(0, Qt::DescendingOrder);
      QTRY_COMPARE(model.total(), 600);
      QTRY_VERIFY(!model.loading());
    }
    model.data(model.index(257, 0), Qt::DisplayRole);
    QTRY_VERIFY(!model.rowObject(257).isEmpty());
    const int row = sorted ? 20 : 255;
    const auto selected = model.addressAt(row);
    const auto alsoSelected = model.addressAt(257);
    QVERIFY(selected && alsoSelected);
    table->setCurrentIndex(model.index(row, 0));
    table->selectionModel()->select(model.index(257, 0),
                                    QItemSelectionModel::Select |
                                        QItemSelectionModel::Rows);
    table->scrollTo(model.index(row, 0));
    const int top = table->verticalScrollBar()->value();
    QSignalSpy resets(&model, &QAbstractItemModel::modelReset);
    QSignalSpy layouts(&model, &QAbstractItemModel::layoutChanged);
    QVERIFY(!writeFixture(directory, "chooser-refresh.bin.discover").isEmpty());
    auto background = bench.session.background();
    background["functions"] = 601;
    SessionTestAccess::receive(
        bench.session,
        {{"type", "heartbeat"},
         {"project_id", bench.session.queries().projectId()},
         {"background_sequence",
          SessionTestAccess::nextBackgroundSequence(bench.session)},
         {"background", background}});
    QTRY_COMPARE_WITH_TIMEOUT(model.total(), 601, OpenTimeoutMs);
    QTRY_VERIFY(!model.loading());
    QCOMPARE(resets.count(), 0);
    QVERIFY(layouts.count() > 0);
    QCOMPARE(view->currentAddress(), selected);
    QSet<Address> addresses;
    for (const auto &index : table->selectionModel()->selectedRows())
      if (const auto address = model.addressAt(index.row()))
        addresses.insert(*address);
    QCOMPARE(addresses, (QSet<Address>{*selected, *alsoSelected}));
    QCOMPARE(table->verticalScrollBar()->value(), top);
    QCOMPARE(model.filter(), sorted ? QStringLiteral("function_") : QString());
    // A filter change supersedes an in-flight background refresh.
    emit bench.session.functionsChanged();
    model.setFilter("function_599");
    QTRY_COMPARE_WITH_TIMEOUT(model.total(), 1, OpenTimeoutMs);
    QTRY_COMPARE(model.addressAt(0), std::optional<Address>(Base + 599 * 16));
  }

  void functionsClicksKeepTheLoadedListAndDocument() {
    QFETCH(QString, worker);
    QFETCH(QString, input);
    QTemporaryDir directory;
    auto path = writeFixture(directory, QStringLiteral("source-cache.bin"));
    if (!input.isEmpty()) {
      path = directory.filePath(QFileInfo(input).fileName());
      QVERIFY(QFile::copy(input, path));
      const auto pdb = qEnvironmentVariable("NEVERD_RENAME_BENCH_PDB");
      if (!pdb.isEmpty())
        QVERIFY(
            QFile::copy(pdb, directory.filePath(QFileInfo(pdb).fileName())));
    }
    Workbench bench(worker);
    bench.session.open(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), NativeOpenTimeoutMs);
    auto *functions = bench.functions();
    QVERIFY(functions);
    auto *table = functions->table();
    auto &model = functions->model();
    QTRY_VERIFY_WITH_TIMEOUT(!model.rowObject(20).isEmpty(),
                             NativeOpenTimeoutMs);
    // Wait for initial discovery before attributing a change to clicking.
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.busy(), NativeOpenTimeoutMs);
    QSignalSpy resets(&model, &QAbstractItemModel::modelReset);
    QSignalSpy revisions(&bench.session, &Session::revisionChanged);
    QSignalSpy discoveries(&bench.session, &Session::functionsChanged);
    connect(&model, &QAbstractItemModel::modelReset, this, [&] {
      qInfo() << "function list reset: revision" << bench.session.revision()
              << "functions" << bench.session.background().value("functions")
              << "revision events" << revisions.count() << "inventory events"
              << discoveries.count();
    });
    for (const int row : {8, 16, 20}) {
      const auto index = model.index(row, 0);
      const auto target = model.addressAt(row);
      QVERIFY(target);
      table->scrollTo(index);
      const auto cell =
          table->visualRect(index).intersected(table->viewport()->rect());
      QVERIFY(!cell.isEmpty());
      QTest::mouseClick(table->viewport(), Qt::LeftButton, Qt::NoModifier,
                        cell.center());
      QCOMPARE(table->currentIndex(), index);
      QTest::keyClick(table, Qt::Key_Return);
      QTRY_COMPARE_WITH_TIMEOUT(bench.window->disassembly()->currentFunction(),
                                target, NativeOpenTimeoutMs);
      QTest::qWait(100);
      QCOMPARE(table->currentIndex(), index);
    }
    qInfo() << "function activation: list resets" << resets.count()
            << "revisions" << revisions.count() << "discoveries"
            << discoveries.count();
    QCOMPARE(resets.count(), 0);
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView("source");
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY_WITH_TIMEOUT(code->complete(), NativeOpenTimeoutMs);
    qInfo() << "after pseudocode: list resets" << resets.count() << "revisions"
            << revisions.count() << "discoveries" << discoveries.count();
    const auto version = code->documentVersion();
    const auto index = table->currentIndex();
    table->setFocus();
    QTest::keyClick(table, Qt::Key_Return);
    QTest::qWait(100);
    QCOMPARE(code->documentVersion(), version);
    QCOMPARE(table->currentIndex(), index);
    QCOMPARE(resets.count(), 0);
  }

  void independentAnalysisViewsRunConcurrently() {
    QTemporaryDir directory;
    Workbench bench;
    QStringList diagnostics;
    connect(&bench.session, &Session::message, this,
            [&](const QString &text, int) { diagnostics.append(text); });
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("pseudocode-slow.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QObject slowOwner, fastOwner;
    bool slowFinished = false, fastFinished = false;
    bench.session.read(
        "decompile",
        {{"address", hexAddress(Base)}, {"representation", "source"}},
        &slowOwner, [&](const QJsonObject &) { slowFinished = true; });
    QTRY_VERIFY_WITH_TIMEOUT(
        diagnostics.join('\n').contains("fixture slow decompile started"),
        5000);
    bench.session.read(
        "decompile",
        {{"address", hexAddress(Base + 16)}, {"representation", "source"}},
        &fastOwner, [&](const QJsonObject &page) {
          fastFinished = !page.value("text").toString().isEmpty();
        });
    // A pinned slow function must not serialize another analysis window.
    QTRY_VERIFY_WITH_TIMEOUT(fastFinished, 1500);
    QVERIFY(!slowFinished);
    bench.session.cancelReads();
  }

  void cancellingOneAnalysisLeavesTheOtherRunning() {
    QTemporaryDir directory;
    Workbench bench;
    QStringList diagnostics;
    connect(&bench.session, &Session::message, this,
            [&](const QString &text, int) { diagnostics.append(text); });
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("pseudocode-parallel.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QObject firstOwner, secondOwner, replacementOwner;
    bool firstFinished = false, secondFinished = false,
         replacementFinished = false;
    bench.session.read(
        "decompile",
        {{"address", hexAddress(Base)}, {"representation", "source"}},
        &firstOwner, [&](const QJsonObject &) { firstFinished = true; });
    bench.session.read(
        "decompile",
        {{"address", hexAddress(Base + 16)}, {"representation", "source"}},
        &secondOwner, [&](const QJsonObject &) { secondFinished = true; });
    QTRY_VERIFY_WITH_TIMEOUT(
        diagnostics.join('\n').contains("fixture parallel decompile " +
                                        hexAddress(Base) + " started") &&
            diagnostics.join('\n').contains("fixture parallel decompile " +
                                            hexAddress(Base + 16) + " started"),
        5000);
    bench.session.cancelAnalysisReads(&firstOwner);
    bench.session.read(
        "decompile",
        {{"address", hexAddress(Base + 32)}, {"representation", "source"}},
        &replacementOwner,
        [&](const QJsonObject &) { replacementFinished = true; });
    QTRY_VERIFY_WITH_TIMEOUT(replacementFinished, 1500);
    QTRY_VERIFY_WITH_TIMEOUT(secondFinished, 5000);
    QVERIFY(!firstFinished);
  }

  void analysisReplicaOutlivesAReadNobodyWaitsFor() {
    // Going to another function while a read runs must not lose what the
    // replica has analyzed.  This read ends before starting over would pay.
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(writeFixture(directory,
                              QStringLiteral("slow-prepare-source-cache.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    const auto instance = [&](quint64 address, QObject &owner) {
      QString found;
      session.read(
          "decompile",
          {{"address", hexAddress(address)}, {"representation", "source"}},
          &owner, [&](const QJsonObject &page) {
            found = page.value("fixture_instance").toString();
          });
      QTest::qWaitFor([&] { return !found.isEmpty(); }, OpenTimeoutMs);
      return found;
    };
    QObject first, abandoned, next;
    const auto replica = instance(Base, first);
    QVERIFY(!replica.isEmpty());
    bool answered = false;
    session.read(
        "decompile",
        {{"address", hexAddress(Base + 16)}, {"representation", "source"}},
        &abandoned, [&](const QJsonObject &) { answered = true; });
    QTest::qWait(30);
    session.cancelAnalysisReads(&abandoned);
    QCOMPARE(instance(Base + 32, next), replica);
    QVERIFY(!answered);
  }

  void virtualReferencesReachOwnerFromBothAnalysisReplicas() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(writeFixture(
        directory, QStringLiteral("slow-prepare-source-cache-virtual.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QObject firstOwner, secondOwner;
    QJsonObject first, second;
    session.read("decompile",
                 {{"address", hexAddress(Base)}, {"representation", "source"}},
                 &firstOwner, [&](const QJsonObject &page) { first = page; });
    session.read(
        "decompile",
        {{"address", hexAddress(Base + 16)}, {"representation", "source"}},
        &secondOwner, [&](const QJsonObject &page) { second = page; });
    QTRY_VERIFY_WITH_TIMEOUT(!first.isEmpty() && !second.isEmpty(),
                             OpenTimeoutMs);
    QVERIFY(first.value("fixture_instance") !=
            second.value("fixture_instance"));
    const auto references = [&](quint64 target, const QString &kind) {
      QJsonObject page;
      session.read(
          "xrefs", {{"address", hexAddress(target)}, {"direction", "to"}},
          &firstOwner, [&](const QJsonObject &result) { page = result; });
      if (!QTest::qWaitFor([&] { return !page.isEmpty(); }, OpenTimeoutMs))
        return QSet<QString>{};
      QSet<QString> callers;
      for (const auto &item : page.value("items").toArray())
        if (item.toObject().value("kind") == kind)
          callers.insert(item.toObject().value("from").toString());
      return callers;
    };
    const QSet<QString> callers{hexAddress(Base + 2), hexAddress(Base + 18)};
    QCOMPARE(references(Base + 48, QStringLiteral("vcall")), callers);
    QCOMPARE(references(Base + 528, QStringLiteral("vslot")), callers);
  }

  void analysisFunctionStaysWithItsReplicaAcrossAnEdit() {
    // Two functions read at once hold their analyses in two replicas, and an
    // edit each takes in place leaves them there.
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(writeFixture(directory,
                              QStringLiteral("slow-prepare-source-cache.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QObject firstOwner, secondOwner;
    const auto read = [&](quint64 address, QObject &owner, QJsonObject &page) {
      page = {};
      session.read(
          "decompile",
          {{"address", hexAddress(address)}, {"representation", "source"}},
          &owner, [&page](const QJsonObject &result) { page = result; });
    };
    QJsonObject first, second, again;
    read(Base, firstOwner, first);
    read(Base + 16, secondOwner, second);
    QTRY_VERIFY_WITH_TIMEOUT(!first.isEmpty() && !second.isEmpty(),
                             OpenTimeoutMs);
    QVERIFY(first.value("fixture_instance") !=
            second.value("fixture_instance"));
    const auto current = session.revision();
    session.setComment(Base, QStringLiteral("in place"));
    QTRY_VERIFY_WITH_TIMEOUT(session.revision() != current, OpenTimeoutMs);
    read(Base + 16, secondOwner, again);
    QTRY_VERIFY_WITH_TIMEOUT(!again.isEmpty(), OpenTimeoutMs);
    for (const auto *field :
         {"fixture_instance", "fixture_prepares", "fixture_pages"})
      QCOMPARE(again.value(field), second.value(field));
  }

  void navigatingAwayRejoinsTheSameRunningDecompile() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(
        writeFixture(directory, QStringLiteral("source-cache-navigation.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QStringList diagnostics;
    connect(&session, &Session::message, this,
            [&](const QString &text, int) { diagnostics.append(text); });
    QObject owner;
    const QJsonObject first{{"address", hexAddress(Base)},
                            {"representation", "source"}};
    auto *originalLane = &session.analysisQueries(first, &owner);
    int abandoned = 0, completed = 0;
    session.read("decompile", first, &owner,
                 [&](const QJsonObject &) { ++abandoned; });
    const auto marker =
        "fixture parallel decompile " + hexAddress(Base) + " started";
    QTRY_VERIFY_WITH_TIMEOUT(diagnostics.join('\n').contains(marker),
                             OpenTimeoutMs);
    session.cancelAnalysisReads(&owner, true);
    QCOMPARE(originalLane->pendingReadCount(), 1);
    session.read(
        "decompile",
        {{"address", hexAddress(Base + 32)}, {"representation", "source"}},
        &owner, [&](const QJsonObject &) { ++completed; });
    QTRY_COMPARE_WITH_TIMEOUT(completed, 1, 1000);
    session.cancelAnalysisReads(&owner, true);
    QCOMPARE(&session.analysisQueries(first, &owner), originalLane);
    session.read("decompile", first, &owner,
                 [&](const QJsonObject &) { ++completed; });
    QTRY_COMPARE_WITH_TIMEOUT(completed, 2, OpenTimeoutMs);
    QCOMPARE(abandoned, 0);
    QCOMPARE(diagnostics.join('\n').count(marker), 1);
    // Another function can replace the mutable pipeline, but returning to
    // the earlier source still reaches its original replica/document cache.
    session.read(
        "decompile",
        {{"address", hexAddress(Base + 48)}, {"representation", "source"}},
        &owner, [&](const QJsonObject &) { ++completed; });
    QTRY_COMPARE_WITH_TIMEOUT(completed, 3, OpenTimeoutMs);
    session.read("decompile", first, &owner,
                 [&](const QJsonObject &) { ++completed; });
    QTRY_COMPARE_WITH_TIMEOUT(completed, 4, OpenTimeoutMs);
    QCOMPARE(diagnostics.join('\n').count(marker), 1);
  }

  void f5ExplicitlyRefreshesTheFocusedSource() {
    QTemporaryDir directory;
    Workbench bench;
    QStringList diagnostics;
    connect(&bench.session, &Session::message, this,
            [&](const QString &text, int) { diagnostics.append(text); });
    bench.window->openFile(
        writeFixture(directory, "source-cache-navigation.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base);
    QTRY_VERIFY(ListingViewTestAccess::settled(
        *bench.window->disassembly()->listing()));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView("source");
    QVERIFY(view);
    QTRY_VERIFY_WITH_TIMEOUT(view->text()->complete(), OpenTimeoutMs);
    const auto original = view->text()->allText();
    const auto marker =
        "fixture parallel decompile " + hexAddress(Base) + " started";
    const auto prepared = diagnostics.join('\n').count(marker);
    QVERIFY(prepared > 0);
    view->showFunction(Base + 32);
    QTRY_VERIFY_WITH_TIMEOUT(view->text()->complete(), OpenTimeoutMs);
    view->showFunction(Base);
    QTRY_VERIFY_WITH_TIMEOUT(view->text()->complete(), OpenTimeoutMs);
    QCOMPARE(view->text()->allText(), original);
    QCOMPARE(diagnostics.join('\n').count(marker), prepared);
    QVERIFY(activateTestWindow(view->window()));
    view->text()->setFocus();
    QTRY_VERIFY(view->text()->hasFocus());
    bench.action(ActionId::ViewPseudocode)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(view->text()->complete(), OpenTimeoutMs);
    QCOMPARE(diagnostics.join('\n').count(marker), prepared + 1);
    QCOMPARE(view->text()->allText(), original);
    // An independent document of the same revision can display the result.
    bench.action(ActionId::ViewDisassembly)->trigger();
    bench.window->disassembly()->focusContent();
    QTRY_VERIFY(bench.window->disassembly()->listing()->hasFocus());
    bench.action(ActionId::ViewPseudocode)->trigger();
    CodeView *other = nullptr;
    for (auto *candidate : bench.window->findChildren<CodeView *>())
      if (candidate != view &&
          candidate->representation() == view->representation())
        other = candidate;
    QVERIFY(other);
    QTRY_VERIFY_WITH_TIMEOUT(other->text()->complete(), OpenTimeoutMs);
    QCOMPARE(other->text()->allText(), original);
    QCOMPARE(diagnostics.join('\n').count(marker), prepared + 1);
  }

  void ownerDoesNotWarmPipelinesUsedOnlyByAnalysisReplicas() {
    // Reference indexing still runs in the owner. Pipeline warmup there
    // cannot accelerate a view prepared in a different analysis Session.
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    const auto preparation = [&] {
      return session.background()
          .value("warm")
          .toObject()
          .value("state")
          .toString();
    };
    session.open(writeFixture(directory, QStringLiteral("prepared.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(preparation(), QStringLiteral("off"),
                              OpenTimeoutMs);
    QJsonObject initialSnapshot;
    session.read(
        "analysis_snapshot", {}, this,
        [&](const QJsonObject &payload) { initialSnapshot = payload; });
    QTRY_VERIFY_WITH_TIMEOUT(initialSnapshot.contains("open"), OpenTimeoutMs);
    QVERIFY(initialSnapshot.value("open")
                .toObject()
                .value("step_discovery")
                .toBool());
    LoadOptions options;
    options.analysis = false;
    session.open(writeFixture(directory, QStringLiteral("unprepared.bin")),
                 options);
    QTRY_COMPARE_WITH_TIMEOUT(session.fileName(),
                              QStringLiteral("unprepared.bin"), OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(preparation(), QStringLiteral("off"),
                              OpenTimeoutMs);
    QJsonObject disabledSnapshot;
    session.read(
        "analysis_snapshot", {}, this,
        [&](const QJsonObject &payload) { disabledSnapshot = payload; });
    QTRY_VERIFY_WITH_TIMEOUT(disabledSnapshot.contains("open"), OpenTimeoutMs);
    QVERIFY(!disabledSnapshot.value("open")
                 .toObject()
                 .value("step_discovery")
                 .toBool());
  }

  void analysisReplicaRefinesSourceOnceItsCallSummariesAreReady() {
    // The replica restores with call_summaries, solves them while no read
    // waits, and the session reads shown source again exactly once.
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    QSignalSpy refined(&session, &Session::sourceRefined);
    session.open(
        writeFixture(directory, QStringLiteral("summaries-ready.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QObject owner;
    const QJsonObject payload{{"address", hexAddress(Base)},
                              {"representation", "source"}};
    const auto read = [&] {
      bool done = false;
      session.analysisQueries(payload, &owner)
          .subscribe({"decompile", payload}, &owner,
                     [&](const QJsonObject &response) {
                       done = response.value("status") == QLatin1String("ok");
                     });
      QTRY_VERIFY_WITH_TIMEOUT(done, OpenTimeoutMs);
    };
    read();
    // The job runs across idle steps: about 4 s here, 9 s on a macOS runner.
    QTRY_COMPARE_WITH_TIMEOUT(refined.count(), 1, NativeOpenTimeoutMs);
    // Reads go on after the refinement, which later heartbeats repeat none of.
    read();
    read();
    QCOMPARE(refined.count(), 1);
    // Then the replica reads start in renders functions ahead.
    QTRY_COMPARE_WITH_TIMEOUT(session.analysisRenderAheadState(),
                              QStringLiteral("done"), NativeOpenTimeoutMs);
  }

  void pseudocodeViewReadsWhatItsReplicaRenderedAhead() {
    // A view asks under the options a function opens with.  If the job rendered
    // under any others, its work would reach nobody, and nothing else shows it.
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(writeFixture(
        directory, QStringLiteral("summaries-ready-source-cache.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QObject owner;
    // Asking for C goes to the engine, which reports the pages it has answered.
    int pages = 0;
    const auto readPages = [&](quint64 address) {
      pages = 0;
      const QJsonObject function{{"address", hexAddress(address)},
                                 {"representation", "c"}};
      session.analysisQueries(function, &owner)
          .subscribe({"decompile", function}, &owner,
                     [&](const QJsonObject &response) {
                       pages = response.value("payload")
                                   .toObject()
                                   .value("fixture_pages")
                                   .toInt(-1);
                     });
      QTRY_VERIFY_WITH_TIMEOUT(pages != 0, OpenTimeoutMs);
    };
    readPages(Base);
    QTRY_COMPARE_WITH_TIMEOUT(session.analysisRenderAheadState(),
                              QStringLiteral("done"), NativeOpenTimeoutMs);
    readPages(Base + 16);
    const int before = pages;
    QVERIFY(before > 0);
    CodeText code(session);
    code.resize(900, 700);
    code.show();
    code.load(Base + 32, QStringLiteral("source"));
    QTRY_VERIFY_WITH_TIMEOUT(code.complete(), NativeOpenTimeoutMs);
    QVERIFY(!code.allText().isEmpty());
    readPages(Base + 48);
    QCOMPARE(pages, before + 1);
  }

  void pseudocodeViewReadsWhatAnEarlierSessionRendered() {
    QTemporaryDir directory;
    const auto path = writeFixture(
        directory,
        QStringLiteral("summaries-ready-render-store-source-cache.bin"));
    // Asking for C goes to the engine, which reports the pages it has answered.
    const auto readPages = [](Session &session, quint64 address) {
      QObject owner;
      int pages = 0;
      const QJsonObject function{{"address", hexAddress(address)},
                                 {"representation", "c"}};
      session.analysisQueries(function, &owner)
          .subscribe({"decompile", function}, &owner,
                     [&](const QJsonObject &response) {
                       pages = response.value("payload")
                                   .toObject()
                                   .value("fixture_pages")
                                   .toInt(-1);
                     });
      return QTest::qWaitFor([&] { return pages != 0; }, OpenTimeoutMs) ? pages
                                                                        : -1;
    };
    QString rendered;
    {
      Session session(QString::fromLocal8Bit(TEST_WORKER));
      session.open(path);
      QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
      QVERIFY(readPages(session, Base) > 0);
      QTRY_COMPARE_WITH_TIMEOUT(session.analysisRenderAheadState(),
                                QStringLiteral("done"), NativeOpenTimeoutMs);
      CodeText code(session);
      code.resize(900, 700);
      code.show();
      code.load(Base + 32, QStringLiteral("source"));
      QTRY_VERIFY_WITH_TIMEOUT(code.complete(), NativeOpenTimeoutMs);
      rendered = code.allText();
      QVERIFY(!rendered.isEmpty());
    }
    {
      Session session(QString::fromLocal8Bit(TEST_WORKER));
      session.open(path);
      QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
      CodeText code(session);
      code.resize(900, 700);
      code.show();
      code.load(Base + 32, QStringLiteral("source"));
      QTRY_VERIFY_WITH_TIMEOUT(code.complete(), NativeOpenTimeoutMs);
      QCOMPARE(code.allText(), rendered);
      // The owner answered: no replica has started.
      QTest::qWait(100);
      QVERIFY(!session.analysisReplicaStarted());
      // A view no session kept starts one.  The first page this session's
      // engine writes is for this request.
      QCOMPARE(readPages(session, Base + 48), 1);
      QVERIFY(session.analysisReplicaStarted());
    }
    // An edit about to be read starts one, though its function is kept.
    Session editing(QString::fromLocal8Bit(TEST_WORKER));
    editing.open(path);
    QTRY_VERIFY_WITH_TIMEOUT(editing.loaded(), OpenTimeoutMs);
    QTest::qWait(100);
    QVERIFY(!editing.analysisReplicaStarted());
    editing.prepareFunctionRead(Base + 32);
    QVERIFY(editing.analysisReplicaStarted());
    QTRY_VERIFY_WITH_TIMEOUT(editing.analysisReplicaReady(), OpenTimeoutMs);
  }

  void idleProjectRendersBeforeTheFirstSourceView() {
    QTemporaryDir directory;
    const auto path = writeFixture(
        directory,
        QStringLiteral("summaries-ready-render-store-source-cache.bin"));
    QFile image(path);
    QVERIFY(image.open(QIODevice::ReadWrite));
    QVERIFY(image.resize(
        ::neverd::limits::gui::kSessionIdleRenderMinimumImageBytes));
    image.close();
    {
      Session session(QString::fromLocal8Bit(TEST_WORKER));
      session.open(path);
      QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
      QTRY_COMPARE_WITH_TIMEOUT(session.analysisRenderAheadState(),
                                QStringLiteral("done"), NativeOpenTimeoutMs);
    }
    Session reader(QString::fromLocal8Bit(TEST_WORKER));
    reader.open(path);
    QTRY_VERIFY_WITH_TIMEOUT(reader.loaded(), OpenTimeoutMs);
    QJsonObject kept;
    reader.read(QStringLiteral("kept_renders"), {}, this,
                [&](const QJsonObject &payload) { kept = payload; });
    QTRY_VERIFY_WITH_TIMEOUT(kept.value("complete").toBool(), OpenTimeoutMs);
    QVERIFY(!reader.analysisReplicaStarted());
  }

  void ownerAnswersForItsPagesWhileAReplicaIsReady() {
    QTemporaryDir directory;
    const auto path = writeFixture(
        directory,
        QStringLiteral("summaries-ready-render-store-source-cache.bin"));
    {
      // An earlier session renders every function into the project's store.
      Session session(QString::fromLocal8Bit(TEST_WORKER));
      session.open(path);
      QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
      session.prepareFunctionRead(Base);
      QTRY_COMPARE_WITH_TIMEOUT(session.analysisRenderAheadState(),
                                QStringLiteral("done"), NativeOpenTimeoutMs);
    }
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(path);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QObject reader, other;
    const auto read = [&](QObject &owner, const QJsonObject &function) {
      QJsonObject payload;
      session.analysisQueries(function, &owner)
          .subscribe({"decompile", function}, &owner,
                     [&](const QJsonObject &response) {
                       payload = response.value("payload").toObject();
                     });
      (void)QTest::qWaitFor([&] { return !payload.isEmpty(); }, OpenTimeoutMs);
      return payload;
    };
    const QJsonObject kept{{"address", hexAddress(Base + 32)},
                           {"representation", "source"},
                           {"offset", 0},
                           {"limit", 4}};
    // The owner answers from the store, and no replica starts.
    const auto given = read(reader, kept);
    QVERIFY(!given.value("etag").toString().isEmpty());
    QTest::qWait(100);
    QVERIFY(!session.analysisReplicaStarted());
    // A note reads nowhere, and a graph, which the owner does not answer from
    // the store, starts a replica that is ready from then on.  A graph solves
    // no summaries, whose refinement would have every view read its page whole.
    const auto revision = session.revision();
    session.editFunction(Base + 16, {{"color", "#204060"}});
    QTRY_VERIFY_WITH_TIMEOUT(session.revision() != revision, OpenTimeoutMs);
    const QJsonObject graphed{{"address", hexAddress(Base + 48)}};
    bool drawn = false;
    session.analysisQueries(graphed, &other)
        .subscribe({"cfg", graphed}, &other, [&](const QJsonObject &response) {
          drawn = response.value("status") == QLatin1String("ok");
        });
    QTRY_VERIFY_WITH_TIMEOUT(drawn, OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(session.analysisReplicaReady(), OpenTimeoutMs);
    // The owner still answers for the page it gave: it says the page stands,
    // where the ready replica would send its own whole.
    const auto again = read(reader, kept);
    QVERIFY(!again.isEmpty());
    QCOMPARE(again.value("etag"), given.value("etag"));
    QCOMPARE(again.value("text"), given.value("text"));
    QVERIFY(session.analysisReplicaReady());
    // A graph is still the replica's to draw.
    GraphView graph(session);
    graph.showFunction(Base + 32);
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.loaded() && graph.currentAddress() == Base + 32, OpenTimeoutMs);
  }

  void ownerReadsWhatChangedOfThePageItGave() {
    QTemporaryDir directory;
    const auto path = writeFixture(
        directory,
        QStringLiteral("summaries-ready-render-store-source-cache.bin"));
    {
      // An earlier session renders every function into the project's store.
      Session session(QString::fromLocal8Bit(TEST_WORKER));
      session.open(path);
      QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
      session.prepareFunctionRead(Base);
      QTRY_COMPARE_WITH_TIMEOUT(session.analysisRenderAheadState(),
                                QStringLiteral("done"), NativeOpenTimeoutMs);
    }
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(path);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QObject reader;
    const auto read = [&](const QJsonObject &function) {
      QJsonObject payload;
      session.analysisQueries(function, &reader)
          .subscribe({"decompile", function}, &reader,
                     [&](const QJsonObject &response) {
                       payload = response.value("payload").toObject();
                     });
      (void)QTest::qWaitFor([&] { return !payload.isEmpty(); }, OpenTimeoutMs);
      return payload;
    };
    const auto metadata = [&] {
      QJsonObject payload;
      session.read(QStringLiteral("metadata"), {}, &reader,
                   [&](const QJsonObject &answer) { payload = answer; });
      (void)QTest::qWaitFor([&] { return !payload.isEmpty(); }, OpenTimeoutMs);
      return payload;
    };
    const QJsonObject kept{{"address", hexAddress(Base + 32)},
                           {"representation", "source"},
                           {"offset", 0},
                           {"limit", 4}};
    const auto given = read(kept);
    QVERIFY(!given.value("etag").toString().isEmpty());
    QVERIFY(!session.analysisReplicaStarted());
    // A comment the page shows: the owner names the page it gave, so the
    // comment carries the read of what changed of it, which answers the view's
    // read after it.
    const auto followed = metadata().value("following_reads").toInteger();
    const auto revision = session.revision();
    session.setComment(Base + 32, QStringLiteral("seen from the owner"));
    QTRY_VERIFY_WITH_TIMEOUT(session.revision() != revision, OpenTimeoutMs);
    const auto again = read(kept);
    QVERIFY(again.value("text").toString().contains(
        QStringLiteral("seen from the owner")));
    QVERIFY(again.value("etag") != given.value("etag"));
    QCOMPARE(metadata().value("following_reads").toInteger(), followed + 1);
    QVERIFY(!session.analysisReplicaStarted());
  }

  void aViewThatAsksAtAnEditTakesThePageTheOwnerReadWithIt() {
    QTemporaryDir directory;
    const auto path = writeFixture(
        directory,
        QStringLiteral("summaries-ready-render-store-source-cache.bin"));
    {
      // An earlier session renders every function into the project's store.
      Session session(QString::fromLocal8Bit(TEST_WORKER));
      session.open(path);
      QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
      session.prepareFunctionRead(Base);
      QTRY_COMPARE_WITH_TIMEOUT(session.analysisRenderAheadState(),
                                QStringLiteral("done"), NativeOpenTimeoutMs);
    }
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(path);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QObject reader;
    const QJsonObject kept{{"address", hexAddress(Base + 32)},
                           {"representation", "source"},
                           {"offset", 0},
                           {"limit", 4}};
    QJsonObject shown;
    const auto read = [&] {
      shown = {};
      session.analysisQueries(kept, &reader)
          .subscribe({"decompile", kept}, &reader,
                     [&](const QJsonObject &response) {
                       shown = response.value("payload").toObject();
                     });
    };
    read();
    QTRY_VERIFY_WITH_TIMEOUT(!shown.isEmpty(), OpenTimeoutMs);
    const auto given = shown;
    QVERIFY(!given.value("etag").toString().isEmpty());
    // As a view does: it reads its page again where the revision changes.
    int asked = 0;
    connect(&session, &Session::revisionChanged, &reader, [&] {
      ++asked;
      read();
    });
    const auto taken = session.analysisPagesTaken();
    const auto ownerReads = session.analysisOwnerReads();
    // The edit's reply carries the page, which the view's read takes: the
    // owner is asked nothing for it.
    session.setComment(Base + 32, QStringLiteral("taken with the edit"));
    QTRY_VERIFY_WITH_TIMEOUT(asked == 1, OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(!shown.isEmpty(), OpenTimeoutMs);
    QVERIFY(shown.value("text").toString().contains(
        QStringLiteral("taken with the edit")));
    QVERIFY(shown.value("etag") != given.value("etag"));
    QCOMPARE(session.analysisPagesTaken(), taken + 1);
    QCOMPARE(session.analysisOwnerReads(), ownerReads);
    // The page it keeps from here is the owner's to answer for, as one the
    // owner was asked for is: the next edit's reply carries it again.
    session.setComment(Base + 32, QStringLiteral("and taken again"));
    QTRY_VERIFY_WITH_TIMEOUT(asked == 2, OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(!shown.isEmpty(), OpenTimeoutMs);
    QVERIFY(shown.value("text").toString().contains(
        QStringLiteral("and taken again")));
    QCOMPARE(session.analysisPagesTaken(), taken + 2);
    QCOMPARE(session.analysisOwnerReads(), ownerReads);
    QTRY_VERIFY_WITH_TIMEOUT(!session.queries().hasPending(), OpenTimeoutMs);
  }

  void theViewsThatShowAnEditGoAheadOfTheOthersAtItsRevision() {
    QTemporaryDir directory;
    const auto path = writeFixture(
        directory,
        QStringLiteral("summaries-ready-render-store-source-cache.bin"));
    {
      // An earlier session renders every function into the project's store.
      Session session(QString::fromLocal8Bit(TEST_WORKER));
      session.open(path);
      QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
      session.prepareFunctionRead(Base);
      QTRY_COMPARE_WITH_TIMEOUT(session.analysisRenderAheadState(),
                                QStringLiteral("done"), NativeOpenTimeoutMs);
    }
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 32);
    QTRY_COMPARE(assembly->currentFunction(),
                 std::optional<Address>(Base + 32));
    bench.action(ActionId::ViewPseudocode)->trigger();
    // The window opens once the listing's jump has landed.
    QTRY_VERIFY_WITH_TIMEOUT(bench.codeView(QStringLiteral("source")),
                             OpenTimeoutMs);
    auto *view = bench.codeView(QStringLiteral("source"));
    auto *code = view->text();
    QTRY_VERIFY_WITH_TIMEOUT(settled(code) && code->lineCount() > 2,
                             OpenTimeoutMs);
    auto *listing = assembly->listing();
    QTRY_VERIFY(ListingViewTestAccess::settled(*listing));
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    // What another listener finds when it hears of the revision: the code
    // view shows the edit's page already, which the reply carried, and the
    // listing has asked for its rows.
    QObject reader;
    QString shown;
    quint64 asked = 0;
    bool loading = true;
    int heard = 0;
    PaintedParts painted;
    qint64 paintedWhenHeard = 0;
    connect(&bench.session, &Session::revisionChanged, &reader, [&] {
      ++heard;
      shown = code->allText();
      loading = code->loading();
      asked = ListingViewTestAccess::requests(*listing);
      paintedWhenHeard = painted.area();
    });
    // And when the views take what is there: the listing has asked by then,
    // so that the worker reads its rows meanwhile.
    quint64 askedBeforeTaking = 0;
    connect(&bench.session, &Session::shownRevisionAsked, &reader, [&] {
      askedBeforeTaking = ListingViewTestAccess::requests(*listing);
    });
    const auto taken = bench.session.analysisPagesTaken();
    const auto requests = ListingViewTestAccess::requests(*listing);
    // Painted, so that its lines have layouts to lend.
    QVERIFY(QTest::qWaitForWindowExposed(bench.window.get()));
    QVERIFY(!code->viewport()->grab().isNull());
    // Whether what the window keeps of the view can be looked at; where it
    // cannot, the checks of its pixels are left out, as the tests of the
    // rows alone are.
    const bool pictures = windowShows(code->viewport());
    const auto layouts = code->layoutsKept();
    const auto rowsKept = code->pageRowsKept();
    const auto spansKept = code->spansKept();
    for (int turn = 0; turn < 4; ++turn)
      QCoreApplication::processEvents();
    code->viewport()->installEventFilter(&painted);
    const auto checks = PaintCheck::checks();
    bench.session.setComment(Base + 32, QStringLiteral("shown at once"));
    QTRY_VERIFY_WITH_TIMEOUT(heard == 1, OpenTimeoutMs);
    // The page was painted as the edit's reply was taken in, before the
    // others heard of the revision: the line the note is on and no other,
    // the rest being as the window keeps them.
    QVERIFY(paintedWhenHeard > 0);
    QVERIFY2(paintedWhenHeard <= qint64(code->viewport()->width()) *
                                     code->cursorViewportRect().height(),
             qPrintable(QString::number(paintedWhenHeard)));
    code->viewport()->removeEventFilter(&painted);
    QVERIFY2(shown.contains(QStringLiteral("shown at once")),
             qPrintable(shown));
    QVERIFY(!loading);
    QCOMPARE(asked, requests + 1);
    QCOMPARE(askedBeforeTaking, requests + 1);
    QCOMPARE(bench.session.analysisPagesTaken(), taken + 1);
    // The lines the edit left as they read took the layouts built for them.
    QVERIFY(code->layoutsKept() > layouts);
    // A note is a row's: the page brought other rows, which were read.
    QCOMPARE(code->pageRowsKept(), rowsKept);
    // They were colored as the lines that read the same in their places, and
    // the line with the note by its own text: each as one read afresh.
    QCOMPARE(code->spansKept(), spansKept + code->lineCount() - 1);
    QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
    // Each asks once: the word that follows, to everyone, reads nothing again.
    QTRY_VERIFY_WITH_TIMEOUT(ListingViewTestAccess::settled(*listing) &&
                                 !bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    QCOMPARE(ListingViewTestAccess::requests(*listing), requests + 1);
    QVERIFY(code->allText().contains(QStringLiteral("shown at once")));
    // What the window keeps of the view is the view painted whole.
    if (code->viewport()->devicePixelRatioF() == 1)
      QVERIFY(PaintCheck::checks() > checks);
    const QImage keptByWindow = windowPixels(code->viewport());
    code->viewport()->update();
    for (int turn = 0; turn < 4; ++turn)
      QCoreApplication::processEvents();
    if (pictures)
      QCOMPARE(keptByWindow, windowPixels(code->viewport()));
    // A note as long as the one it replaces leaves every word of the line
    // where it was and colored as it was: the line is painted again for its
    // text alone.
    bench.session.setComment(Base + 32, QStringLiteral("known at once"));
    QTRY_VERIFY_WITH_TIMEOUT(
        code->allText().contains(QStringLiteral("known at once")) &&
            settled(code) && !bench.session.queries().hasPending() &&
            ListingViewTestAccess::settled(*listing),
        OpenTimeoutMs);
    for (int turn = 0; turn < 4; ++turn)
      QCoreApplication::processEvents();
    const QImage noted = windowPixels(code->viewport());
    code->viewport()->update();
    for (int turn = 0; turn < 4; ++turn)
      QCoreApplication::processEvents();
    if (pictures) {
      QVERIFY(noted != keptByWindow);
      QCOMPARE(noted, windowPixels(code->viewport()));
    }
    // The lines that read as they did kept their layouts through the page
    // read again: what they draw is what layouts built afresh draw, which a
    // change of style has every line build.
    QTRY_VERIFY(QTest::qWaitForWindowExposed(bench.window.get()));
    const QImage kept = code->viewport()->grab().toImage();
    emit Theme::instance().changed();
    QCoreApplication::processEvents();
    const QImage afresh = code->viewport()->grab().toImage();
    QVERIFY(!kept.isNull());
    QCOMPARE(kept, afresh);
    // A revision said by itself is read as before.
    const auto version = code->documentVersion();
    emit bench.session.revisionChanged();
    QTRY_VERIFY_WITH_TIMEOUT(
        settled(code) && !bench.session.queries().hasPending(), OpenTimeoutMs);
    QVERIFY(code->documentVersion() != version ||
            code->allText().contains(QStringLiteral("known at once")));
    // The page read again brought the rows it had brought: they were not
    // read a second time.
    QVERIFY(code->pageRowsKept() > rowsKept);
    QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
    // The two notes, and the word said by itself.
    QCOMPARE(heard, 3);
  }

  /// The pseudocode of \p fixture's function, shown, complete and focused.
  CodeText *shownCode(Workbench &bench, QTemporaryDir &directory,
                      const QString &fixture) {
    bench.window->openFile(writeFixture(directory, fixture));
    if (!QTest::qWaitFor([&] { return bench.session.loaded(); }, OpenTimeoutMs))
      return nullptr;
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x140);
    if (!QTest::qWaitFor(
            [&] {
              return assembly->currentFunction() ==
                     std::optional<Address>(Base + 0x140);
            },
            OpenTimeoutMs))
      return nullptr;
    bench.action(ActionId::ViewPseudocode)->trigger();
    if (!QTest::qWaitFor(
            [&] { return bench.codeView(QStringLiteral("source")) != nullptr; },
            OpenTimeoutMs))
      return nullptr;
    auto *view = bench.codeView(QStringLiteral("source"));
    auto *code = view->text();
    if (!QTest::qWaitFor([&] { return code->complete(); }, OpenTimeoutMs) ||
        !activateTestWindow(view->window()) ||
        !QTest::qWaitForWindowExposed(view->window()))
      return nullptr;
    code->setFocus();
    return QTest::qWaitFor([&] { return code->hasFocus(); }) ? code : nullptr;
  }

  void theLinesARenameWritesAreLaidOutWhileTheWorkerReadsIt() {
    // A rename's answer brings a caller's text with the new name on the lines
    // that linked the old one.  The view lays those lines out as the rename
    // leaves, while the worker reads it, and shows nothing of them; the line
    // the answer brings takes the layout where it reads as the view read the
    // rename to write it.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    auto *code = shownCode(bench, directory,
                           QStringLiteral("pseudocode-navigation.bin"));
    QVERIFY(code);
    if (code->hasPrelude() && code->preludeFolded())
      code->setPreludeFolded(false);
    QVERIFY(code->allText().contains(QStringLiteral("return function_22();")));
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    // What a view does that does not read ahead of the answer.
    CodeTextTestAccess::setReadsAhead(*code, false);
    const auto renamed = [&](Address address, const QString &name) {
      const QString before = code->allText();
      const auto revision = bench.session.revision();
      bench.session.rename(address, name);
      // The worker has the say: the text reads as it did until it answers.
      if (code->allText() != before)
        return false;
      return QTest::qWaitFor(
          [&] {
            return bench.session.revision() != revision && code->complete() &&
                   !bench.session.queries().hasPending();
          },
          OpenTimeoutMs);
    };
    auto taken = code->readyLinesTaken();
    QVERIFY(renamed(Base + 0x160, QStringLiteral("made_ready")));
    QVERIFY(code->allText().contains(QStringLiteral("return made_ready();")));
    QCOMPARE(code->readyLinesTaken(), taken + 1);
    QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
    // The function's own name, on the line of its definition.
    taken = code->readyLinesTaken();
    QVERIFY(renamed(Base + 0x140, QStringLiteral("the_caller")));
    QVERIFY(code->allText().contains(QStringLiteral("the_caller(void)")));
    QCOMPARE(code->readyLinesTaken(), taken + 1);
    // A name of something the text links nowhere makes no line ready.
    taken = code->readyLinesTaken();
    QVERIFY(renamed(Base + 16, QStringLiteral("named_elsewhere")));
    QCOMPARE(code->readyLinesTaken(), taken);
    // A name the worker refuses leaves the text as it was, and the lines made
    // ready for it are no one's: the next rename's are taken as before.
    const QString standing = code->allText();
    bench.session.rename(Base + 0x160, QStringLiteral("not a name"));
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    QCOMPARE(code->allText(), standing);
    QCOMPARE(code->readyLinesTaken(), taken);
    QVERIFY(renamed(Base + 0x160, QStringLiteral("named_after_all")));
    QVERIFY(
        code->allText().contains(QStringLiteral("return named_after_all();")));
    QCOMPARE(code->readyLinesTaken(), taken + 1);
    // A line the viewport does not show is laid out when it is painted.
    code->verticalScrollBar()->setValue(code->verticalScrollBar()->maximum());
    if (code->verticalScrollBar()->value() > 0) {
      taken = code->readyLinesTaken();
      QVERIFY(renamed(Base + 0x140, QStringLiteral("out_of_view")));
      QCOMPARE(code->readyLinesTaken(), taken);
    }
  }

  void theFirstLinesOfManyARenameWritesAreMadeReady() {
    // Where many lines of the viewport link the name, the first few are laid
    // out ahead and the rest as they are painted.  One of the few holds the
    // name twice with characters beyond ASCII between: it reads as the worker
    // writes it, or the line the answer brings would not take its layout.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    auto *code = shownCode(bench, directory, QStringLiteral("code-calls.bin"));
    QVERIFY(code);
    if (code->hasPrelude() && code->preludeFolded())
      code->setPreludeFolded(false);
    QVERIFY(!code->anyFolded());
    QVERIFY(code->lineCount() > 300);
    code->verticalScrollBar()->setValue(0);
    QVERIFY(code->viewport()->height() / QFontMetrics(code->font()).height() >
            2 * ::neverd::limits::gui::kCodeViewLinesMadeReadyForRename);
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    CodeTextTestAccess::setReadsAhead(*code, false);
    const auto renamed = [&](Address address, const QString &name) {
      const auto revision = bench.session.revision();
      bench.session.rename(address, name);
      return QTest::qWaitFor(
          [&] {
            return bench.session.revision() != revision && code->complete() &&
                   !bench.session.queries().hasPending();
          },
          OpenTimeoutMs);
    };
    auto taken = code->readyLinesTaken();
    QVERIFY(renamed(Base + 0x160, QStringLiteral("called_often")));
    QCOMPARE(code->readyLinesTaken(),
             taken + ::neverd::limits::gui::kCodeViewLinesMadeReadyForRename);
    const QStringList lines = code->allText().split(QLatin1Char('\n'));
    QCOMPARE(lines.value(3),
             QString::fromUtf8("  v0 += called_often(v0); /* \xE5\x90\x8D"
                               "\xE7\xA7\xB0 */ v0 -= called_often(v0);"));
    // The comment and the string spell the name the function had.
    QVERIFY(lines.value(2).contains(QStringLiteral("function_22")));
    QVERIFY(lines.value(4).contains(QStringLiteral("\"function_22\"")));
    QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
    // Lines below the viewport are not made ready, and those under a fold's
    // summary are not either.
    code->verticalScrollBar()->setValue(0);
    taken = code->readyLinesTaken();
    QVERIFY(renamed(Base + 0x150, QStringLiteral("called_seldom")));
    QVERIFY(code->allText().contains(QStringLiteral("called_seldom(v0)")));
    QCOMPARE(code->readyLinesTaken(), taken + 1);
    code->verticalScrollBar()->setValue(code->verticalScrollBar()->maximum());
    QVERIFY(code->verticalScrollBar()->value() > 20);
    code->setFolded(true);
    QVERIFY(code->anyFolded());
    taken = code->readyLinesTaken();
    QVERIFY(renamed(Base + 0x160, QStringLiteral("called_under_a_fold")));
    QVERIFY(code->readyLinesTaken() > taken);
    QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
  }

  void aRenamesPagesReadAsTheWorkerWritesThem_data() {
    QTest::addColumn<QString>("fixture");
    QTest::addColumn<int>("named");
    QTest::addColumn<QString>("name");
    QTest::newRow("a call") << QStringLiteral("pseudocode-navigation.bin")
                            << 0x160 << QStringLiteral("renamed_callee");
    QTest::newRow("the definition")
        << QStringLiteral("pseudocode-navigation.bin") << 0x140
        << QStringLiteral("renamed_itself");
    QTest::newRow("calls down two pages")
        << QStringLiteral("code-calls.bin") << 0x160
        << QStringLiteral("called_by_a_longer_name");
    QTest::newRow("a shorter name")
        << QStringLiteral("code-calls.bin") << 0x160 << QStringLiteral("fn");
    QTest::newRow("a few calls") << QStringLiteral("code-calls.bin") << 0x150
                                 << QStringLiteral("seldom");
    QTest::newRow("a name beyond ASCII")
        << QStringLiteral("code-calls.bin") << 0x160
        << QString::fromUtf8("\xE5\x90\x8D\xE7\xA7\xB0_fn");
  }

  void aRenamesPagesReadAsTheWorkerWritesThem() {
    // What a view reads ahead of a rename's answer is what the answer brings:
    // the pages it holds, read as pagesRenamed reads them, are the pages the
    // worker gives after the rename, field for field, but for the revision
    // they are of and the name each has in the worker.
    QFETCH(QString, fixture);
    QFETCH(int, named);
    QFETCH(QString, name);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    auto *code = shownCode(bench, directory, fixture);
    QVERIFY(code);
    CodeTextTestAccess::setReadsAhead(*code, false);
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    const auto before = CodeTextTestAccess::pages(*code);
    const auto read = pagesRenamed(before, Base + named, name);
    QVERIFY(read.has_value());
    QVERIFY(!read->data);
    const auto revision = bench.session.revision();
    bench.session.rename(Base + named, name);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.revision() != revision &&
                                 code->complete() &&
                                 !bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    const auto after = CodeTextTestAccess::pages(*code);
    QCOMPARE(after.size(), read->pages.size());
    QVERIFY(after != before);
    QStringList differing;
    for (qsizetype page = 0; page < after.size(); ++page) {
      QStringList fields = after[page].keys();
      for (const QString &field : read->pages[page].keys())
        if (!fields.contains(field))
          fields.append(field);
      for (const QString &field : std::as_const(fields))
        if (after[page].value(field) != read->pages[page].value(field))
          differing.append(
              QStringLiteral("%1 of page %2").arg(field).arg(page));
    }
    QStringList expected;
    for (qsizetype page = 0; page < after.size(); ++page)
      for (const char *field : {"etag", "revision"})
        expected.append(QStringLiteral("%1 of page %2")
                            .arg(QLatin1String(field))
                            .arg(page));
    differing.sort();
    expected.sort();
    QCOMPARE(differing, expected);
  }

  void aRenameShowsBeforeTheWorkerAnswers_data() {
    QTest::addColumn<QString>("fixture");
    QTest::addColumn<int>("named");
    QTest::addColumn<QString>("was");
    QTest::addColumn<QString>("call");
    QTest::addColumn<bool>("onePage");
    QTest::newRow("a call") << QStringLiteral("pseudocode-navigation.bin")
                            << 0x160 << QStringLiteral("function_22")
                            << QStringLiteral("  return %1();") << true;
    // A text of two pages is read a page at a time where the answer does not
    // carry its pages, as this worker's, which keeps no renders, does not:
    // the view shows the first page while the second is on its way, as one
    // that waited for the answer does.
    QTest::newRow("a few calls on two pages")
        << QStringLiteral("code-calls.bin") << 0x150
        << QStringLiteral("function_21") << QStringLiteral("  v0 ^= %1(v0);")
        << false;
    QTest::newRow("calls down two pages")
        << QStringLiteral("code-calls.bin") << 0x160
        << QStringLiteral("function_22") << QStringLiteral("  v0 += %1(v0);")
        << false;
  }

  void aRenameShowsBeforeTheWorkerAnswers() {
    // A rename leaves for the worker, and the view that shows names of the
    // address reads at once as its pages say the rename leaves it: its text
    // and its pixels, before the call that renames returns.  The answer is
    // read as any other and finds nothing to paint.  A name the worker
    // refuses is taken back; a read asked for meanwhile waits for the answer;
    // and a second rename behind one still with the worker is not read ahead.
    QFETCH(QString, fixture);
    QFETCH(int, named);
    QFETCH(QString, was);
    QFETCH(QString, call);
    QFETCH(bool, onePage);
    const Address renamed = Base + Address(named);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    auto *code = shownCode(bench, directory, fixture);
    QVERIFY(code);
    if (code->hasPrelude() && code->preludeFolded())
      code->setPreludeFolded(false);
    code->verticalScrollBar()->setValue(0);
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    QCoreApplication::processEvents();
    struct Paints : QObject {
      int count = 0;
      bool eventFilter(QObject *object, QEvent *event) override {
        if (event->type() == QEvent::Paint)
          ++count;
        return QObject::eventFilter(object, event);
      }
    } paints;
    code->viewport()->installEventFilter(&paints);
    const auto settled = [&](const QString &revision) {
      return QTest::qWaitFor(
          [&] {
            return bench.session.revision() != revision && code->complete() &&
                   !code->aheadOfTheWorker() &&
                   !bench.session.queries().hasPending();
          },
          OpenTimeoutMs);
    };
    // What an edit names by the cursor is the name the text spells there.
    const auto targetAt = [&](const QString &name) {
      code->setCursorLine(0);
      if (!code->findText(name + QLatin1Char('('), true))
        return QJsonObject();
      return code->renameTarget().value_or(QJsonObject());
    };
    QCOMPARE(targetAt(was).value("name").toString(), was);
    QCOMPARE(addressValue(targetAt(was).value("address")),
             std::optional<Address>(renamed));
    code->setCursorLine(0);
    QCoreApplication::processEvents();
    {
      QVERIFY(noCommandWaits(bench.session));
      const auto reads = code->readsAhead();
      const auto revision = bench.session.revision();
      paints.count = 0;
      bench.session.rename(renamed, QStringLiteral("shown_at_once"));
      // Before anything else happens: the text, whole, and its pixels.
      QVERIFY(code->aheadOfTheWorker());
      QCOMPARE(code->readsAhead(), reads + 1);
      QVERIFY(code->complete());
      QVERIFY(code->allText().contains(
          call.arg(QStringLiteral("shown_at_once")) + QLatin1Char('\n')));
      QVERIFY(!code->allText().contains(was + QLatin1Char('(')));
      QCOMPARE(paints.count, 1);
      QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
      const QString ahead = code->allText();
      const auto pages = CodeTextTestAccess::pages(*code);
      QVERIFY(settled(revision));
      QCOMPARE(code->allText(), ahead);
      // The worker's pages are those it read ahead, and none of its rows was
      // painted again.
      const auto taken = CodeTextTestAccess::pages(*code);
      QCOMPARE(taken.size(), pages.size());
      for (qsizetype page = 0; page < taken.size(); ++page)
        QCOMPARE(taken[page].value("text"), pages[page].value("text"));
      QCoreApplication::processEvents();
      if (onePage)
        QCOMPARE(paints.count, 1);
      QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
      const auto target = targetAt(QStringLiteral("shown_at_once"));
      QCOMPARE(target.value("name").toString(),
               QStringLiteral("shown_at_once"));
      QCOMPARE(addressValue(target.value("address")),
               std::optional<Address>(renamed));
      QCOMPARE(target.value("kind").toString(), QStringLiteral("address"));
    }
    // A name another address has is none the worker gives a second time,
    // which the view cannot know: it is taken back.
    {
      const auto revision = bench.session.revision();
      bench.session.rename(Base + 16, QStringLiteral("has_the_name"));
      QVERIFY(!code->aheadOfTheWorker());
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.revision() != revision &&
                                   code->complete() &&
                                   !bench.session.queries().hasPending(),
                               OpenTimeoutMs);
      const QString standing = code->allText();
      QVERIFY(noCommandWaits(bench.session));
      const auto reads = code->readsAhead();
      bench.session.rename(renamed, QStringLiteral("has_the_name"));
      QVERIFY(code->aheadOfTheWorker());
      QCOMPARE(code->readsAhead(), reads + 1);
      QVERIFY(
          code->allText().contains(call.arg(QStringLiteral("has_the_name"))));
      QTRY_VERIFY_WITH_TIMEOUT(!code->aheadOfTheWorker() &&
                                   !bench.session.queries().hasPending(),
                               OpenTimeoutMs);
      QVERIFY(code->complete());
      QCOMPARE(code->allText(), standing);
      QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
    }
    // A read asked for while the text is ahead waits for the answer: one
    // made before the worker took the rename would bring the old name back.
    {
      QVERIFY(noCommandWaits(bench.session));
      const auto revision = bench.session.revision();
      bench.session.rename(renamed, QStringLiteral("read_meanwhile"));
      QVERIFY(code->aheadOfTheWorker());
      emit bench.session.sourceRefined();
      QVERIFY(code->aheadOfTheWorker());
      QVERIFY(code->complete());
      QVERIFY(
          code->allText().contains(call.arg(QStringLiteral("read_meanwhile"))));
      QVERIFY(settled(revision));
      QVERIFY(
          code->allText().contains(call.arg(QStringLiteral("read_meanwhile"))));
    }
    // A name refused after such a read was asked for: taken back, and read.
    {
      QVERIFY(noCommandWaits(bench.session));
      const QString standing = code->allText();
      bench.session.rename(renamed, QStringLiteral("has_the_name"));
      QVERIFY(code->aheadOfTheWorker());
      const auto version = code->documentVersion();
      emit bench.session.sourceRefined();
      QCOMPARE(code->documentVersion(), version);
      QTRY_VERIFY_WITH_TIMEOUT(!code->aheadOfTheWorker() && code->complete() &&
                                   !bench.session.queries().hasPending(),
                               OpenTimeoutMs);
      QCOMPARE(code->allText(), standing);
      // Taken back, and then read as it was asked to be.
      QCOMPARE(code->documentVersion(), version + 2);
    }
    // Of two renames one behind the other the first is read ahead, the
    // second when its answer comes.
    {
      QVERIFY(noCommandWaits(bench.session));
      const auto reads = code->readsAhead();
      const auto revision = bench.session.revision();
      bench.session.rename(renamed, QStringLiteral("first_of_two"));
      bench.session.rename(Base + 0x140, QStringLiteral("second_of_two"));
      QCOMPARE(code->readsAhead(), reads + 1);
      QVERIFY(
          code->allText().contains(call.arg(QStringLiteral("first_of_two"))));
      QVERIFY(!code->allText().contains(QStringLiteral("second_of_two")));
      QVERIFY(settled(revision));
      QTRY_VERIFY_WITH_TIMEOUT(
          code->complete() &&
              code->allText().contains(QStringLiteral("second_of_two(")) &&
              !bench.session.queries().hasPending(),
          OpenTimeoutMs);
      QVERIFY(
          code->allText().contains(call.arg(QStringLiteral("first_of_two"))));
    }
    // A name the text spells already is not read ahead: the word may link
    // the address too once it is its name.  A name with a space is none, and
    // neither is one of the engine's own.
    for (const QString &name :
         {QStringLiteral("return"), QStringLiteral("no name"),
          QStringLiteral("sub_1234")}) {
      const auto reads = code->readsAhead();
      const QString standing = code->allText();
      bench.session.rename(renamed, name);
      QCOMPARE(code->readsAhead(), reads);
      QVERIFY(!code->aheadOfTheWorker());
      QCOMPARE(code->allText(), standing);
      QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                               OpenTimeoutMs);
    }
    // Each row painted ahead stood as the pages then made it.
    QCOMPARE(code->rowsShownTwice(), 0);
  }

  void whatOnlyTheWorkerKnowsOfARenameIsNotReadAhead() {
    // Data's name is the engine's text's too, which the worker reads again
    // for what else the name moves: the view waits for it, as it does for a
    // rename that leaves behind comments still to be committed.
    {
      QTemporaryDir directory;
      Workbench bench;
      LoadDialogAcceptor loadDialogs;
      auto *code =
          shownCode(bench, directory, QStringLiteral("pseudocode-global.bin"));
      QVERIFY(code);
      if (code->hasPrelude() && code->preludeFolded())
        code->setPreludeFolded(false);
      QVERIFY(code->allText().contains(QStringLiteral("return global_value;")));
      QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                               OpenTimeoutMs);
      const auto reads = code->readsAhead();
      const auto revision = bench.session.revision();
      const QString standing = code->allText();
      bench.session.rename(Base + 0x3000, QStringLiteral("named_data"));
      QCOMPARE(code->readsAhead(), reads);
      QVERIFY(!code->aheadOfTheWorker());
      QCOMPARE(code->allText(), standing);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.revision() != revision &&
                                   code->complete() &&
                                   !bench.session.queries().hasPending(),
                               OpenTimeoutMs);
      QTRY_VERIFY_WITH_TIMEOUT(
          code->allText().contains(QStringLiteral("return named_data;")),
          OpenTimeoutMs);
    }
    {
      QTemporaryDir directory;
      Workbench bench;
      LoadDialogAcceptor loadDialogs;
      auto *code = shownCode(bench, directory,
                             QStringLiteral("pseudocode-navigation.bin"));
      QVERIFY(code);
      QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                               OpenTimeoutMs);
      bench.session.setComment(Base + 16, QStringLiteral("still staged"));
      QTRY_VERIFY(bench.session.dirty());
      const auto reads = code->readsAhead();
      const QString standing = code->allText();
      bench.session.rename(Base + 0x160, QStringLiteral("behind_a_comment"));
      QCOMPARE(code->readsAhead(), reads);
      QCOMPARE(code->allText(), standing);
      QTRY_VERIFY_WITH_TIMEOUT(code->complete() &&
                                   code->allText().contains(QStringLiteral(
                                       "return behind_a_comment();")) &&
                                   !bench.session.queries().hasPending(),
                               OpenTimeoutMs);
    }
  }

  void aNameThatOpensACommentColorsWhatFollowsIt() {
    // A name is what the user gives, and the worker takes one that opens a
    // comment.  Read ahead, the lines after it are colored as the comment
    // they then are, as they are when the answer has come; and a cursor on a
    // bracket the name moves away from leaves no box where the bracket was.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    auto *code = shownCode(bench, directory, QStringLiteral("code-calls.bin"));
    QVERIFY(code);
    if (code->hasPrelude() && code->preludeFolded())
      code->setPreludeFolded(false);
    code->verticalScrollBar()->setValue(0);
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    QCoreApplication::processEvents();
    struct Paints : QObject {
      int count = 0;
      bool eventFilter(QObject *object, QEvent *event) override {
        if (event->type() == QEvent::Paint)
          ++count;
        return QObject::eventFilter(object, event);
      }
    } paints;
    code->viewport()->installEventFilter(&paints);
    const auto settled = [&](const QString &revision) {
      return QTest::qWaitFor(
          [&] {
            return bench.session.revision() != revision && code->complete() &&
                   !code->aheadOfTheWorker() &&
                   !bench.session.queries().hasPending();
          },
          OpenTimeoutMs);
    };
    // The cursor on the bracket that follows a name of a line of the first
    // page, which a longer name writes over.
    const QStringList before = code->allText().split(QLatin1Char('\n'));
    const int line = 14;
    QVERIFY(before.value(line).contains(QStringLiteral("function_21(v0)")));
    code->setCursorLine(line);
    const int bracket =
        int(before[line].indexOf(QStringLiteral("function_21("))) + 11;
    for (int i = 0; i < bracket; ++i)
      QTest::keyClick(code, Qt::Key_Right);
    QCOMPARE(code->cursorColumn(), bracket);
    QVERIFY(code->bracketPair().has_value());
    QCoreApplication::processEvents();
    {
      QVERIFY(noCommandWaits(bench.session));
      paints.count = 0;
      const auto revision = bench.session.revision();
      bench.session.rename(Base + 0x150,
                           QStringLiteral("a_name_that_reaches_far"));
      QVERIFY(code->aheadOfTheWorker());
      // One paint showed the row as it stands, the bracket's box gone.
      QCOMPARE(paints.count, 1);
      QVERIFY(!code->bracketPair().has_value());
      QVERIFY(settled(revision));
      QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
    }
    {
      QVERIFY(noCommandWaits(bench.session));
      const auto revision = bench.session.revision();
      bench.session.rename(Base + 0x160, QStringLiteral("opens/*"));
      QVERIFY(code->aheadOfTheWorker());
      QVERIFY(code->allText().contains(QStringLiteral("  v0 += opens/*(v0);")));
      QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
      QVERIFY(settled(revision));
      QVERIFY(code->allText().contains(QStringLiteral("  v0 += opens/*(v0);")));
      QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
    }
    // And one that closes it again.
    {
      QVERIFY(noCommandWaits(bench.session));
      const auto revision = bench.session.revision();
      bench.session.rename(Base + 0x160, QStringLiteral("closes"));
      QVERIFY(code->aheadOfTheWorker());
      QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
      QVERIFY(settled(revision));
      QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
    }
    // A cursor past the end of a line that grows shorter stands at its end
    // in the row painted ahead already.
    {
      code->setCursorLine(3);
      QTest::keyClick(code, Qt::Key_End);
      QVERIFY(noCommandWaits(bench.session));
      const auto revision = bench.session.revision();
      bench.session.rename(Base + 0x160, QStringLiteral("zq"));
      QVERIFY(code->aheadOfTheWorker());
      QVERIFY(settled(revision));
      QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
      QCOMPARE(code->rowsShownTwice(), 0);
    }
    // A block folded over its lines shows its header with a summary of
    // them.  The header holds the name: it is no line of code to paint
    // ahead, and the pages make it.
    {
      const QStringList lines = code->allText().split(QLatin1Char('\n'));
      const int header = int(lines.indexOf(QStringLiteral("  if (zq(v0)) {")));
      QVERIFY(header > 0 && header < 30);
      code->setCursorLine(header);
      const int count = code->lineCount();
      QVERIFY(code->setCurrentBlockFolded(true));
      QCOMPARE(code->lineCount(), count - 2);
      QCoreApplication::processEvents();
      QVERIFY(noCommandWaits(bench.session));
      const auto revision = bench.session.revision();
      bench.session.rename(Base + 0x160, QStringLiteral("under_a_header"));
      QVERIFY(code->aheadOfTheWorker());
      QVERIFY(CodeTextTestAccess::shownLines(*code).value(header).startsWith(
          QStringLiteral("  if (under_a_header(v0)) {")));
      QVERIFY(settled(revision));
      QCOMPARE(code->lineCount(), count - 2);
      QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
    }
    QCOMPARE(code->rowsShownTwice(), 0);
  }

  void aNameOfTheSourcesLanguageIsColoredAsTheNewNameIs_data() {
    QTest::addColumn<QString>("fixture");
    QTest::addColumn<QString>("call");
    QTest::newRow("rust") << QStringLiteral("pseudocode-rust.bin")
                          << QStringLiteral("        v0 = %1(1);");
    QTest::newRow("go") << QStringLiteral("pseudocode-go.bin")
                        << QStringLiteral("    v0 = %1(1)");
  }

  void aNameOfTheSourcesLanguageIsColoredAsTheNewNameIs() {
    // A function the source names in its own language, `core::fmt::write`,
    // is a name the text is colored by.  Its new name is one too: the rows
    // painted ahead are colored by the names as the rename leaves them, as
    // the pages then color them, and none is painted again.
    QFETCH(QString, fixture);
    QFETCH(QString, call);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    auto *code = shownCode(bench, directory, fixture);
    QVERIFY(code);
    QVERIFY(code->allText().contains(
        call.arg(QStringLiteral("core::fmt::write")) + QLatin1Char('\n')));
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    const auto colored = [&](const QString &name) {
      const QStringList lines = code->allText().split(QLatin1Char('\n'));
      const int line = int(lines.indexOf(call.arg(name)));
      if (line < 0)
        return false;
      const auto named =
          code->sourceNameAt(line, int(lines[line].indexOf(name)));
      return named && named->first == name &&
             named->second.address == std::optional<Address>(Base + 0x160);
    };
    QVERIFY(colored(QStringLiteral("core::fmt::write")));
    for (const QString &name :
         {QStringLiteral("named::by::the::user"), QStringLiteral("n"),
          QStringLiteral("a_plain_name")}) {
      // A name of one character the text holds is not read ahead.
      const bool reads = name.size() > 1;
      QVERIFY(noCommandWaits(bench.session));
      const auto ahead = code->readsAhead();
      const auto revision = bench.session.revision();
      bench.session.rename(Base + 0x160, name);
      QCOMPARE(code->readsAhead(), ahead + (reads ? 1 : 0));
      if (reads) {
        QVERIFY(code->allText().contains(call.arg(name) + QLatin1Char('\n')));
        QVERIFY(colored(name));
      }
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.revision() != revision &&
                                   code->complete() &&
                                   !code->aheadOfTheWorker() &&
                                   !bench.session.queries().hasPending(),
                               OpenTimeoutMs);
      QVERIFY(code->allText().contains(call.arg(name) + QLatin1Char('\n')));
      QVERIFY(colored(name));
      QCOMPARE(code->rowsShownTwice(), 0);
    }
  }

  void aTextReadAheadEndsAsOneThatWaited() {
    // Reading ahead changes when the rows are painted and nothing else: after
    // the answer the view stands as one that waited for it, its text, its
    // cursor and selection, where it is scrolled to and what it folds.
    const auto states = [&](bool ahead) {
      QList<QStringList> written;
      QTemporaryDir directory;
      Workbench bench;
      LoadDialogAcceptor loadDialogs;
      auto *code =
          shownCode(bench, directory, QStringLiteral("code-calls.bin"));
      if (!code)
        return written;
      CodeTextTestAccess::setReadsAhead(*code, ahead);
      if (code->hasPrelude() && code->preludeFolded())
        code->setPreludeFolded(false);
      const auto write = [&] {
        written.append(
            {code->allText(), QString::number(code->cursorLine()),
             QString::number(code->cursorColumn()), code->selectedText(),
             QString::number(code->verticalScrollBar()->value()),
             QString::number(code->horizontalScrollBar()->value()),
             QString::number(code->lineCount()), code->status(),
             QString::number(code->anyFolded()),
             QString::number(CodeTextTestAccess::firstMiscolored(*code))});
      };
      const auto renamed = [&](Address address, const QString &name) {
        if (!noCommandWaits(bench.session))
          return false;
        const auto revision = bench.session.revision();
        const auto reads = code->readsAhead();
        bench.session.rename(address, name);
        if (code->readsAhead() != reads + (ahead ? 1 : 0))
          return false;
        return QTest::qWaitFor(
            [&] {
              return bench.session.revision() != revision && code->complete() &&
                     !code->aheadOfTheWorker() &&
                     !bench.session.queries().hasPending();
            },
            OpenTimeoutMs);
      };
      // The cursor after both names of a line, some of the line selected.
      code->setCursorLine(3);
      QTest::keyClick(code, Qt::Key_End);
      for (int i = 0; i < 9; ++i)
        QTest::keyClick(code, Qt::Key_Left, Qt::ShiftModifier);
      if (!renamed(Base + 0x160, QStringLiteral("a_name_longer_than_it_was")))
        return written;
      write();
      // Scrolled down the first page, the cursor on a line of the second.
      code->setCursorLine(290);
      code->verticalScrollBar()->setValue(40);
      if (!renamed(Base + 0x160, QStringLiteral("nm")))
        return written;
      write();
      // With the library operation folded.
      code->setFolded(true);
      if (!code->anyFolded() ||
          !renamed(Base + 0x150, QStringLiteral("under_a_fold")))
        return written;
      write();
      // The function's own name, from the end of the text.
      code->verticalScrollBar()->setValue(code->verticalScrollBar()->maximum());
      if (!renamed(Base + 0x140, QStringLiteral("itself")))
        return written;
      write();
      // After a local's new name, which changes names alone: the text is
      // then read with its pages together and the cursor follows its word,
      // which is not how a function's name is read, ahead or not.
      code->setFolded(false);
      QJsonObject local;
      for (const auto &page : CodeTextTestAccess::pages(*code))
        for (const auto &value : page.value("code_names").toArray())
          if (const auto name = value.toObject();
              local.isEmpty() && name.value("kind") == "local" &&
              name.value("original") == "v0")
            local = name;
      if (local.isEmpty())
        return written;
      const auto revision = bench.session.revision();
      bench.session.editCode({{"address", hexAddress(Base + 0x140)},
                              {"representation", "source"},
                              {"source_options", code->sourceOptions()},
                              {"kind", "name"},
                              {"original", local.value("original")},
                              {"identity", local.value("identity")},
                              {"name", "counted"}},
                             bench.session.epoch());
      if (!QTest::qWaitFor(
              [&] {
                return bench.session.revision() != revision &&
                       code->complete() &&
                       code->allText().contains(QStringLiteral("counted +=")) &&
                       !bench.session.queries().hasPending();
              },
              OpenTimeoutMs) ||
          !bench.session.queries().localNamesOnly())
        return written;
      code->setCursorLine(3);
      QTest::keyClick(code, Qt::Key_End);
      for (int i = 0; i < 4; ++i)
        QTest::keyClick(code, Qt::Key_Left);
      if (!renamed(Base + 0x160, QStringLiteral("after_a_local")))
        return written;
      write();
      if (code->rowsShownTwice())
        written.clear();
      return written;
    };
    const auto waited = states(false);
    QCOMPARE(waited.size(), 5);
    const auto ahead = states(true);
    QCOMPARE(ahead.size(), 5);
    for (qsizetype at = 0; at < waited.size(); ++at)
      QCOMPARE(ahead[at], waited[at]);
    QVERIFY(waited[0][0].contains(
        QStringLiteral("a_name_longer_than_it_was(v0); /*")));
    QVERIFY(
        waited[3][0].contains(QStringLiteral("int32_t itself(int32_t v0)")));
  }

  void anEditsTargetSaysHowTheTextSpellsIt() {
    // What an edit names by the cursor is what the page links there with the
    // name as the text spells it: the name a rename offers to change.  A
    // function's is its image address, a local's what the engine calls it.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    auto *code = shownCode(bench, directory,
                           QStringLiteral("pseudocode-navigation.bin"));
    QVERIFY(code);
    if (code->hasPrelude() && code->preludeFolded())
      code->setPreludeFolded(false);
    // The cursor inside the name, on the first line that spells it.
    const auto targetAt = [&](const QString &name) {
      const QStringList lines = code->allText().split(QLatin1Char('\n'));
      for (int line = 0; line < lines.size(); ++line)
        if (const int column = int(lines[line].indexOf(name)); column >= 0) {
          code->setCursorLine(line);
          for (int i = 0; i <= column; ++i)
            QTest::keyClick(code, Qt::Key_Right);
          return code->renameTarget().value_or(QJsonObject());
        }
      return QJsonObject();
    };
    const auto called = targetAt(QStringLiteral("function_22"));
    QCOMPARE(called.value("name").toString(), QStringLiteral("function_22"));
    QCOMPARE(called.value("kind").toString(), QStringLiteral("address"));
    QCOMPARE(addressValue(called.value("address")),
             std::optional<Address>(Base + 0x160));
    QCOMPARE(called.value("original").toString(),
             QStringLiteral("function_22"));
    QVERIFY(called.contains("begin_byte") && called.contains("end_byte"));
    const auto defined = targetAt(QStringLiteral("function_20"));
    QCOMPARE(defined.value("name").toString(), QStringLiteral("function_20"));
    QCOMPARE(addressValue(defined.value("address")),
             std::optional<Address>(Base + 0x140));
    // A name the user gave reads so in the target, under the name the engine
    // has for it.
    const auto revision = bench.session.revision();
    bench.session.rename(Base + 0x160, QStringLiteral("named_by_the_user"));
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.session.revision() != revision && code->complete() &&
            code->allText().contains(QStringLiteral("named_by_the_user(")) &&
            !bench.session.queries().hasPending(),
        OpenTimeoutMs);
    const auto renamed = targetAt(QStringLiteral("named_by_the_user"));
    QCOMPARE(renamed.value("name").toString(),
             QStringLiteral("named_by_the_user"));
    QCOMPARE(renamed.value("original").toString(),
             QStringLiteral("function_22"));
    QCOMPARE(addressValue(renamed.value("address")),
             std::optional<Address>(Base + 0x160));
  }

  void aChangePaintsTheRowsItReachesAndNoOther() {
    // The code view paints again the rows whose painting a change reaches,
    // and leaves the others as the window keeps them.  After each kind of
    // change, what the window keeps of the view is what painting all of the
    // view gives; and the changes that reach few rows paint few.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    auto *code =
        shownCode(bench, directory, QStringLiteral("local-references.bin"));
    QVERIFY(code);
    auto *assembly = bench.window->disassembly();
    auto *viewport = code->viewport();
    const int rowHeight = code->cursorViewportRect().height();
    QVERIFY(rowHeight > 0);
    QVERIFY(viewport->height() > 20 * rowHeight);
    RowsOfAView rows(viewport, rowHeight,
                     [&] { return CodeTextTestAccess::pixelsAsked(*code); });
    if (!rows.pictures())
      QSKIP("The window keeps no picture that can be looked at");
    const int Every = RowsOfAView::Every, Some = RowsOfAView::Some;
    const auto keys = [&](Qt::Key key, int count,
                          Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
      for (int at = 0; at < count; ++at)
        QTest::keyClick(code, key, modifiers);
    };
    // The cursor's line, and the one it leaves.
    rows.change(QStringLiteral("a line down"), 6,
                [&] { keys(Qt::Key_Down, 1); });
    rows.change(QStringLiteral("a selection in a line"), 6,
                [&] { keys(Qt::Key_Right, 4, Qt::ShiftModifier); });
    rows.change(QStringLiteral("a selection over lines"), 6,
                [&] { keys(Qt::Key_Down, 2, Qt::ShiftModifier); });
    rows.change(QStringLiteral("no selection"), 8,
                [&] { keys(Qt::Key_Left, 1); });
    // A word under the cursor is highlighted wherever it stands.
    rows.change(QStringLiteral("a found text"), 12, [&] {
      code->setCursorLine(0);
      QVERIFY(code->findText(QStringLiteral("v7 = 0"), true));
    });
    rows.change(QStringLiteral("a word under the cursor"), 12,
                [&] { keys(Qt::Key_Right, 1); });
    QCOMPARE(code->cursorWord(), QStringLiteral("v7"));
    // A locked word keeps its color in the rows that spell it.
    auto &locks = bench.session.highlightLocks();
    rows.change(QStringLiteral("a locked word"), 4,
                [&] { locks.toggle(QStringLiteral("v70")); });
    rows.change(QStringLiteral("no locked word"), 4,
                [&] { locks.toggle(QStringLiteral("v70")); });
    // A search marks its matches in place of the other highlights.
    rows.change(QStringLiteral("a search"), Some, [&] {
      code->setSearchHighlight({QStringLiteral("e"), Qt::CaseInsensitive});
    });
    rows.change(QStringLiteral("no search"), Some,
                [&] { code->setSearchHighlight({}); });
    // A fold takes rows away, and gives them back.
    if (code->hasPrelude()) {
      const bool folded = code->preludeFolded();
      rows.change(QStringLiteral("the prelude folded or opened"), Every,
                  [&] { code->setPreludeFolded(!folded); });
      rows.change(QStringLiteral("the prelude as it was"), Every,
                  [&] { code->setPreludeFolded(folded); });
    }
    // The text cursor shows with the focus.
    rows.change(QStringLiteral("the focus leaves"), 1, [&] {
      assembly->focusContent();
      QTRY_VERIFY(!code->hasFocus());
    });
    rows.change(QStringLiteral("the focus comes back"), 1, [&] {
      code->setFocus();
      QTRY_VERIFY(code->hasFocus());
    });
    // A change no code of the view's makes, and so none says: the view finds
    // it as it paints anything, and paints the rows it reaches next.
    rows.change(QStringLiteral("a highlight no one spoke of"), 12, [&] {
      CodeTextTestAccess::highlightUnsaid(*code, QStringLiteral("v70"));
      viewport->update(QRect(0, viewport->height() - 1, 1, 1));
    });
    // Every row shows another line as the text scrolls, and every row is
    // colored anew by another style.
    rows.change(QStringLiteral("three lines scrolled"), Every, [&] {
      code->verticalScrollBar()->setValue(code->verticalScrollBar()->value() +
                                          3);
    });
    rows.change(QStringLiteral("another style"), Every,
                [&] { emit Theme::instance().changed(); });
    rows.change(QStringLiteral("all selected"), Every,
                [&] { code->selectAll(); });
    rows.change(QStringLiteral("none selected"), Every,
                [&] { keys(Qt::Key_Up, 1); });
    rows.change(QStringLiteral("a line up"), 6, [&] { keys(Qt::Key_Up, 1); });
    QVERIFY2(rows.wrong.isEmpty(),
             qPrintable(rows.wrong.join(QStringLiteral("; "))));
    // Through the folds each line is colored as one read afresh.
    QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
    // Each of those paints was also compared with the view painted afresh,
    // where the screen's scale is whole (PaintCheck, cleanup).
    if (viewport->devicePixelRatioF() == 1)
      QVERIFY(PaintCheck::checks() > 0);
  }

  void aBracketsPartnerIsPaintedAgainInItsOwnRow() {
    // The bracket under the cursor and its partner stand boxed: the
    // partner's row, lines away, is painted again for its box alone.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    auto *code =
        shownCode(bench, directory, QStringLiteral("code-brackets.bin"));
    QVERIFY(code);
    RowsOfAView rows(code->viewport(), code->cursorViewportRect().height(),
                     [&] { return CodeTextTestAccess::pixelsAsked(*code); });
    if (!rows.pictures())
      QSKIP("The window keeps no picture that can be looked at");
    // After the brace that opens the block, where no bracket is.
    code->setCursorLine(0);
    QVERIFY(code->findText(QStringLiteral("if (v0) {"), true));
    QTest::keyClick(code, Qt::Key_End);
    RowsOfAView::settle();
    QVERIFY(!code->bracketPair());
    const int line = code->cursorLine();
    rows.change(QStringLiteral("onto a brace"), 2,
                [&] { QTest::keyClick(code, Qt::Key_Left); });
    const auto pair = code->bracketPair();
    QVERIFY(pair);
    QCOMPARE(pair->line, line);
    QCOMPARE(pair->partnerLine, line + 2);
    rows.change(QStringLiteral("off the brace"), 2,
                [&] { QTest::keyClick(code, Qt::Key_Right); });
    QVERIFY(!code->bracketPair());
    QVERIFY2(rows.wrong.isEmpty(),
             qPrintable(rows.wrong.join(QStringLiteral("; "))));
  }

  void aRowIsPaintedAgainForItsNumberItsMarkOrItsPlaceAlone() {
    // Lines that read the same.  Scrolled by one, each row shows the same
    // text under another number; a row an instruction's other row marks is
    // tinted without a letter of it changing; and scrolled sideways, every
    // row keeps all but where its text begins.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    auto *code =
        shownCode(bench, directory, QStringLiteral("code-repeats.bin"));
    QVERIFY(code);
    auto *viewport = code->viewport();
    const int rowHeight = code->cursorViewportRect().height();
    RowsOfAView rows(viewport, rowHeight,
                     [&] { return CodeTextTestAccess::pixelsAsked(*code); });
    if (!rows.pictures())
      QSKIP("The window keeps no picture that can be looked at");
    const int Every = RowsOfAView::Every;
    const QStringList lines = code->allText().split(QLatin1Char('\n'));
    QCOMPARE(lines.value(12), lines.value(13));
    // Two rows map to one instruction: the cursor goes to the first, and
    // the other is marked.  Another instruction's row takes the cursor and
    // the mark goes: the row that was marked changes in nothing else.
    rows.change(QStringLiteral("a marked row"), 4,
                [&] { code->revealAddress(Base + 0x140 + 2); });
    const int first = code->cursorLine();
    rows.change(QStringLiteral("no marked row"), 4,
                [&] { code->revealAddress(Base + 0x140 + 6); });
    QCOMPARE(code->cursorLine(), first - 1);
    auto *down = code->verticalScrollBar();
    QVERIFY(down->maximum() > 20);
    // The cursor's line, the one row that is not as the others, out of sight.
    rows.change(QStringLiteral("to rows that read the same"), Every,
                [&] { down->setValue(10); });
    // Scrolled by a line, each row shows the text it showed under the number
    // after its own, and is painted again for the number alone.
    const QImage before = windowPixels(viewport);
    rows.change(QStringLiteral("one line scrolled"), Every,
                [&] { down->setValue(11); });
    QVERIFY(windowPixels(viewport) != before);
    // So it is where a page read again puts the view back on its line
    // without a word from the scroll bar.
    rows.change(QStringLiteral("another line at the top"), Every, [&] {
      const QSignalBlocker quiet(down);
      down->setValue(12);
      CodeTextTestAccess::changed(*code);
    });
    // The first lines again, one of which reaches beyond the view.
    rows.change(QStringLiteral("back to the top"), Every,
                [&] { down->setValue(0); });
    auto *across = code->horizontalScrollBar();
    QVERIFY(across->maximum() > 40);
    rows.change(QStringLiteral("scrolled sideways"), Every,
                [&] { across->setValue(40); });
    rows.change(QStringLiteral("scrolled back"), Every,
                [&] { across->setValue(0); });
    QVERIFY2(rows.wrong.isEmpty(),
             qPrintable(rows.wrong.join(QStringLiteral("; "))));
  }

  void aTextOfTwoPagesReadAgainKeepsWhatItsLinesTook() {
    // A text of two pages with nothing folded shows its first page's lines
    // while the second is on its way.  Read again, each line takes a row's
    // instructions once, and is colored as one read afresh: through a comment
    // over lines, and where a fold moves a line of the comment to the place
    // of a line of code that reads the same.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    auto *code =
        shownCode(bench, directory, QStringLiteral("code-repeats.bin"));
    QVERIFY(code);
    QVERIFY(code->lineCount() > 300);
    QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
    if (code->hasPrelude() && code->preludeFolded())
      code->setPreludeFolded(false);
    QVERIFY(!code->anyFolded());
    const auto readAgain = [&] {
      const auto spans = code->spansKept();
      emit bench.session.revisionChanged();
      QTRY_VERIFY_WITH_TIMEOUT(code->complete() &&
                                   !bench.session.queries().hasPending(),
                               OpenTimeoutMs);
      // Every line read as it did: none was colored from its text again.
      QCOMPARE(code->spansKept(), spans + code->lineCount());
      QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
    };
    readAgain();
    // The second page's lines came after the first page's had their rows.
    code->revealAddress(Base + 0x140 + 6);
    QCOMPARE(code->currentAddresses(), QVector<Address>{Base + 0x140 + 6});
    code->revealAddress(Base + 0x140 + 2);
    QCOMPARE(code->currentAddresses(), QVector<Address>{Base + 0x140 + 2});
    // A block folded two lines away above the comment: the line the comment
    // holds comes to where a line of code read the same.
    code->setCursorLine(0);
    QVERIFY(code->findText(QStringLiteral("if (v0) {"), true));
    const int lines = code->lineCount();
    QVERIFY(code->setCurrentBlockFolded(true));
    QCOMPARE(code->lineCount(), lines - 2);
    QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
    // Read again with the block folded.  The lines shown have layouts,
    // which the first page's lines take while the second is on its way and
    // give back to the lines of the whole text, folded: each is taken twice.
    code->verticalScrollBar()->setValue(0);
    QVERIFY(!code->viewport()->grab().isNull());
    const int shown =
        std::min(code->lineCount(), code->viewport()->height() /
                                        code->cursorViewportRect().height());
    QVERIFY(shown > 10);
    const auto layouts = code->layoutsKept();
    emit bench.session.revisionChanged();
    QTRY_VERIFY_WITH_TIMEOUT(code->complete() &&
                                 !bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    QCOMPARE(code->lineCount(), lines - 2);
    QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
    QVERIFY2(code->layoutsKept() - layouts >= quint64(2 * shown),
             qPrintable(QStringLiteral("%1 of %2")
                            .arg(code->layoutsKept() - layouts)
                            .arg(2 * shown)));
    // And opened again.
    QVERIFY(code->setCurrentBlockFolded(false));
    QCOMPARE(code->lineCount(), lines);
    QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
    readAgain();
    code->revealAddress(Base + 0x140 + 2);
    QCOMPARE(code->currentAddresses(), QVector<Address>{Base + 0x140 + 2});
    // A source name colors the lines that spell it, and a language the words
    // it reads as its own: a line colored among source names, or in another
    // language, lends its spans to none that is not colored so, and takes
    // none.  Colored again as they are, all take theirs.
    const auto colorAgain = [&](const QString &name, const QString &language,
                                bool taken) {
      const auto spans = code->spansKept();
      CodeTextTestAccess::colorAgain(*code, name, language);
      QCOMPARE(code->lineCount(), lines);
      QCOMPARE(code->spansKept(), spans + (taken ? lines : 0));
      QCOMPARE(CodeTextTestAccess::firstMiscolored(*code), -1);
    };
    colorAgain(QStringLiteral("v0"), QStringLiteral("c"), false);
    colorAgain(QStringLiteral("v0"), QStringLiteral("c"), false);
    colorAgain({}, QStringLiteral("c"), false);
    colorAgain({}, QStringLiteral("c"), true);
    colorAgain({}, QStringLiteral("rust"), false);
    colorAgain({}, QStringLiteral("rust"), true);
    colorAgain({}, QStringLiteral("c"), false);
  }

  void aPageAReplicaGaveReadsFromTheReplicaAfterANote() {
    QTemporaryDir directory;
    const auto path = writeFixture(
        directory,
        QStringLiteral("summaries-ready-render-store-source-cache.bin"));
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(path);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QObject reader;
    const auto read = [&](const QJsonObject &function) {
      QJsonObject payload;
      session.analysisQueries(function, &reader)
          .subscribe({"decompile", function}, &reader,
                     [&](const QJsonObject &response) {
                       payload = response.value("payload").toObject();
                     });
      (void)QTest::qWaitFor([&] { return !payload.isEmpty(); }, OpenTimeoutMs);
      return payload;
    };
    const QJsonObject function{{"address", hexAddress(Base + 32)},
                               {"representation", "source"},
                               {"offset", 0},
                               {"limit", 4}};
    // No session rendered ahead: the owner keeps none of it, and a replica
    // gives the page.
    const auto given = read(function);
    QVERIFY(!given.value("etag").toString().isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(session.analysisReplicaReady(), OpenTimeoutMs);
    // A note on it: the replica takes the note and reads the page again,
    // without asking the owner first, which would give a document of its own
    // whole or none.
    const auto asked = session.analysisOwnerReads();
    const auto revision = session.revision();
    session.setComment(Base + 32, QStringLiteral("read from the replica"));
    QTRY_VERIFY_WITH_TIMEOUT(session.revision() != revision, OpenTimeoutMs);
    const auto again = read(function);
    QVERIFY(again.value("text").toString().contains(
        QStringLiteral("read from the replica")));
    QCOMPARE(session.analysisOwnerReads(), asked);
  }

  void analysisReplicaReadsAFunctionAnEditIsAboutToChange() {
    // Without the job the engine's pages are this read's and the next one's.
    const auto forget = qScopeGuard(
        [] { QSettings().remove(settings::SymbolicSimplification); });
    SourceDefaults::instance().setSymbolic(true);
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(writeFixture(
        directory,
        QStringLiteral("summaries-ready-render-store-source-cache.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    session.prepareFunctionRead(Base);
    QTRY_VERIFY_WITH_TIMEOUT(session.analysisReplicaReady(), OpenTimeoutMs);
    QObject owner;
    int pages = 0;
    const QJsonObject function{{"address", hexAddress(Base)},
                               {"representation", "c"}};
    session.analysisQueries(function, &owner)
        .subscribe({"decompile", function}, &owner,
                   [&](const QJsonObject &response) {
                     pages = response.value("payload")
                                 .toObject()
                                 .value("fixture_pages")
                                 .toInt(-1);
                   });
    QTRY_COMPARE_WITH_TIMEOUT(pages, 2, OpenTimeoutMs);
  }

  void preparedReadsRunOneAtATime() {
    // The pages the engine writes count the functions it prepared.
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(writeFixture(
        directory,
        QStringLiteral("summaries-ready-render-store-source-cache.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    session.prepareFunctionRead(Base);
    QTRY_VERIFY_WITH_TIMEOUT(session.analysisReplicaReady(), OpenTimeoutMs);
    QObject owner;
    const auto prepared = [&](quint64 address) {
      qint64 count = -1;
      const QJsonObject function{{"address", hexAddress(address)},
                                 {"representation", "c"}};
      session.analysisQueries(function, &owner)
          .subscribe({"decompile", function}, &owner,
                     [&](const QJsonObject &response) {
                       count = response.value("payload")
                                   .toObject()
                                   .value("fixture_prepares")
                                   .toInteger(-1);
                     });
      return QTest::qWaitFor([&] { return count >= 0; }, OpenTimeoutMs) ? count
                                                                        : -1;
    };
    const auto before = prepared(Base + 0x40);
    QVERIFY(before > 0);
    // Reads asked one after another, as a dialog asks them while the user
    // types: the replica runs the first and, once that is done, only the last.
    session.prepareFunctionRead(Base + 0x50);
    session.prepareFunctionRead(Base + 0x60);
    session.prepareFunctionRead(Base + 0x70);
    QTest::qWait(1000);
    QCOMPARE(prepared(Base + 0x80), before + 3);
  }

  void analysisReplicaRendersNothingAheadForViewsOpeningUnderOptions() {
    // Such views read none of the job's renders.
    const auto forget = qScopeGuard(
        [] { QSettings().remove(settings::SymbolicSimplification); });
    SourceDefaults::instance().setSymbolic(true);
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    QSignalSpy refined(&session, &Session::sourceRefined);
    session.open(
        writeFixture(directory, QStringLiteral("summaries-ready.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QObject owner;
    const QJsonObject payload{{"address", hexAddress(Base)},
                              {"representation", "source"}};
    bool done = false;
    session.analysisQueries(payload, &owner)
        .subscribe({"decompile", payload}, &owner,
                   [&](const QJsonObject &response) {
                     done = response.value("status") == QLatin1String("ok");
                   });
    QTRY_VERIFY_WITH_TIMEOUT(done, OpenTimeoutMs);
    // Heartbeats report the job from its start, well before the summaries end.
    QTRY_COMPARE_WITH_TIMEOUT(refined.count(), 1, NativeOpenTimeoutMs);
    QVERIFY(session.analysisRenderAheadState().isEmpty());
  }

  void analysisReplicaRendersNothingAheadWithoutIdleAnalysis() {
    // Analysis > Enabled turned off asks for no idle-time work on the file.
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    QSignalSpy refined(&session, &Session::sourceRefined);
    LoadOptions options;
    options.analysis = false;
    session.open(writeFixture(directory, QStringLiteral("summaries-ready.bin")),
                 options);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QObject owner;
    const QJsonObject payload{{"address", hexAddress(Base)},
                              {"representation", "source"}};
    bool done = false;
    session.analysisQueries(payload, &owner)
        .subscribe({"decompile", payload}, &owner,
                   [&](const QJsonObject &response) {
                     done = response.value("status") == QLatin1String("ok");
                   });
    QTRY_VERIFY_WITH_TIMEOUT(done, OpenTimeoutMs);
    // Heartbeats report the job from its start, well before the summaries end.
    QTRY_COMPARE_WITH_TIMEOUT(refined.count(), 1, NativeOpenTimeoutMs);
    QVERIFY(session.analysisRenderAheadState().isEmpty());
  }

  void analysisReplicaRendersNothingAheadOnceThatEndedOne() {
    // The fixture ends the worker when it prepares the second function, which
    // only the job asks for here.  The replica that replaces it answers reads
    // and does not render ahead, which would end it the same way.
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(writeFixture(
        directory,
        QStringLiteral("summaries-ready-render-crash-source-cache.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QObject owner;
    QString status;
    const auto read = [&](quint64 address) {
      status.clear();
      const QJsonObject function{{"address", hexAddress(address)},
                                 {"representation", "source"}};
      session.analysisQueries(function, &owner)
          .subscribe({"decompile", function}, &owner,
                     [&](const QJsonObject &response) {
                       status = response.value("status").toString();
                     });
      QTRY_VERIFY_WITH_TIMEOUT(!status.isEmpty(), OpenTimeoutMs);
    };
    read(Base);
    QCOMPARE(status, QStringLiteral("ok"));
    QTRY_COMPARE_WITH_TIMEOUT(session.analysisRenderAheadState(),
                              QStringLiteral("pending"), NativeOpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(session.analysisRenderAheadState().isEmpty(),
                             NativeOpenTimeoutMs);
    // Another function, which no cached reply answers, starts a new replica.
    read(Base + 32);
    QCOMPARE(status, QStringLiteral("ok"));
    // A replica asked to render ahead reports the job from its first
    // heartbeats, until the render that ends it: watch for as long as that
    // takes, not only at the end.
    QElapsedTimer watched;
    watched.start();
    while (watched.elapsed() < 12000) {
      QVERIFY(session.analysisRenderAheadState().isEmpty());
      QTest::qWait(50);
    }
    read(Base + 48);
    QCOMPARE(status, QStringLiteral("ok"));
  }

  void prefetchedSourceAndForegroundUseTheSameAnalysisReplica() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(
        writeFixture(directory, QStringLiteral("pseudocode-parallel.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    AnalysisPool pool(session.queries(), QString::fromLocal8Bit(TEST_WORKER));
    QStringList diagnostics;
    connect(&pool, &AnalysisPool::diagnostic, this,
            [&](const QString &text) { diagnostics.append(text); });
    // A disassembly jump only borrows a worker already serving the project.
    pool.prefetchSource(Base, /*listedOnly=*/true);
    QVERIFY(!pool.replicaStarted());
    QVERIFY(!pool.externalQueries().hasPending());
    pool.prefetchSource(Base);
    QTRY_VERIFY_WITH_TIMEOUT(
        diagnostics.join('\n').contains("fixture parallel decompile " +
                                        hexAddress(Base) + " started"),
        OpenTimeoutMs);
    QObject owner;
    const QJsonObject payload{{"address", hexAddress(Base + 32)},
                              {"representation", "source"}};
    auto &replica = pool.queries(payload, &owner);
    QCOMPARE(&replica, &pool.externalQueries());
    bool done = false;
    replica.subscribe({"decompile", payload}, &owner,
                      [&](const QJsonObject &response) {
                        done = response.value("status") == QLatin1String("ok");
                      });
    QTRY_VERIFY_WITH_TIMEOUT(done, OpenTimeoutMs);
    const auto preparations = diagnostics.size();
    const QJsonObject cached{{"address", hexAddress(Base)},
                             {"representation", "source"},
                             {"source_options", QJsonObject{}},
                             {"offset", 0},
                             {"limit", 1}};
    done = false;
    pool.queries(cached, &owner)
        .subscribe({"decompile", cached}, &owner,
                   [&](const QJsonObject &response) {
                     done = response.value("status") == QLatin1String("ok") &&
                            !response.value("payload")
                                 .toObject()
                                 .value("text")
                                 .toString()
                                 .isEmpty();
                   });
    QTRY_VERIFY_WITH_TIMEOUT(done, OpenTimeoutMs);
    QCOMPARE(diagnostics.size(), preparations);
  }

  void largeImageViewsShareOnePreparedReplica() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(
        writeFixture(directory, QStringLiteral("pseudocode-parallel.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    AnalysisPool pool(session.queries(), QString::fromLocal8Bit(TEST_WORKER));
    pool.setSingleReplica(true);
    QObject first, second;
    const QJsonObject a{{"address", hexAddress(Base)},
                        {"representation", "source"}};
    const QJsonObject b{{"address", hexAddress(Base + 32)},
                        {"representation", "source"}};
    auto &lane = pool.queries(a, &first);
    int completed = 0;
    const auto done = [&](const QJsonObject &response) {
      QCOMPARE(response.value("status").toString(), QStringLiteral("ok"));
      ++completed;
    };
    lane.subscribe({"decompile", a}, &first, done);
    QCOMPARE(&pool.queries(b, &second), &lane);
    lane.subscribe({"decompile", b}, &second, done);
    // Browsing still uses the independent writable owner while both source
    // views share a single image and DWARF inventory.
    bool browsed = false;
    session.read("functions", {{"limit", 1}}, this,
                 [&](const QJsonObject &) { browsed = true; });
    QTRY_VERIFY_WITH_TIMEOUT(browsed, OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(completed, 2, OpenTimeoutMs);
    QCOMPARE(&pool.queries(a, &first), &lane);
    lane.subscribe({"decompile", a}, &first, done);
    QTRY_COMPARE_WITH_TIMEOUT(completed, 3, OpenTimeoutMs);
  }

  void largeImageOpeningPreparesTheSourceReplicaOnce() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    const auto path = writeFixture(directory, "prepare-views.bin");
    QFile gate(path + ".pause-preparation");
    QVERIFY(gate.open(QIODevice::WriteOnly));
    gate.close();
    QSignalSpy opened(&session, &Session::opened);
    QSignalSpy progress(&session, &Session::loadProgress);
    QStringList diagnostics;
    connect(&session, &Session::message, this,
            [&](const QString &text, int) { diagnostics.append(text); });
    const auto preparations = [&] {
      return diagnostics.filter("fixture view preparation started").size();
    };
    session.open(path);
    QTRY_COMPARE_WITH_TIMEOUT(preparations(), 1, OpenTimeoutMs);
    QVERIFY(session.opening());
    QVERIFY(!session.loaded());
    QVERIFY(opened.isEmpty());
    bool preparing = false;
    for (const auto &step : progress)
      preparing |= step.first().toString() == "prepare_views";
    QVERIFY(preparing);
    // Cancel pane reads while opening: its bookkeeping must still complete.
    session.cancelReads();
    QFile release(path + ".finish-preparation");
    QVERIFY(release.open(QIODevice::WriteOnly));
    release.close();
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QCOMPARE(opened.size(), 1);
    QVERIFY(!session.opening());
    for (const auto address : {Base, Base + 32, Base}) {
      bool done = false;
      session.read("decompile",
                   {{"address", hexAddress(address)},
                    {"representation", "source"},
                    {"refresh", true}},
                   this, [&](const QJsonObject &page) {
                     done = !page.value("text").toString().isEmpty();
                   });
      QTRY_VERIFY_WITH_TIMEOUT(done, OpenTimeoutMs);
      QCOMPARE(preparations(), 1);
    }
  }

  void failedSourcePreparationStillAllowsBrowsing() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    QSignalSpy opened(&session, &Session::opened);
    session.open(writeFixture(directory, "prepare-views-fail.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QCOMPARE(opened.size(), 1);
    QVERIFY(!session.opening());
    QVERIFY(session.lastError().contains("fixture view preparation failed"));
    bool browsed = false;
    session.read("functions", {{"limit", 1}}, this,
                 [&](const QJsonObject &) { browsed = true; });
    QTRY_VERIFY_WITH_TIMEOUT(browsed, OpenTimeoutMs);
  }

  void analysisReplicaWaitsWithoutBlockingOwnerReads_data() {
    QTest::addColumn<bool>("cancel");
    QTest::newRow("release") << false;
    QTest::newRow("cancel-before-release") << true;
  }

  void analysisReplicaWaitsWithoutBlockingOwnerReads() {
    QFETCH(bool, cancel);
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(writeFixture(directory, QStringLiteral("snapshot-wait.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    AnalysisPool pool(session.queries(), QString::fromLocal8Bit(TEST_WORKER));
    pool.setSnapshotBlocked(true);
    QStringList diagnostics;
    connect(&pool, &AnalysisPool::diagnostic, this,
            [&](const QString &text) { diagnostics.append(text); });
    QObject owner;
    const QJsonObject payload{{"address", hexAddress(Base)},
                              {"representation", "source"}};
    auto &replica = pool.queries(payload, &owner);
    bool done = false;
    replica.subscribe({"decompile", payload}, &owner,
                      [&](const QJsonObject &response) {
                        done = response.value("status") == QLatin1String("ok");
                      });
    // Round-trip a read through the writable owner while the analysis job is
    // queued. No replica may start before discovery's snapshot is released.
    bool ownerDone = false;
    session.read("functions", {{"limit", 1}}, this,
                 [&](const QJsonObject &) { ownerDone = true; });
    QTRY_VERIFY_WITH_TIMEOUT(ownerDone, OpenTimeoutMs);
    QVERIFY(!done);
    QVERIFY(diagnostics.isEmpty());
    QCOMPARE(replica.pendingReadCount(), 1);
    if (cancel) {
      pool.unsubscribeOwner(&owner);
      QTRY_COMPARE(replica.pendingReadCount(), 0);
    }
    pool.setSnapshotBlocked(false);
    if (cancel) {
      QTest::qWait(50);
      QVERIFY(!done);
      QVERIFY(diagnostics.isEmpty());
    } else {
      QTRY_VERIFY_WITH_TIMEOUT(done, OpenTimeoutMs);
    }
  }

  void prefetchedSourceIsRetiredWhenTheProjectChanges() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(
        writeFixture(directory, QStringLiteral("pseudocode-slow.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    AnalysisPool pool(session.queries(), QString::fromLocal8Bit(TEST_WORKER));
    QStringList diagnostics;
    connect(&pool, &AnalysisPool::diagnostic, this,
            [&](const QString &text) { diagnostics.append(text); });
    pool.prefetchSource(Base);
    QTRY_VERIFY_WITH_TIMEOUT(
        diagnostics.join('\n').contains("fixture slow decompile started"),
        OpenTimeoutMs);
    session.open(writeFixture(directory, QStringLiteral("replacement.bin")));
    QTRY_COMPARE_WITH_TIMEOUT(session.fileName(),
                              QStringLiteral("replacement.bin"), OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QObject owner;
    const QJsonObject payload{{"address", hexAddress(Base + 32)},
                              {"representation", "source"}};
    bool done = false;
    pool.queries(payload, &owner)
        .subscribe({"decompile", payload}, &owner,
                   [&](const QJsonObject &response) {
                     done = response.value("status") == QLatin1String("ok");
                   });
    QTRY_VERIFY_WITH_TIMEOUT(done, OpenTimeoutMs);
    QCOMPARE(session.fileName(), QStringLiteral("replacement.bin"));
  }

  void cancelledPrefetchDoesNotHoldItsLane() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(
        writeFixture(directory, QStringLiteral("pseudocode-slow.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    AnalysisPool pool(session.queries(), QString::fromLocal8Bit(TEST_WORKER));
    QStringList diagnostics;
    connect(&pool, &AnalysisPool::diagnostic, this,
            [&](const QString &text) { diagnostics.append(text); });
    pool.prefetchSource(Base);
    QTRY_VERIFY_WITH_TIMEOUT(
        diagnostics.join('\n').contains("fixture slow decompile started"),
        OpenTimeoutMs);
    // Cancel retires the prefetch without completing it. A read queued on
    // its lane afterwards is not that preparation: an independent view still
    // takes the other lane instead of waiting behind it.
    pool.cancelReads({});
    QObject first, second;
    const QJsonObject firstPayload{{"address", hexAddress(Base + 32)},
                                   {"representation", "source"}};
    auto &firstLane = pool.queries(firstPayload, &first);
    firstLane.subscribe({"decompile", firstPayload}, &first,
                        [](const QJsonObject &) {});
    QCOMPARE(firstLane.pendingReadCount(), 1);
    const QJsonObject secondPayload{{"address", hexAddress(Base + 64)},
                                    {"representation", "source"}};
    QVERIFY(&pool.queries(secondPayload, &second) != &firstLane);
  }

  void heartbeatsOfAnotherProjectLeaveTheSessionAlone() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(
        writeFixture(directory, QStringLiteral("heartbeat-project.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    const auto heartbeat = [&](const QString &project) {
      return QJsonObject{
          {"type", "heartbeat"},
          {"protocol_major", 1},
          {"project_id", project},
          {"revision", session.revision()},
          {"background_sequence",
           SessionTestAccess::nextBackgroundSequence(session)},
          {"background", QJsonObject{{"state", "replayed"},
                                     {"functions", 4242},
                                     {"generation", "replayed"},
                                     {"discovery_complete", true}}}};
    };
    // The worker built this before the reply that opened the project, and
    // sent it after: its state, discovery completion included, is not ours.
    SessionTestAccess::receive(session,
                               heartbeat(QStringLiteral("previous-project")));
    QVERIFY(session.background().value("state") != QLatin1String("replayed"));
    SessionTestAccess::receive(session,
                               heartbeat(session.queries().projectId()));
    QCOMPARE(session.background().value("state").toString(),
             QStringLiteral("replayed"));
  }

  void replySnapshotsRejectOlderHeartbeatsInTheSameProject() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(writeFixture(directory, QStringLiteral("snapshots.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.indexReady() && !session.busy(),
                             OpenTimeoutMs);
    const auto sequence =
        SessionTestAccess::nextBackgroundSequence(session).toULongLong();
    QJsonObject snapshot{
        {"type", "heartbeat"},
        {"project_id", session.queries().projectId()},
        {"revision", session.revision()},
        {"background_sequence", QString::number(sequence)},
        {"background", QJsonObject{{"generation", "reply-generation"},
                                   {"state", "ready"},
                                   {"functions", 600},
                                   {"discovery_complete", true}}}};
    emit session.queries().backgroundSnapshotReady(snapshot);
    QCOMPARE(session.generation(), QStringLiteral("reply-generation"));
    auto stale = snapshot;
    stale["background"] = QJsonObject{{"generation", "stale-generation"}};
    for (const auto &value : {QString::number(sequence - 1),
                              QString::number(sequence), QString("invalid")}) {
      stale["background_sequence"] = value;
      SessionTestAccess::receive(session, stale);
      QCOMPARE(session.generation(), QStringLiteral("reply-generation"));
    }
    stale["background_sequence"] = QString::number(sequence + 1);
    stale["revision"] = "another-revision";
    SessionTestAccess::receive(session, stale);
    QCOMPARE(session.generation(), QStringLiteral("reply-generation"));
    stale["revision"] = session.revision();
    SessionTestAccess::receive(session, stale);
    QCOMPARE(session.generation(), QStringLiteral("stale-generation"));
  }

  void analysisPagesKeepTheirReplicaWhenAnotherFunctionQueues() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(
        writeFixture(directory, QStringLiteral("pseudocode-parallel.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QObject firstOwner, secondOwner, thirdOwner;
    const QJsonObject first{{"address", hexAddress(Base)},
                            {"representation", "source"}};
    auto *firstReplica = &session.analysisQueries(first, &firstOwner);
    int completed = 0;
    session.read("decompile", first, &firstOwner,
                 [&](const QJsonObject &) { ++completed; });
    session.read(
        "decompile",
        {{"address", hexAddress(Base + 16)}, {"representation", "source"}},
        &secondOwner, [&](const QJsonObject &) { ++completed; });
    session.read(
        "decompile",
        {{"address", hexAddress(Base + 32)}, {"representation", "source"}},
        &thirdOwner, [&](const QJsonObject &) { ++completed; });
    auto next = first;
    next["offset"] = 512;
    QCOMPARE(&session.analysisQueries(next, &firstOwner), firstReplica);
    session.read("decompile", next, &firstOwner, [&](const QJsonObject &page) {
      QVERIFY(page.value("text").toString().contains("code line 699"));
      ++completed;
    });
    QTRY_COMPARE_WITH_TIMEOUT(completed, 4, 8000);
  }

  void changingProjectsRetiresBothAnalysisReplicas() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    QStringList diagnostics;
    connect(&session, &Session::message, this,
            [&](const QString &text, int) { diagnostics.append(text); });
    session.open(
        writeFixture(directory, QStringLiteral("pseudocode-parallel.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QObject firstOwner, secondOwner;
    int retired = 0;
    const auto oldReply = [&](const QJsonObject &response) {
      QCOMPARE(response.value("status").toString(), QStringLiteral("error"));
      QCOMPARE(response.value("error").toObject().value("code").toString(),
               QStringLiteral("worker_stopped"));
      ++retired;
    };
    for (const auto &[address, owner] :
         {std::pair{Base, &firstOwner}, std::pair{Base + 16, &secondOwner}}) {
      const QJsonObject payload{{"address", hexAddress(address)},
                                {"representation", "source"}};
      session.analysisQueries(payload, owner)
          .subscribe({"decompile", payload}, owner, oldReply);
    }
    QTRY_VERIFY_WITH_TIMEOUT(
        diagnostics.join('\n').contains("fixture parallel decompile " +
                                        hexAddress(Base) + " started") &&
            diagnostics.join('\n').contains("fixture parallel decompile " +
                                            hexAddress(Base + 16) + " started"),
        5000);
    const auto nextPath =
        writeFixture(directory, QStringLiteral("pseudocode-import.bin"));
    session.open(nextPath);
    QTRY_COMPARE_WITH_TIMEOUT(retired, 2, OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded() && session.filePath() == nextPath,
                             OpenTimeoutMs);
    int fresh = 0;
    for (const auto &[address, owner] :
         {std::pair{Base, &firstOwner}, std::pair{Base + 16, &secondOwner}})
      session.read(
          "decompile",
          {{"address", hexAddress(address)}, {"representation", "source"}},
          owner, [&](const QJsonObject &page) {
            QVERIFY(page.value("text").toString().contains("function_22"));
            ++fresh;
          });
    QTRY_COMPARE_WITH_TIMEOUT(fresh, 2, OpenTimeoutMs);
    QCOMPARE(retired, 2);
  }

  void externalGraphPagesKeepTheirSnapshotAcrossQueuedFunctions() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(
        writeFixture(directory, QStringLiteral("pseudocode-parallel.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QSignalSpy replies(&session, &Session::externalResponse);
    session.externalQuery("summary", "cfg_summary",
                          {{"address", hexAddress(Base)}}, {});
    QTRY_COMPARE_WITH_TIMEOUT(replies.size(), 1, OpenTimeoutMs);
    const auto summary = replies.front()[1].toJsonObject();
    QCOMPARE(summary.value("status").toString(), QStringLiteral("ok"));
    const auto layout =
        summary.value("payload").toObject().value("layout_revision");
    QVERIFY(!layout.toString().isEmpty());
    for (int i = 1; i <= 3; ++i)
      session.externalQuery(QString::number(i), "decompile",
                            {{"address", hexAddress(Base + 16 * i)},
                             {"representation", "source"}},
                            {});
    session.externalQuery("viewport", "cfg_viewport",
                          {{"address", hexAddress(Base)},
                           {"layout_revision", layout},
                           {"x", 0},
                           {"y", 0},
                           {"width", 1000},
                           {"height", 1000}},
                          {});
    QTRY_COMPARE_WITH_TIMEOUT(replies.size(), 5, OpenTimeoutMs);
    QCOMPARE(replies.back()[0].toString(), QStringLiteral("viewport"));
    const auto viewport = replies.back()[1].toJsonObject();
    QCOMPARE(viewport.value("status").toString(), QStringLiteral("ok"));
    QCOMPARE(viewport.value("payload").toObject().value("layout_revision"),
             layout);
  }

  void slowPseudocodeKeepsBrowsingUntilExplicitTab() {
    QTemporaryDir directory;
    Workbench bench;
    const auto path =
        writeFixture(directory, QStringLiteral("pseudocode-slow.bin"));
    QStringList diagnostics;
    connect(&bench.session, &Session::message, this,
            [&](const QString &text, int) { diagnostics.append(text); });
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base));
    QVERIFY(!bench.codeView(QStringLiteral("source")));
    QTest::qWait(250);
    QVERIFY(!diagnostics.join('\n').contains("fixture slow decompile started"));
    bench.session.setComment(Base, QStringLiteral("unsaved comment"));
    QTRY_VERIFY(bench.session.dirty());
    bench.action(ActionId::JumpPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    QTRY_VERIFY(view->isVisible() && bench.window->disassembly()->isVisible());
    QVERIFY(view->mapToGlobal(QPoint()).x() >
            bench.window->disassembly()->mapToGlobal(QPoint()).x());
    QTRY_VERIFY_WITH_TIMEOUT(
        diagnostics.join('\n').contains("fixture slow decompile started"),
        5000);
    // An uncached page and listing must finish while the 30-second engine
    // call is still running, not just leave the Qt event loop responsive.
    bool functions = false, listing = false;
    bench.session.read("functions", {{"offset", 512}, {"limit", 32}}, this,
                       [&](const QJsonObject &p) {
                         functions = !p.value("items").toArray().isEmpty();
                       });
    bench.session.read("listing",
                       {{"address", hexAddress(Base + 16)}, {"after", 16}},
                       this, [&](const QJsonObject &) { listing = true; });
    QTRY_VERIFY_WITH_TIMEOUT(functions && listing, 1500);
    QVERIFY(view->text()->loading());
    bench.window->disassembly()->navigate(Base + 16);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 16));
    QTest::qWait(300);
    QCOMPARE(view->text()->function(), std::optional<Address>(Base));
    QVERIFY(view->text()->loading());
    bench.window->disassembly()->focusContent();
    bench.action(ActionId::JumpPseudocode)->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(view->text()->function(),
                              std::optional<Address>(Base + 16), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(
        !view->text()->loading() &&
            view->text()->allText().contains("code line 699"),
        5000);
    QVERIFY(bench.session.dirty());
    QVERIFY(!QFile::exists(path + ".neverd/annotations.json"));
    // Tab changes focus without removing either side of the split.
    view->text()->setFocus();
    bench.action(ActionId::JumpPseudocode)->trigger();
    QVERIFY(view->isVisible() && bench.window->disassembly()->isVisible());
    for (auto *dock :
         bench.window->findChildren<KDDockWidgets::QtWidgets::DockWidget *>())
      if (dock->widget() == view)
        dock->forceClose();
    bench.window->disassembly()->navigate(Base);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base));
    QTest::qWait(300);
    QCOMPARE(diagnostics.join('\n').count("fixture slow decompile started"), 1);
  }

  void sourceTransformationCancelsWithoutBlockingBrowsingOrLosingSource() {
    QTemporaryDir directory;
    Workbench bench;
    QStringList diagnostics;
    connect(&bench.session, &Session::message, this,
            [&](const QString &text, int) { diagnostics.append(text); });
    bench.window->openFile(writeFixture(directory, "source-options-slow.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base));
    bench.action(ActionId::JumpPseudocode)->trigger();
    auto *view = bench.codeView("source");
    QVERIFY(view);
    QTRY_VERIFY_WITH_TIMEOUT(!view->text()->loading() &&
                                 !view->text()->allText().isEmpty(),
                             OpenTimeoutMs);
    const auto original = view->text()->allText();
    QVERIFY(view->text()->sourceOptions().isEmpty());
    QVERIFY(!diagnostics.join('\n').contains(
        "fixture symbolic transformation started"));
    auto *button = view->findChild<QToolButton *>("sourceOptimization");
    QVERIFY(button && button->isVisible() && button->isEnabled());
    auto *menu = button->menu();
    menu->popup(button->mapToGlobal(QPoint(0, button->height())));
    QTRY_VERIFY(menu->isVisible());
    auto *symbolic = menu->findChild<QAction *>("sourceSymbolic");
    QVERIFY(symbolic);
    QVERIFY(!symbolic->isChecked());
    menu->setActiveAction(symbolic);
    QTest::keyClick(menu, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(diagnostics.join('\n').contains(
                                 "fixture symbolic transformation started"),
                             5000);
    QVERIFY(view->text()->loading());
    QCOMPARE(view->text()->allText(), original);
    bool functions = false, listing = false;
    bench.session.read("functions", {{"offset", 512}, {"limit", 32}}, this,
                       [&](const QJsonObject &p) {
                         functions = !p.value("items").toArray().isEmpty();
                       });
    bench.session.read("listing",
                       {{"address", hexAddress(Base + 16)}, {"after", 16}},
                       this, [&](const QJsonObject &) { listing = true; });
    QTRY_VERIFY_WITH_TIMEOUT(functions && listing, 1500);
    QMenu cancellation;
    view->addSourceActions(cancellation);
    auto *cancel = cancellation.findChild<QAction *>("sourceCancel");
    QVERIFY(cancel && cancel->isEnabled());
    cancel->trigger();
    QVERIFY(!view->text()->loading());
    QVERIFY(view->text()->sourceOptions().isEmpty());
    QCOMPARE(view->text()->allText(), original);
    // A fresh request after retiring the blocked replica still succeeds.
    view->text()->load(Base + 16, "source");
    QTRY_VERIFY_WITH_TIMEOUT(!view->text()->loading() &&
                                 !view->text()->allText().isEmpty(),
                             OpenTimeoutMs);
    QVERIFY(view->text()->sourceOptions().isEmpty());
  }

  void sourceTransformationFailureKeepsThePrecedingSource() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(writeFixture(directory, "source-options-fail.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base));
    bench.action(ActionId::JumpPseudocode)->trigger();
    auto *view = bench.codeView("source");
    QVERIFY(view);
    QTRY_VERIFY(!view->text()->loading() && !view->text()->allText().isEmpty());
    const auto original = view->text()->allText();
    view->text()->setSourceOptions({{"symbolic", true}});
    QTRY_VERIFY(!view->text()->loading());
    QVERIFY(view->text()->sourceOptions().isEmpty());
    QCOMPARE(view->text()->allText(), original);
    QVERIFY(view->text()->status().contains("Transformation failed"));
  }

  void interpreterRecoveryPublishesCompleteSourceAndKeepsRefusals() {
    for (bool Refused : {false, true}) {
      QTemporaryDir Directory;
      Workbench Bench;
      Bench.window->openFile(writeFixture(
          Directory, Refused ? "recovery-refused.bin" : "recovery-source.bin"));
      QTRY_VERIFY_WITH_TIMEOUT(Bench.session.loaded(), OpenTimeoutMs);
      QVERIFY(Bench.session.recoversInterpreterSource());
      Bench.window->disassembly()->navigate(Base);
      QTRY_COMPARE(Bench.window->disassembly()->currentFunction(),
                   std::optional<Address>(Base));
      Bench.action(ActionId::JumpPseudocode)->trigger();
      auto *View = Bench.codeView("source");
      QVERIFY(View);
      QTRY_VERIFY(!View->text()->loading() &&
                  !View->text()->allText().isEmpty());
      const auto Original = View->text()->allText();
      QMenu Actions;
      View->addSourceActions(Actions);
      auto *Recover = Actions.findChild<QAction *>("sourceInterpreterRecovery");
      QVERIFY(Recover && Recover->isEnabled());
      Recover->trigger();
      QTRY_VERIFY(!View->text()->loading());
      QVERIFY(!View->text()->recoveryReport().isEmpty());
      QCOMPARE(View->text()->recoveryReport().value("complete").toBool(),
               !Refused);
      if (Refused) {
        QCOMPARE(View->text()->allText(), Original);
        QVERIFY(View->text()->status().contains(
            "fixture unresolved indirect branch"));
        QVERIFY(View->text()->sourceOptions().isEmpty());
      } else {
        QVERIFY(View->text()->allText().contains("recovered_fixture"));
        QVERIFY(View->text()->status().contains("3 blocks"));
      }
      QMenu ResultActions;
      View->addSourceActions(ResultActions);
      QVERIFY(
          ResultActions.findChild<QAction *>("sourceInterpreterRecoveryReport")
              ->isEnabled());
      if (!Refused) {
        QVERIFY(!ResultActions.findChild<QAction *>("sourceSymbolic"));
        ResultActions.findChild<QAction *>("sourceInterpreterOrdinary")
            ->trigger();
        QTRY_VERIFY(!View->text()->loading());
        QCOMPARE(View->text()->allText(), Original);
      }
      View->showFunction(Base + 16);
      QTRY_VERIFY(!View->text()->loading());
      QVERIFY(View->text()->recoveryReport().isEmpty());
      QVERIFY(View->text()->recoveryOptions().isEmpty());
    }
  }

  void interpreterRecoveryCancellationKeepsThePreviousDocument() {
    QTemporaryDir Directory;
    Workbench Bench;
    QStringList Diagnostics;
    connect(&Bench.session, &Session::message, this,
            [&](const QString &Text, int) { Diagnostics.append(Text); });
    Bench.window->openFile(writeFixture(Directory, "recovery-slow.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(Bench.session.loaded(), OpenTimeoutMs);
    Bench.window->disassembly()->navigate(Base);
    QTRY_COMPARE(Bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base));
    Bench.action(ActionId::JumpPseudocode)->trigger();
    auto *View = Bench.codeView("source");
    QVERIFY(View);
    QTRY_VERIFY(!View->text()->loading() && !View->text()->allText().isEmpty());
    const auto Original = View->text()->allText();
    View->text()->setSourceOptions(
        {{"interpreter_recovery", InterpreterRecoveryDialog::defaults()}});
    QTRY_VERIFY_WITH_TIMEOUT(
        Diagnostics.join('\n').contains("fixture interpreter recovery started"),
        5000);
    QVERIFY(View->text()->loading());
    QCOMPARE(View->text()->allText(), Original);
    View->text()->cancelTransformation();
    QTRY_VERIFY(!View->text()->loading());
    QCOMPARE(View->text()->allText(), Original);
    QVERIFY(View->text()->sourceOptions().isEmpty());
    QVERIFY(View->text()->recoveryReport().isEmpty());
  }

  void interpreterRecoveryOptionsKeepMemoryPremisesExplicit() {
    Theme::instance().apply();
    InterpreterRecoveryDialog Dialog({});
    QCOMPARE(Dialog.options(), InterpreterRecoveryDialog::defaults());
    Dialog.show();
    auto *Buttons = Dialog.findChild<QDialogButtonBox *>();
    auto *Begin = Dialog.findChild<QLineEdit *>("entry_frame_begin");
    auto *End = Dialog.findChild<QLineEdit *>("entry_frame_end");
    auto *Nodes = Dialog.findChild<QLineEdit *>("max_nodes");
    auto *Separation =
        Dialog.findChild<QCheckBox *>("external_stores_disjoint_frame");
    QVERIFY(Buttons && Begin && End && Nodes && Separation);
    QVERIFY(Begin->text().isEmpty() && End->text().isEmpty() &&
            !Separation->isChecked());
    Begin->setText("-4096");
    Buttons->button(QDialogButtonBox::Ok)->click();
    QVERIFY(Dialog.isVisible());
    QVERIFY(Dialog.findChild<QLabel *>("recoveryOptionsError")
                ->text()
                .contains("both"));
    End->setText("4096");
    Nodes->setText("4294967296");
    Buttons->button(QDialogButtonBox::Ok)->click();
    QVERIFY(Dialog.isVisible());
    QVERIFY(Dialog.findChild<QLabel *>("recoveryOptionsError")
                ->text()
                .contains("Control-flow nodes"));
    Nodes->setText("512");
    const auto Captures = qEnvironmentVariable("NEVERD_GUI_TEST_CAPTURES");
    if (!Captures.isEmpty()) {
      QDir().mkpath(Captures);
      for (auto Mode : {Theme::Mode::Dark, Theme::Mode::Light}) {
        Theme::instance().setMode(Mode);
        QTest::qWait(100);
        QVERIFY(Dialog.grab().save(Captures + "/interpreter-options-" +
                                   Theme::modeName(Mode) + ".png"));
      }
    }
    Buttons->button(QDialogButtonBox::Ok)->click();
    QCOMPARE(Dialog.result(), int(QDialog::Accepted));
    QCOMPARE(Dialog.options().value("entry_frame_begin").toInteger(),
             qint64(-4096));
    QCOMPARE(Dialog.options().value("max_nodes").toInteger(), qint64(512));
    QVERIFY(!Dialog.options().value("external_stores_disjoint_frame").toBool());
  }

  void sourceTransformationProfilesAreIndependentAndResetOnNavigation() {
    QTemporaryDir directory;
    Workbench bench;
    QStringList diagnostics;
    connect(&bench.session, &Session::message, this,
            [&](const QString &text, int) { diagnostics.append(text); });
    bench.window->openFile(writeFixture(directory, "source-cache.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base));
    bench.action(ActionId::ViewLLVMC)->trigger();
    auto *view = bench.codeView("llvmc");
    QVERIFY(view);
    QTRY_VERIFY(!view->text()->loading() &&
                view->text()->allText().contains("return value"));
    QVERIFY(view->text()->sourceOptions().isEmpty());
    QVERIFY(view->text()->status().contains("O2"));
    {
      QMenu choices;
      view->addSourceActions(choices);
      auto *defaultLevel = choices.findChild<QAction *>("sourceLLVM_O2");
      auto *basic = choices.findChild<QAction *>("sourceLLVM_basic");
      auto *recovery = choices.findChild<QAction *>("sourceLLVMControlFlow");
      QVERIFY(defaultLevel && defaultLevel->isChecked());
      QVERIFY(basic && !basic->isChecked());
      QVERIFY(recovery && recovery->isChecked());
      basic->trigger();
      QTRY_VERIFY(!view->text()->loading());
      QCOMPARE(
          view->text()->sourceOptions().value("llvm_optimization").toString(),
          QStringLiteral("basic"));
      defaultLevel->trigger();
      QTRY_VERIFY(!view->text()->loading());
      QVERIFY(view->text()->sourceOptions().isEmpty());
      recovery->trigger();
      QTRY_VERIFY(!view->text()->loading());
      QCOMPARE(view->text()->sourceOptions().value("llvm_control_flow"),
               QJsonValue(false));
    }
    for (const QString name :
         {QStringLiteral("sourceLLVM_O3"), QStringLiteral("sourceSymbolic")}) {
      QMenu choices;
      view->addSourceActions(choices);
      auto *action = choices.findChild<QAction *>(name);
      QVERIFY(action);
      action->trigger();
      QTRY_VERIFY(!view->text()->loading());
    }
    QCOMPARE(
        view->text()->sourceOptions().value("llvm_optimization").toString(),
        QStringLiteral("O3"));
    QVERIFY(view->text()->sourceOptions().value("symbolic").toBool());
    QCOMPARE(view->text()->sourceOptions().value("llvm_control_flow"),
             QJsonValue(false));
    QVERIFY(diagnostics.join('\n').contains("\"llvm_optimization\":\"O3\""));
    QVERIFY(diagnostics.join('\n').contains("\"symbolic\":true"));
    QMenu defaults;
    view->addSourceActions(defaults);
    defaults.findChild<QAction *>("sourceDefault")->trigger();
    QTRY_VERIFY(!view->text()->loading());
    QVERIFY(view->text()->sourceOptions().isEmpty());
    {
      QMenu choices;
      view->addSourceActions(choices);
      QVERIFY(choices.findChild<QAction *>("sourceLLVM_O2")->isChecked());
      QVERIFY(!choices.findChild<QAction *>("sourceSymbolic")->isChecked());
      QVERIFY(
          choices.findChild<QAction *>("sourceLLVMControlFlow")->isChecked());
    }
    if (const auto capture =
            qEnvironmentVariable("NEVERD_CODE_NAV_CAPTURE_DIR");
        !capture.isEmpty()) {
      QDir().mkpath(capture);
      const auto previous = Theme::instance().mode();
      for (const auto mode : {Theme::Mode::Light, Theme::Mode::Dark}) {
        Theme::instance().setMode(mode);
        QTest::qWait(30);
        const auto suffix = mode == Theme::Mode::Light ? "light" : "dark";
        QVERIFY(bench.window->grab().save(capture + "/source-options-" +
                                          suffix + ".png"));
        QMenu choices;
        view->addSourceActions(choices);
        choices.popup(view->mapToGlobal(QPoint(10, 50)));
        QTRY_VERIFY(choices.isVisible());
        QVERIFY(choices.grab().save(capture + "/source-options-menu-" + suffix +
                                    ".png"));
        auto *levels = qobject_cast<QMenu *>(
            choices.findChild<QAction *>("sourceLLVM_O2")->parent());
        QVERIFY(levels);
        levels->popup(choices.mapToGlobal(QPoint(choices.width(), 0)));
        QTRY_VERIFY(levels->isVisible());
        QVERIFY(levels->grab().save(capture + "/source-options-levels-" +
                                    suffix + ".png"));
      }
      Theme::instance().setMode(previous);
    }
    view->text()->setSourceOptions({{"symbolic", true}});
    QTRY_VERIFY(!view->text()->loading());
    view->text()->load(Base + 16, "llvmc");
    QTRY_VERIFY(!view->text()->loading() &&
                view->text()->allText().contains("function_1"));
    QVERIFY(view->text()->sourceOptions().isEmpty());
    QVERIFY(view->text()->status().contains("O2"));
  }

  void symbolicSimplificationOfEveryFunctionIsTheDefaultUntilTurnedOff() {
    QTemporaryDir directory;
    Workbench bench;
    const auto forget = qScopeGuard(
        [] { QSettings().remove(settings::SymbolicSimplification); });
    QStringList diagnostics;
    connect(&bench.session, &Session::message, this,
            [&](const QString &text, int) { diagnostics.append(text); });
    bench.window->openFile(writeFixture(directory, "source-cache.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base));
    bench.action(ActionId::JumpPseudocode)->trigger();
    auto *view = bench.codeView("source");
    QVERIFY(view);
    QTRY_VERIFY_WITH_TIMEOUT(!view->text()->loading() &&
                                 !view->text()->allText().isEmpty(),
                             OpenTimeoutMs);
    QVERIFY(view->text()->sourceOptions().isEmpty());
    const QJsonObject symbolic{{"symbolic", true}};
    // Turned on, it reaches the shown function at once and stays on.
    {
      QMenu choices;
      view->addSourceActions(choices);
      auto *every = choices.findChild<QAction *>("sourceSymbolicEvery");
      QVERIFY(every && every->isCheckable() && !every->isChecked());
      every->trigger();
    }
    QVERIFY(QSettings().value(settings::SymbolicSimplification).toBool());
    QTRY_VERIFY(!view->text()->loading() &&
                view->text()->status().contains("Symbolic simplification"));
    QCOMPARE(view->text()->sourceOptions(), symbolic);
    QVERIFY(diagnostics.join('\n').contains("\"symbolic\":true"));
    {
      QMenu choices;
      view->addSourceActions(choices);
      QVERIFY(choices.findChild<QAction *>("sourceSymbolic")->isChecked());
      QVERIFY(choices.findChild<QAction *>("sourceSymbolicEvery")->isChecked());
      QVERIFY(!choices.findChild<QAction *>("sourceDefault")->isEnabled());
    }
    // Another function opens with it.
    view->text()->load(Base + 16, "source");
    QTRY_VERIFY(!view->text()->loading() && !view->text()->allText().isEmpty());
    QCOMPARE(view->text()->sourceOptions(), symbolic);
    // One function turns it off; Restore default source turns it on again.
    {
      QMenu choices;
      view->addSourceActions(choices);
      choices.findChild<QAction *>("sourceSymbolic")->trigger();
    }
    QTRY_VERIFY(!view->text()->loading());
    QVERIFY(view->text()->sourceOptions().isEmpty());
    {
      QMenu choices;
      view->addSourceActions(choices);
      auto *restore = choices.findChild<QAction *>("sourceDefault");
      QVERIFY(restore->isEnabled());
      restore->trigger();
    }
    QTRY_VERIFY(!view->text()->loading());
    QCOMPARE(view->text()->sourceOptions(), symbolic);
    // An IR has no source options to take.
    bench.action(ActionId::ViewLowIR)->trigger();
    auto *ir = bench.codeView(QStringLiteral("low"));
    QVERIFY(ir);
    QTRY_VERIFY(!ir->text()->loading() && !ir->text()->allText().isEmpty());
    QVERIFY(ir->text()->sourceOptions().isEmpty());
    QVERIFY(!ir->text()->status().contains("source view"));
    // Options > General shows the same choice and turns it off everywhere.
    bool shownOn = false;
    QTimer dialogProbe;
    connect(&dialogProbe, &QTimer::timeout, this, [&] {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      auto *box = dialog
                      ? dialog->findChild<QCheckBox *>("optionsSymbolicEvery")
                      : nullptr;
      if (!box)
        return;
      dialogProbe.stop();
      shownOn = box->isChecked();
      box->setChecked(false);
      dialog->findChild<QDialogButtonBox *>()
          ->button(QDialogButtonBox::Ok)
          ->click();
    });
    dialogProbe.start(10);
    bench.action(ActionId::OptionsGeneral)->trigger();
    QVERIFY(shownOn);
    QVERIFY(!QSettings().value(settings::SymbolicSimplification).toBool());
    QTRY_VERIFY(!view->text()->loading());
    QVERIFY(view->text()->sourceOptions().isEmpty());
    view->text()->load(Base, "source");
    QTRY_VERIFY(!view->text()->loading() && !view->text()->allText().isEmpty());
    QVERIFY(view->text()->sourceOptions().isEmpty());
  }

  void symbolicSimplificationOfEveryFunctionGivesWayToOrdinarySource() {
    QTemporaryDir directory;
    Workbench bench;
    const auto forget = qScopeGuard(
        [] { QSettings().remove(settings::SymbolicSimplification); });
    SourceDefaults::instance().setSymbolic(true);
    bench.window->openFile(writeFixture(directory, "source-options-fail.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base));
    bench.action(ActionId::JumpPseudocode)->trigger();
    auto *view = bench.codeView("source");
    QVERIFY(view);
    // A refused simplification still shows the function.
    QTRY_VERIFY_WITH_TIMEOUT(
        !view->text()->loading() &&
            view->text()->status().contains("Transformation failed"),
        OpenTimeoutMs);
    QVERIFY(view->text()->sourceOptions().isEmpty());
    QVERIFY(!view->text()->allText().isEmpty());
    QVERIFY(!view->text()->allText().contains("refused"));
  }

  void cancellingSymbolicSimplificationOfANewFunctionShowsOrdinarySource() {
    QTemporaryDir directory;
    Workbench bench;
    const auto forget = qScopeGuard(
        [] { QSettings().remove(settings::SymbolicSimplification); });
    QStringList diagnostics;
    connect(&bench.session, &Session::message, this,
            [&](const QString &text, int) { diagnostics.append(text); });
    SourceDefaults::instance().setSymbolic(true);
    bench.window->openFile(writeFixture(directory, "source-options-slow.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base));
    bench.action(ActionId::JumpPseudocode)->trigger();
    auto *view = bench.codeView("source");
    QVERIFY(view);
    QTRY_VERIFY_WITH_TIMEOUT(diagnostics.join('\n').contains(
                                 "fixture symbolic transformation started"),
                             5000);
    QVERIFY(view->text()->loading());
    QVERIFY(view->text()->allText().isEmpty());
    QMenu cancellation;
    view->addSourceActions(cancellation);
    auto *cancel = cancellation.findChild<QAction *>("sourceCancel");
    QVERIFY(cancel && cancel->isEnabled());
    cancel->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(!view->text()->loading() &&
                                 !view->text()->allText().isEmpty(),
                             OpenTimeoutMs);
    QVERIFY(view->text()->sourceOptions().isEmpty());
    QVERIFY(view->text()->status().contains("Cancelled"));
  }

  void largePseudocodeKeepsProcessingEvents() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("pseudocode-large.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QTRY_VERIFY(bench.window->disassembly()->currentFunction().has_value());
    // The event loop turns while the pages arrive, and the view shows the
    // first of them before the rest: loading never waits for the whole text.
    // How long one turn takes depends on the host's load, not on the code, so
    // the largest gap is reported rather than checked.
    QElapsedTimer elapsed;
    elapsed.start();
    qint64 longest = 0;
    int loadingTicks = 0;
    bool partial = false;
    CodeView *view = nullptr;
    QTimer heartbeat;
    connect(&heartbeat, &QTimer::timeout, this, [&] {
      longest = std::max(longest, elapsed.restart());
      if (!view || !view->text()->loading())
        return;
      ++loadingTicks;
      const int lines = view->text()->lineCount();
      partial = partial || (lines > 0 && lines < 20000);
    });
    heartbeat.start(5);
    bench.action(ActionId::ViewLLVMC)->trigger();
    view = bench.codeView(QStringLiteral("llvmc"));
    QVERIFY(view);
    QTRY_VERIFY_WITH_TIMEOUT(
        !view->text()->loading() &&
            view->text()->allText().contains("code line 19999"),
        15000);
    QTest::qWait(10);
    QVERIFY(view->text()->preludeFolded());
    QVERIFY(view->text()->lineCount() >= 20000);
    QVERIFY(loadingTicks > 1);
    QVERIFY(partial);
    qInfo() << "Largest event gap while rendering 20,000 source lines:"
            << longest << "ms";
  }

  void codeAddressLinksRetainAddressNavigation_data() {
    QTest::addColumn<bool>("global");
    QTest::newRow("import-with-function-address") << false;
    QTest::newRow("global-object") << true;
  }

  void codeAddressLinksRetainAddressNavigation() {
    QFETCH(bool, global);
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(writeFixture(
        directory, global ? QStringLiteral("pseudocode-global.bin")
                          : QStringLiteral("pseudocode-import.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(settled(code) && code->lineCount() > 1);
    for (auto *button : view->findChildren<QToolButton *>())
      if (button->toolTip().startsWith(QStringLiteral("Keep this function")))
        button->setChecked(true);
    QVERIFY(view->locked());
    const auto target = global ? Base + 0x3000 : Base + 0x160;
    // The import intentionally has both address and function_address.
    if (!global) {
      QJsonObject resolved;
      bench.session.read(QStringLiteral("resolve"), {{"query", "function_22"}},
                         bench.window.get(),
                         [&](const QJsonObject &p) { resolved = p; });
      QTRY_VERIFY(!resolved.isEmpty());
      QVERIFY(resolved.value("import").toBool());
      QVERIFY(addressValue(resolved.value("function_address")).has_value());
    }
    const auto token =
        global ? QStringLiteral("global_value") : QStringLiteral("function_22");
    QSignalSpy activation(code, &CodeText::objectActivated);
    QSignalSpy names(code, &CodeText::nameActivated);
    // Clicking the use, after a real declaration, exercises object recognition.
    const QFontMetricsF metrics(Theme::instance().codeFont());
    const int row = global ? 2 : 1;
    const QPoint point(
        qRound(6 + 17 * metrics.horizontalAdvance(QLatin1Char('M'))),
        qRound((row - code->verticalScrollBar()->value() + 0.5) *
               std::ceil(metrics.lineSpacing())));
    code->setFocus();
    QTest::mouseClick(code->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    QCOMPARE(code->currentToken(), token);
    QTest::mouseDClick(code->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    QCOMPARE(global ? activation.size() : names.size(), 1);
    QTRY_COMPARE(bench.window->disassembly()->currentAddress(),
                 std::optional<Address>(target));
    QTRY_VERIFY(!code->hasFocus());
    QCOMPARE(code->function(), std::optional<Address>(Base + 0x140));
  }

  void unresolvedPseudocodeTargetsStayQuiet_data() {
    QTest::addColumn<QString>("fixture");
    QTest::addColumn<QString>("token");
    QTest::newRow("number")
        << QStringLiteral("local-references.bin") << QStringLiteral("4");
    QTest::newRow("function") << QStringLiteral("pseudocode-delayed-error.bin")
                              << QStringLiteral("delayed_missing");
  }

  void unresolvedPseudocodeTargetsStayQuiet() {
    QFETCH(QString, fixture);
    QFETCH(QString, token);
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(writeFixture(directory, fixture));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    const Address function = Base + 0x140;
    bench.window->disassembly()->navigate(function);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(function));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(settled(code) && code->complete());
    QVERIFY(activateTestWindow(bench.window.get()));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    code->setCursorLine(0);
    QVERIFY(code->findText(token == "4" ? "4;" : token, true));
    QCOMPARE(code->currentToken(), token);
    auto *log = bench.window->findChild<OutputWindow *>()
                    ->findChild<QPlainTextEdit *>();
    QVERIFY(log);
    QTest::mouseDClick(code->viewport(), Qt::LeftButton, Qt::NoModifier,
                       code->cursorViewportRect().center());
    QTRY_VERIFY(!bench.session.busy());
    QVERIFY(!log->toPlainText().contains("Cannot jump to"));

    bench.action(ActionId::JumpXrefOperand)->trigger();
    QTRY_VERIFY(!bench.session.busy());
    QVERIFY(!log->toPlainText().contains("Cannot jump to"));
    QVERIFY(!visibleDialog(QStringLiteral("referencesDialog")));
    QCOMPARE(code->function(), std::optional<Address>(function));
    QCOMPARE(code->currentToken(), token);
  }

  void lateCodeLookupsDoNotReplaceNewerNavigation_data() {
    QTest::addColumn<bool>("error");
    QTest::addColumn<bool>("sessionChange");
    QTest::newRow("late-success-navigation") << false << false;
    QTest::newRow("late-error-navigation") << true << false;
    QTest::newRow("late-success-session") << false << true;
    QTest::newRow("late-error-session") << true << true;
  }

  void lateCodeLookupsDoNotReplaceNewerNavigation() {
    QFETCH(bool, error);
    QFETCH(bool, sessionChange);
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(writeFixture(
        directory, error ? QStringLiteral("pseudocode-delayed-error.bin")
                         : QStringLiteral("pseudocode-delayed.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY(settled(code) && code->lineCount() > 1);
    for (auto *button : view->findChildren<QToolButton *>())
      if (button->toolTip().startsWith(QStringLiteral("Keep this function")))
        button->setChecked(true);
    QVERIFY(view->locked());
    QSignalSpy messages(&bench.session, &Session::message);
    QSignalSpy names(code, &CodeText::nameActivated);
    const QFontMetricsF metrics(Theme::instance().codeFont());
    const QPoint point(
        qRound(6 + 17 * metrics.horizontalAdvance(QLatin1Char('M'))),
        qRound((1 - code->verticalScrollBar()->value() + 0.5) *
               std::ceil(metrics.lineSpacing())));
    code->setFocus();
    QTest::mouseClick(code->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    QTest::mouseDClick(code->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    QCOMPARE(names.size(), 1);
    const auto started = [&] {
      for (const auto &row : messages)
        if (row.first().toString().contains(
                QStringLiteral("fixture delayed lookup started")))
          return true;
      return false;
    };
    QTRY_VERIFY(started());
    if (sessionChange) {
      const auto epoch = bench.session.epoch();
      bench.session.closeFile();
      QTRY_VERIFY(bench.session.epoch() != epoch);
      QTRY_VERIFY(!bench.session.loaded());
    } else {
      // The pinned view remains at its source; the address view moves.
      bench.window->disassembly()->navigate(Base + 0x180);
      QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                   std::optional<Address>(Base + 0x180));
    }
    QTest::qWait(600);
    if (!sessionChange) {
      QCOMPARE(code->function(), std::optional<Address>(Base + 0x140));
      QCOMPARE(bench.window->disassembly()->currentFunction(),
               std::optional<Address>(Base + 0x180));
    } else {
      QVERIFY(!bench.session.loaded());
    }
    for (const auto &row : messages)
      QVERIFY(
          !row.first().toString().startsWith(QStringLiteral("Cannot jump to")));
  }

  void restingOnACallShowsAnImportsType_data() {
    QTest::addColumn<QString>("fixture");
    QTest::addColumn<bool>("import");
    QTest::newRow("import") << QStringLiteral("pseudocode-import.bin") << true;
    QTest::newRow("image") << QStringLiteral("pseudocode-navigation.bin")
                           << false;
  }

  void restingOnACallShowsAnImportsType() {
    // As Hex-Rays' hint does, the mouse resting on the name of an import a
    // call names shows its type, without the name the code already shows, and
    // where each argument is passed. A function of the image hints nothing:
    // only decompiling it types it, which a hover must not wait for.
    QFETCH(QString, fixture);
    QFETCH(bool, import);
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(writeFixture(directory, fixture));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    const Address caller = Base + 0x140, callee = Base + 0x160;
    bench.session.editFunction(
        callee, {{"type", "int64_t function_22(void *arg0, int64_t arg1)"}});
    auto *disassembly = bench.window->disassembly();
    disassembly->navigate(caller);
    QTRY_COMPARE(disassembly->currentFunction(),
                 std::optional<Address>(caller));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *code = bench.codeView(QStringLiteral("source"))->text();
    QTRY_VERIFY_WITH_TIMEOUT(code->complete(), OpenTimeoutMs);
    // Rest the mouse on the second character of a name of a line.
    const QStringList source = code->allText().split(QLatin1Char('\n'));
    const QFontMetricsF metrics(Theme::instance().codeFont());
    const auto rest = [&](int line, const QString &name) {
      const auto column = source.value(line).indexOf(name);
      if (column < 0)
        return false;
      code->setCursorLine(line);
      const QRect start = code->cursorViewportRect();
      const QPoint point(
          start.x() +
              qRound(metrics.horizontalAdvance(source[line].left(column + 1)) +
                     metrics.horizontalAdvance(QLatin1Char('M')) / 2),
          start.center().y());
      QHelpEvent help(QEvent::ToolTip, code->viewport()->mapTo(code, point),
                      code->viewport()->mapToGlobal(point));
      QApplication::sendEvent(code, &help);
      return true;
    };
    // A hint the mouse left before the worker answered stays away, as does
    // the type of a function of the image.
    QVERIFY(rest(1, QStringLiteral("function_22")));
    if (import) {
      QEvent leave(QEvent::Leave);
      QApplication::sendEvent(code->viewport(), &leave);
    }
    QTest::qWait(500);
    QVERIFY(!QToolTip::isVisible());
    if (import) {
      const QString type = QStringLiteral("int64_t(void *arg0, int64_t arg1)");
      QVERIFY(rest(1, QStringLiteral("function_22")));
      QTRY_VERIFY_WITH_TIMEOUT(QToolTip::text().contains(type), OpenTimeoutMs);
      const QString hint = QToolTip::text();
      QVERIFY2(hint.contains(QStringLiteral("rcx  void *arg0")) &&
                   hint.contains(QStringLiteral("rdx  int64_t arg1")) &&
                   !hint.contains(QStringLiteral("function_22")),
               qPrintable(hint));
      QToolTip::hideText();
    }
    // A keyword hints nothing.
    QVERIFY(rest(1, QStringLiteral("return")));
    QTest::qWait(500);
    QVERIFY(!QToolTip::isVisible());
  }

  void pseudocodeFunctionLinksStayInTheirWindow_data() {
    QTest::addColumn<QString>("representation");
    QTest::addColumn<bool>("secondWindow");
    QTest::addColumn<bool>("locked");
    for (const auto &representation :
         {QStringLiteral("source"), QStringLiteral("llvmc")})
      for (const bool second : {false, true})
        for (const bool locked : {false, true}) {
          const auto name = representation + (second ? "-second" : "-primary") +
                            (locked ? "-locked" : "-following");
          QTest::newRow(qPrintable(name)) << representation << second << locked;
        }
  }

  void pseudocodeFunctionLinksStayInTheirWindow() {
    QFETCH(QString, representation);
    QFETCH(bool, secondWindow);
    QFETCH(bool, locked);
    QTemporaryDir directory;
    const auto path =
        writeFixture(directory, QStringLiteral("pseudocode-navigation.bin"));
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *disassembly = bench.window->disassembly();
    const Address caller = Base + 0x140;
    const Address callee =
        Base + (representation == QLatin1String("source") ? 0x160 : 0x150);
    disassembly->navigate(caller);
    QTRY_COMPARE(disassembly->currentFunction(),
                 std::optional<Address>(caller));
    bench.action(secondWindow ? ActionId::ViewLowIR : ActionId::ViewPseudocode)
        ->trigger();
    auto *view = bench.codeView(secondWindow ? QStringLiteral("low")
                                             : QStringLiteral("source"));
    QVERIFY(view);
    view->setRepresentation(representation);
    auto *code = view->text();
    QTRY_VERIFY_WITH_TIMEOUT(settled(code) && code->lineCount() > 1,
                             OpenTimeoutMs);
    QCOMPARE(code->function(), std::optional<Address>(caller));
    if (locked) {
      QToolButton *lock = nullptr;
      for (auto *button : view->findChildren<QToolButton *>())
        if (button->toolTip().startsWith(QStringLiteral("Keep this function")))
          lock = button;
      QVERIFY(lock);
      lock->setChecked(true);
      QVERIFY(view->locked());
      // A pinned code view can differ from the background assembly location.
      disassembly->navigate(Base + 0x180);
      QTRY_COMPARE(disassembly->currentFunction(),
                   std::optional<Address>(Base + 0x180));
      QCOMPARE(code->function(), std::optional<Address>(caller));
    }
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    const QString link = representation == QLatin1String("source")
                             ? QStringLiteral("function_22")
                             : QStringLiteral("Bar_ctor");
    if (representation == QLatin1String("llvmc"))
      QVERIFY(code->findText(QStringLiteral("caller(void)"), true));
    QVERIFY(code->findText(link, true));
    QCOMPARE(code->currentToken(), link);
    QSignalSpy activation(code, &CodeText::nameActivated);
    // The call is row 1 in C, row 3 after LLVM C's folded prelude.
    const QFontMetricsF metrics(Theme::instance().codeFont());
    const int row = representation == QLatin1String("source") ? 1 : 3;
    // LLVM C's text is long enough to scroll: show the call at the top, where
    // Back must show it again.
    code->verticalScrollBar()->setValue(row);
    const int top = code->verticalScrollBar()->value();
    QCOMPARE(top, representation == QLatin1String("source") ? 0 : row);
    const QPoint point(
        qRound(6 + 17 * metrics.horizontalAdvance(QLatin1Char('M'))),
        qRound((row - code->verticalScrollBar()->value() + 0.5) *
               std::ceil(metrics.lineSpacing())));
    QTest::mouseClick(code->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    QCOMPARE(code->currentToken(), link);
    const int line = code->cursorLine(), column = code->cursorColumn();
    QVERIFY(column > 0);
    QTest::mouseDClick(code->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    QCOMPARE(activation.size(), 1);
    if (representation == QLatin1String("llvmc"))
      QCOMPARE(activation.first().first().toString(),
               QStringLiteral("_ZN3BarC1Ev"));
    QTRY_COMPARE_WITH_TIMEOUT(code->function(), std::optional<Address>(callee),
                              OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(settled(code), OpenTimeoutMs);
    QCOMPARE(view->representation(), representation);
    QVERIFY(code->isVisible());
    QTRY_VERIFY(code->hasFocus());
    QTRY_COMPARE(disassembly->currentFunction(),
                 std::optional<Address>(callee));
    // A move in the callee, as a click on one of its rows makes, follows in
    // the disassembly without a stop of its own: one Back leaves the callee.
    disassembly->navigate(callee + 2, false);
    QTRY_COMPARE(disassembly->currentAddress(),
                 std::optional<Address>(callee + 2));
    QVERIFY(bench.action(ActionId::JumpBack)->isEnabled());
    bench.action(ActionId::JumpBack)->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(code->function(), std::optional<Address>(caller),
                              OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(settled(code), OpenTimeoutMs);
    QVERIFY(code->isVisible());
    QTRY_VERIFY(code->hasFocus());
    QCOMPARE(view->representation(), representation);
    // The code is back where it left: the cursor on the call, in view as it
    // was, as Hex-Rays' Esc returns.
    QCOMPARE(code->cursorLine(), line);
    QCOMPARE(code->cursorColumn(), column);
    QCOMPARE(code->currentToken(), link);
    QCOMPARE(code->verticalScrollBar()->value(), top);
    QVERIFY(bench.action(ActionId::JumpForward)->isEnabled());
    bench.action(ActionId::JumpForward)->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(code->function(), std::optional<Address>(callee),
                              OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(settled(code), OpenTimeoutMs);
    QVERIFY(code->isVisible());
    QTRY_VERIFY(code->hasFocus());
    // Forward returns to where the callee was left.
    QTRY_COMPARE(disassembly->currentAddress(),
                 std::optional<Address>(callee + 2));
  }

  void functionsActivationKeepsCodeWindow_data() {
    pseudocodeFunctionLinksStayInTheirWindow_data();
    QTest::newRow("low-secondary-following")
        << QStringLiteral("low") << true << false;
    QTest::newRow("rust-primary-following")
        << QStringLiteral("source") << false << false;
    QTest::newRow("go-secondary-following")
        << QStringLiteral("source") << true << false;
    QTest::newRow("c-rust-primary-locked")
        << QStringLiteral("c") << false << true;
    QTest::newRow("c-rust-secondary-following")
        << QStringLiteral("c") << true << false;
    if (!qEnvironmentVariable("NEVERD_CODE_NAV_WORKER").isEmpty() &&
        !qEnvironmentVariable("NEVERD_CODE_NAV_FILE").isEmpty()) {
      QTest::newRow("native-c") << QStringLiteral("source") << false << false;
      QTest::newRow("native-llvmc") << QStringLiteral("llvmc") << true << false;
    }
  }

  void functionsActivationKeepsCodeWindow() {
    QFETCH(QString, representation);
    QFETCH(bool, secondWindow);
    QFETCH(bool, locked);
    const bool native =
        QByteArray(QTest::currentDataTag()).startsWith("native-");
    QTemporaryDir directory;
    const QByteArray tag = QTest::currentDataTag();
    const QString fixture = tag.startsWith("rust-") || tag.startsWith("c-rust-")
                                ? QStringLiteral("pseudocode-rust.bin")
                            : tag.startsWith("go-")
                                ? QStringLiteral("pseudocode-go.bin")
                                : QStringLiteral("fixture.bin");
    const auto path = native ? qEnvironmentVariable("NEVERD_CODE_NAV_FILE")
                             : writeFixture(directory, fixture);
    Workbench bench(native ? qEnvironmentVariable("NEVERD_CODE_NAV_WORKER")
                           : QString::fromLocal8Bit(TEST_WORKER));
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *functions = bench.functions();
    QVERIFY(functions);
    QTRY_VERIFY_WITH_TIMEOUT(!functions->model().rowObject(2).isEmpty(),
                             OpenTimeoutMs);
    const Address caller =
        native ? *functions->model().addressAt(0) : Base + 0x140;
    auto *disassembly = bench.window->disassembly();
    disassembly->navigate(caller);
    QTRY_COMPARE(disassembly->currentFunction(),
                 std::optional<Address>(caller));
    bench.action(secondWindow ? ActionId::ViewLowIR : ActionId::ViewPseudocode)
        ->trigger();
    auto *view = bench.codeView(secondWindow ? QStringLiteral("low")
                                             : QStringLiteral("source"));
    QVERIFY(view);
    view->setRepresentation(representation);
    auto *code = view->text();
    QTRY_VERIFY_WITH_TIMEOUT(settled(code) && code->lineCount() > 0,
                             OpenTimeoutMs);
    if (locked) {
      for (auto *button : view->findChildren<QToolButton *>())
        if (button->toolTip().startsWith(QStringLiteral("Keep this function")))
          button->setChecked(true);
      QVERIFY(view->locked());
      disassembly->navigate(Base + 0x180);
      QTRY_COMPARE(disassembly->currentFunction(),
                   std::optional<Address>(Base + 0x180));
    }

    auto *table = functions->table();
    Address previous = caller;
    for (const bool keyboard : {false, true}) {
      const int row = native ? (keyboard ? 2 : 1) : (keyboard ? 23 : 22);
      const auto target = functions->model().addressAt(row);
      QVERIFY(target);
      code->setFocus();
      QTRY_VERIFY(code->hasFocus());
      const auto index = functions->model().index(row, 0);
      table->scrollTo(index);
      // A narrow chooser can clip the name column beside a second code view.
      const QRect cell =
          table->visualRect(index).intersected(table->viewport()->rect());
      QVERIFY(!cell.isEmpty());
      const QPoint point = cell.center();
      QTest::mouseClick(table->viewport(), Qt::LeftButton, Qt::NoModifier,
                        point);
      QTRY_VERIFY(table->hasFocus());
      QCOMPARE(table->currentIndex().row(), row);
      if (keyboard)
        QTest::keyClick(table, Qt::Key_Return);
      else
        QTest::mouseDClick(table->viewport(), Qt::LeftButton, Qt::NoModifier,
                           point);
      QVERIFY(code->isVisible());
      QTRY_COMPARE_WITH_TIMEOUT(code->function(), target, OpenTimeoutMs);
      QTRY_VERIFY_WITH_TIMEOUT(settled(code), OpenTimeoutMs);
      QVERIFY(code->lineCount() > 0);
      QCOMPARE(view->representation(), representation);
      QCOMPARE(view->locked(), locked);
      QTRY_VERIFY(code->hasFocus());
      QTRY_COMPARE(disassembly->currentFunction(), target);

      bench.action(ActionId::JumpBack)->trigger();
      QTRY_COMPARE_WITH_TIMEOUT(
          code->function(), std::optional<Address>(previous), OpenTimeoutMs);
      QTRY_VERIFY(settled(code) && code->hasFocus());
      bench.action(ActionId::JumpForward)->trigger();
      QTRY_COMPARE_WITH_TIMEOUT(code->function(), target, OpenTimeoutMs);
      QTRY_VERIFY(settled(code) && code->hasFocus());
      previous = *target;
    }
    if (native) {
      const auto capture = qEnvironmentVariable("NEVERD_CODE_NAV_CAPTURE_DIR");
      if (!capture.isEmpty()) {
        QDir().mkpath(capture);
        QVERIFY(bench.window->grab().save(QDir(capture).filePath(
            QString::fromLatin1(QTest::currentDataTag()) +
            QStringLiteral(".png"))));
      }
    }
  }

  void functionsActivationUsesDisassemblyWhenCodeIsNotCurrent_data() {
    QTest::addColumn<bool>("closed");
    QTest::newRow("disassembly-current") << false;
    QTest::newRow("code-closed") << true;
  }

  void functionsActivationUsesDisassemblyWhenCodeIsNotCurrent() {
    QFETCH(bool, closed);
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *disassembly = bench.window->disassembly();
    QTRY_VERIFY(disassembly->currentFunction().has_value());
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    QTRY_VERIFY(!view->text()->loading() && view->text()->isVisible());
    const auto originalFunction = view->text()->function();
    if (closed) {
      for (auto *dock :
           bench.window->findChildren<KDDockWidgets::QtWidgets::DockWidget *>())
        if (dock->widget() == view)
          dock->forceClose();
      QTRY_VERIFY(!view->isVisible());
    } else {
      // Users can still put the two views in one tab group. Their default
      // arrangement is now a split, so create that hidden-view case here.
      KDDockWidgets::QtWidgets::DockWidget *codeDock = nullptr,
                                           *listingDock = nullptr;
      for (auto *dock :
           bench.window
               ->findChildren<KDDockWidgets::QtWidgets::DockWidget *>()) {
        if (dock->widget() == view)
          codeDock = dock;
        if (dock->widget() == disassembly)
          listingDock = dock;
      }
      QVERIFY(codeDock && listingDock);
      listingDock->addDockWidgetAsTab(codeDock);
      bench.action(ActionId::ViewDisassembly)->trigger();
      disassembly->focusContent();
      QTRY_VERIFY(disassembly->isVisible());
      const auto revision = bench.session.revision();
      bench.session.rename(Base, QStringLiteral("renamed_while_hidden"));
      QTRY_VERIFY(bench.session.revision() != revision);
      QVERIFY(view->text()->interrupted());
    }
    auto *table = bench.functions()->table();
    QTRY_VERIFY(!bench.functions()->model().rowObject(22).isEmpty());
    table->setCurrentIndex(bench.functions()->model().index(22, 0));
    table->setFocus();
    QTRY_VERIFY(table->hasFocus());
    QTest::keyClick(table, Qt::Key_Return);
    QTRY_COMPARE(disassembly->currentFunction(),
                 std::optional<Address>(Base + 0x160));
    QVERIFY(disassembly->isVisible());
    QVERIFY(!view->isVisible());
    if (!closed) {
      // Showing the existing tab catches up to edits of its own function,
      // without following assembly navigation performed while it was hidden.
      for (auto *dock :
           bench.window->findChildren<KDDockWidgets::QtWidgets::DockWidget *>())
        if (dock->widget() == view)
          dock->raise();
      QTRY_COMPARE(view->text()->function(), originalFunction);
      QTRY_VERIFY(!view->text()->loading() && !view->text()->interrupted());
      disassembly->focusContent();
      bench.action(ActionId::JumpPseudocode)->trigger();
      QTRY_COMPARE(view->text()->function(),
                   std::optional<Address>(Base + 0x160));
    }
  }

  void changingFiltersRetiresObsoletePages() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    QVERIFY(!path.isEmpty());
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto &model = bench.functions()->model();
    QTRY_COMPARE(model.total(), 600);
    QTRY_VERIFY(!bench.session.busy());
    QSignalSpy failures(&model, &ChooserModel::failed);

    // Keep the worker busy while successive filters replace the needed page.
    QObject blocker;
    bench.session.read(QStringLiteral("resolve"),
                       {{"query", "delayed_function"}}, &blocker,
                       [](const QJsonObject &) {});
    QTest::qWait(25);
    for (int i = 0; i < 96; ++i)
      model.setFilter(QStringLiteral("function_%1").arg(i));
    model.setFilter(QStringLiteral("function_"));
    QTest::qWait(50);
    QCOMPARE(failures.count(), 0);
    QTRY_COMPARE_WITH_TIMEOUT(model.total(), 600, OpenTimeoutMs);
    QTRY_COMPARE(model.rowObject(0).value("name").toString(),
                 QStringLiteral("function_0"));
  }

  void rapidlyScrollingLargeListsKeepsTheLastPageAvailable_data() {
    QTest::addColumn<QString>("worker");
    QTest::addColumn<QString>("binary");
    QTest::newRow("fixture")
        << QString::fromLocal8Bit(TEST_WORKER) << QString();
    const auto worker = qEnvironmentVariable("NEVERD_LARGE_PE_WORKER");
    const auto binary = qEnvironmentVariable("NEVERD_LARGE_PE_FILE");
    if (!worker.isEmpty() && !binary.isEmpty())
      QTest::newRow("native-pe") << worker << binary;
  }

  void rapidlyScrollingLargeListsKeepsTheLastPageAvailable() {
    QFETCH(QString, worker);
    QFETCH(QString, binary);
    QTemporaryDir directory;
    const bool fixture = binary.isEmpty();
    const auto path =
        fixture ? writeFixture(directory, QStringLiteral("many-functions.bin"))
                : binary;
    QVERIFY(!path.isEmpty());
    Workbench bench(worker);
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto &model = bench.functions()->model();
    // The optional native profile includes background discovery over the
    // entire large image; ordinary fixture deadlines remain unchanged.
    const int listTimeout = fixture ? OpenTimeoutMs : NativeOpenTimeoutMs;
    if (!fixture)
      QTRY_VERIFY_WITH_TIMEOUT(
          bench.session.background().value("state").toString() == "building" ||
              bench.session.indexReady(),
          listTimeout);
    const int total =
        fixture ? 20000 : bench.session.background().value("functions").toInt();
    QVERIFY(total > 48 * 256);
    QTRY_COMPARE_WITH_TIMEOUT(model.total(), total, listTimeout);
    if (fixture)
      QTRY_VERIFY_WITH_TIMEOUT(!bench.session.busy(), OpenTimeoutMs);
    QSignalSpy failures(&model, &ChooserModel::failed);

    QObject blocker;
    if (fixture) {
      bench.session.read(QStringLiteral("resolve"),
                         {{"query", "delayed_function"}}, &blocker,
                         [](const QJsonObject &) {});
      QTest::qWait(25);
    }
    // Successive viewport positions span more pages than the shared queue.
    for (int row = 256; row < model.total(); row += 256)
      model.data(model.index(row, 0), Qt::DisplayRole);
    const int last = model.total() - 1;
    QVERIFY(model.index(last, 0).isValid());
    model.data(model.index(last, 0), Qt::DisplayRole);
    QTest::qWait(50);
    QCOMPARE(failures.count(), 0);
    QTRY_VERIFY_WITH_TIMEOUT(!model.rowObject(last).isEmpty(), listTimeout);
    if (fixture)
      QCOMPARE(model.rowObject(last).value("name").toString(),
               QStringLiteral("function_19999"));
    else {
      // The real worker must also survive replacing expensive filters.
      for (int i = 0; i < 96; ++i)
        model.setFilter(QStringLiteral("sub_%1").arg(i));
      model.setFilter(QString());
      QTest::qWait(50);
      QCOMPARE(failures.count(), 0);
      QTRY_COMPARE_WITH_TIMEOUT(model.total(), total, listTimeout);
      QTRY_VERIFY_WITH_TIMEOUT(!model.rowObject(0).isEmpty(), listTimeout);
      if (const auto capture = qEnvironmentVariable("NEVERD_LARGE_PE_CAPTURE");
          !capture.isEmpty())
        QVERIFY(bench.window->grab().save(capture));
    }
  }

  void virtualTargetAnnotationsNavigateByAddress_data() {
    QTest::addColumn<QString>("representation");
    QTest::addColumn<QString>("name");
    QTest::newRow("cpp") << QStringLiteral("source")
                         << QStringLiteral("Device::tick");
    QTest::newRow("c") << QStringLiteral("c") << QStringLiteral("Device_tick");
  }

  void virtualTargetAnnotationsNavigateByAddress() {
    QFETCH(QString, representation);
    QFETCH(QString, name);
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("virtual-target-names.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    QTRY_VERIFY_WITH_TIMEOUT(
        settled(view->text()) &&
            view->text()->allText().contains(QStringLiteral("Device::tick")),
        OpenTimeoutMs);
    view->setRepresentation(representation);
    auto *code = view->text();
    QTRY_VERIFY_WITH_TIMEOUT(settled(code) && code->allText().contains(name),
                             OpenTimeoutMs);
    const QStringList lines = code->allText().split(QLatin1Char('\n'));
    const int column = int(lines[1].indexOf(name));
    QVERIFY(column >= 0);
    for (int i = column; i < column + name.size(); ++i) {
      const auto target = code->sourceNameAt(1, i);
      QVERIFY(target);
      QCOMPARE(target->first, name);
      QCOMPARE(target->second.address, std::optional<Address>(Base + 0x160));
    }
    QVERIFY(!code->sourceNameAt(2, int(lines[2].indexOf(name))));
    QVERIFY(!code->sourceNameAt(3, int(lines[3].indexOf(name))));
    QSignalSpy names(code, &CodeText::nameActivated);
    const QFontMetricsF metrics(Theme::instance().codeFont());
    const QPoint point(
        qRound(6 + (6 + column + 1.5) *
                       metrics.horizontalAdvance(QLatin1Char('M'))),
        qRound((1 - code->verticalScrollBar()->value() + 0.5) *
               std::ceil(metrics.lineSpacing())));
    code->setFocus();
    QTest::mouseClick(code->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    QTest::mouseDClick(code->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    QCOMPARE(names.size(), 1);
    QCOMPARE(names.first().first().toString(), hexAddress(Base + 0x160));
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x160));
  }

  void pseudocodeReadsInTheFunctionsLanguage() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("pseudocode-rust.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    // F5 shows a Rust function as Rust, and the window says so.
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY_WITH_TIMEOUT(settled(code) && code->lineCount() > 1,
                             OpenTimeoutMs);
    QCOMPARE(code->language(), QStringLiteral("rust"));
    QCOMPARE(view->chosenLanguage(), QStringLiteral("Rust"));
    QTRY_COMPARE(bench.dockTitle(QStringLiteral("pseudocode-a")),
                 QStringLiteral("Pseudocode-A (Rust)"));
    // A source name is one name wherever it is clicked. Its published
    // address takes precedence over looking up the displayed spelling.
    const QStringList lines = code->allText().split(QLatin1Char('\n'));
    int row = -1;
    for (int i = 0; i < lines.size() && row < 0; ++i)
      if (lines[i].contains(QStringLiteral("core::fmt::write(")))
        row = i;
    QVERIFY(row >= 0);
    const int column = int(lines[row].indexOf(QStringLiteral("fmt")));
    const auto name = code->sourceNameAt(row, column);
    QVERIFY(name);
    QCOMPARE(name->first, QStringLiteral("core::fmt::write"));
    QCOMPARE(name->second.identifier, QStringLiteral("core_fmt_write"));
    QCOMPARE(name->second.address, std::optional<Address>(Base + 0x160));
    QVERIFY(!code->sourceNameAt(row,
                                int(lines[row].indexOf(QStringLiteral("v0")))));
    QSignalSpy names(code, &CodeText::nameActivated);
    const QFontMetricsF metrics(Theme::instance().codeFont());
    const QPoint point(
        qRound(6 + (6 + column + 0.5) *
                       metrics.horizontalAdvance(QLatin1Char('M'))),
        qRound((row - code->verticalScrollBar()->value() + 0.5) *
               std::ceil(metrics.lineSpacing())));
    code->setFocus();
    QTest::mouseClick(code->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    QTest::mouseDClick(code->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    QCOMPARE(names.size(), 1);
    QCOMPARE(names.first().first().toString(), hexAddress(Base + 0x160));
    // A function the engine refuses reads in no language.
    bench.window->disassembly()->navigate(Base + 0x180);
    bench.window->disassembly()->focusContent();
    bench.action(ActionId::JumpPseudocode)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(
        settled(code) &&
            code->status().contains(QStringLiteral("fixture refuses")),
        OpenTimeoutMs);
    QCOMPARE(code->language(), QStringLiteral("c"));
    QCOMPARE(view->chosenLanguage(), QString());
    QTRY_COMPARE(bench.dockTitle(QStringLiteral("pseudocode-a")),
                 QStringLiteral("Pseudocode-A"));
    QVERIFY(!code->sourceNameAt(0, 0));
    bench.window->disassembly()->navigate(Base + 0x140);
    bench.window->disassembly()->focusContent();
    bench.action(ActionId::JumpPseudocode)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(settled(code) &&
                                 code->language() == QLatin1String("rust"),
                             OpenTimeoutMs);
    // Pseudocode reads the Rust; C beside it reads every function as C.
    const QStringList pseudocodeAndC = {
        QStringLiteral("source"), QStringLiteral("c"),
        QStringLiteral("llvmc"),  QStringLiteral("low"),
        QStringLiteral("med"),    QStringLiteral("high"),
        QStringLiteral("llvm")};
    QCOMPARE(representationsOf(view), pseudocodeAndC);
    view->setRepresentation(QStringLiteral("c"));
    QTRY_VERIFY_WITH_TIMEOUT(
        settled(code) && code->language() == QLatin1String("c"), OpenTimeoutMs);
    QCOMPARE(view->chosenLanguage(), QString());
    QTRY_COMPARE(bench.dockTitle(QStringLiteral("pseudocode-a")),
                 QStringLiteral("C-A"));
    // A language the menu does not offer leaves the view as it is.
    view->setRepresentation(QStringLiteral("go"));
    QCOMPARE(view->representation(), QStringLiteral("c"));
    view->setRepresentation(QStringLiteral("source"));
    QTRY_VERIFY_WITH_TIMEOUT(settled(code) &&
                                 code->language() == QLatin1String("rust"),
                             OpenTimeoutMs);
    QTRY_COMPARE(bench.dockTitle(QStringLiteral("pseudocode-a")),
                 QStringLiteral("Pseudocode-A (Rust)"));
  }

  void llvmIrNamesGoWhereTheyStandFor() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("llvm-view.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    for (auto *button : view->findChildren<QToolButton *>())
      if (button->toolTip().startsWith(QStringLiteral("Keep this function")))
        button->setChecked(true);
    view->setRepresentation(QStringLiteral("llvm"));
    auto *code = view->text();
    QTRY_VERIFY_WITH_TIMEOUT(
        settled(code) && code->representation() == QLatin1String("llvm") &&
            code->hasPrelude(),
        OpenTimeoutMs);
    // The function shows alone: its declarations fold before it, its
    // attribute groups and metadata after it.
    QVERIFY(code->preludeFolded());
    QVERIFY(code->hasEpilogue() && code->epilogueFolded());
    QCOMPARE(code->lineCount(), 14);
    const QStringList source = code->allText().split(QLatin1Char('\n'));
    QCOMPARE(source.size(), 29);
    QSignalSpy messages(&bench.session, &Session::message);
    QSignalSpy names(code, &CodeText::nameActivated);
    const QFontMetricsF metrics(Theme::instance().codeFont());
    const qreal width = metrics.horizontalAdvance(QLatin1Char('M'));
    // Double-click occurrence \p occurrence of \p token on displayed line
    // \p line, which shows source line \p sourceLine, inside its second
    // character.
    const auto doubleClick = [&](int line, int sourceLine, const QString &token,
                                 int occurrence = 0) {
      int column = -1;
      for (int i = 0; i <= occurrence; ++i)
        column = int(source[sourceLine].indexOf(token, column + 1));
      QVERIFY2(column >= 0, qPrintable(token));
      code->setCursorLine(line);
      code->horizontalScrollBar()->setValue(0);
      const QPoint point(
          qRound(6 + int(5 * width) + (column + 1.5) * width),
          qRound((line - code->verticalScrollBar()->value() + 0.5) *
                 std::ceil(metrics.lineSpacing())));
      code->setFocus();
      QTest::mouseClick(code->viewport(), Qt::LeftButton, Qt::NoModifier,
                        point);
      QTest::mouseDClick(code->viewport(), Qt::LeftButton, Qt::NoModifier,
                         point);
    };
    // Metadata the definition names opens the epilogue at its node.
    doubleClick(2, 14, QStringLiteral("!0"));
    QVERIFY(!code->epilogueFolded());
    QCOMPARE(code->cursorLine(), 28 - 12);
    // A global the binary does not name shows at its declaration.
    doubleClick(7, 19, QStringLiteral("@llvm.example"));
    QCOMPARE(names.size(), 1);
    QCOMPARE(names.last().first().toString(), QStringLiteral("llvm.example"));
    QTRY_VERIFY(!code->preludeFolded());
    QTRY_COMPARE(code->cursorLine(), 11);
    // Locals, blocks, parameters and attribute groups open where defined.
    doubleClick(18, 18, QStringLiteral("%slot"));
    QCOMPARE(code->cursorLine(), 16);
    doubleClick(20, 20, QStringLiteral("%done"));
    QCOMPARE(code->cursorLine(), 22);
    doubleClick(18, 18, QStringLiteral("%arg0"));
    QCOMPARE(code->cursorLine(), 14);
    doubleClick(14, 14, QStringLiteral("#0"));
    QCOMPARE(code->cursorLine(), 26);
    QCOMPARE(names.size(), 1);
    // A comment's address resolves as it reads.
    doubleClick(16, 16, QStringLiteral("0xFFFF800012343008"));
    QCOMPARE(names.size(), 2);
    QCOMPARE(names.last().first().toString(),
             QStringLiteral("0xFFFF800012343008"));
    // Hovering a mirror tells what it is: the comment over its declaration,
    // the declaration, and where this line's spelling goes.
    const int load = int(source[16].indexOf(QStringLiteral("@__nd_codeptr_")));
    const QString hover = code->globalHoverText(16, load + 2);
    QVERIFY2(
        hover.startsWith(QStringLiteral(
            "NeverD's mirror of the 64 image bytes at 0xFFFF800012343000")),
        qPrintable(hover));
    QVERIFY2(hover.contains(
                 QStringLiteral("\n  +8 = 0xFFFF800012343008 data_slot\n")),
             qPrintable(hover));
    QVERIFY2(hover.contains(QStringLiteral(
                 "\n@__nd_codeptr_FFFF800012343000 = external global")),
             qPrintable(hover));
    QVERIFY2(hover.endsWith(
                 QStringLiteral("Double-click to go to 0xFFFF800012343008.")),
             qPrintable(hover));
    QVERIFY(code->globalHoverText(
                    18, int(source[18].indexOf(QStringLiteral("%slot"))))
                .isEmpty());
    // An image mirror stands for its first byte where declared, and for the
    // byte the load's constant offset reaches on the load.
    doubleClick(9, 9, QStringLiteral("@__nd_codeptr_"));
    QCOMPARE(names.size(), 3);
    QCOMPARE(names.last().first().toString(), hexAddress(Base + 0x3000));
    QTRY_COMPARE(bench.window->disassembly()->currentAddress(),
                 std::optional<Address>(Base + 0x3000));
    // A mirror a line reaches at two offsets: each spelling, its own.
    doubleClick(17, 17, QStringLiteral("@__nd_codeptr_"), 1);
    QCOMPARE(names.size(), 4);
    QCOMPARE(names.last().first().toString(), hexAddress(Base + 0x3018));
    QTRY_COMPARE(bench.window->disassembly()->currentAddress(),
                 std::optional<Address>(Base + 0x3018));
    doubleClick(16, 16, QStringLiteral("@__nd_codeptr_"));
    QCOMPARE(names.size(), 5);
    QCOMPARE(names.last().first().toString(), hexAddress(Base + 0x3008));
    QTRY_COMPARE(bench.window->disassembly()->currentAddress(),
                 std::optional<Address>(Base + 0x3008));
    QCOMPARE(code->function(), std::optional<Address>(Base + 0x140));
    for (const auto &row : messages)
      QVERIFY(
          !row.first().toString().startsWith(QStringLiteral("Cannot jump to")));
  }

  void cppPseudocodeRetainsASeparateCChoice() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("pseudocode-cpp.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    QTRY_VERIFY_WITH_TIMEOUT(!view->text()->loading() &&
                                 view->text()->language() ==
                                     QLatin1String("cpp"),
                             OpenTimeoutMs);
    QCOMPARE(view->chosenLanguage(), QStringLiteral("C++"));
    QTRY_COMPARE(bench.dockTitle(QStringLiteral("pseudocode-a")),
                 QStringLiteral("Pseudocode-A (C++)"));
    QVERIFY(view->text()->allText().contains(QStringLiteral("std::string")));
    QVERIFY(representationsOf(view).contains(QStringLiteral("c")));
    view->setRepresentation(QStringLiteral("c"));
    QTRY_VERIFY_WITH_TIMEOUT(!view->text()->loading() &&
                                 view->text()->language() == QLatin1String("c"),
                             OpenTimeoutMs);
    QVERIFY(!view->text()->allText().contains(QStringLiteral("std::string")));
    view->setRepresentation(QStringLiteral("source"));
    QTRY_VERIFY_WITH_TIMEOUT(!view->text()->loading() &&
                                 view->text()->language() ==
                                     QLatin1String("cpp"),
                             OpenTimeoutMs);
  }

  void pseudocodeOffersOnlyTheProgramsLanguages() {
    QTemporaryDir directory;
    const QStringList cOnly = {
        QStringLiteral("source"), QStringLiteral("llvmc"),
        QStringLiteral("low"),    QStringLiteral("med"),
        QStringLiteral("high"),   QStringLiteral("llvm")};
    {
      // A C program's pseudocode is C: no other language is offered.
      Workbench bench;
      bench.window->openFile(
          writeFixture(directory, QStringLiteral("pseudocode-import.bin")));
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      bench.window->disassembly()->navigate(Base + 0x140);
      QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                   std::optional<Address>(Base + 0x140));
      bench.action(ActionId::ViewPseudocode)->trigger();
      auto *view = bench.codeView(QStringLiteral("source"));
      QVERIFY(view);
      QTRY_VERIFY_WITH_TIMEOUT(!view->text()->loading() &&
                                   view->text()->lineCount() > 1,
                               OpenTimeoutMs);
      QCOMPARE(representationsOf(view), cOnly);
      QCOMPARE(view->text()->language(), QStringLiteral("c"));
      QCOMPARE(bench.dockTitle(QStringLiteral("pseudocode-a")),
               QStringLiteral("Pseudocode-A"));
    }
    // A Go program reads in Go, says so, and counts what it shows as C.
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("pseudocode-go.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY_WITH_TIMEOUT(settled(code) &&
                                 code->language() == QLatin1String("go"),
                             OpenTimeoutMs);
    QCOMPARE(representationsOf(view),
             QStringList({QStringLiteral("source"), QStringLiteral("c"),
                          QStringLiteral("llvmc"), QStringLiteral("low"),
                          QStringLiteral("med"), QStringLiteral("high"),
                          QStringLiteral("llvm")}));
    QVERIFY(code->allText().contains(QStringLiteral("func main.main()")));
    QVERIFY(code->status().contains(QStringLiteral("shown as C")));
    QTRY_COMPARE(bench.dockTitle(QStringLiteral("pseudocode-a")),
                 QStringLiteral("Pseudocode-A (Go)"));
  }

  void unknownEntryBrowsesMappedCodeAndShowsDiagnostics() {
    QTemporaryDir directory;
    const auto path =
        writeFixture(directory, QStringLiteral("unknown-entry.bin"));
    Workbench bench;
    QSignalSpy messages(&bench.session, &Session::message);
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QCOMPARE(bench.session.entryAddress(), Address(0));
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.window->disassembly()->currentAddress().has_value(),
        OpenTimeoutMs);
    QVERIFY(*bench.window->disassembly()->currentAddress() >= Base);
    QVERIFY(*bench.window->disassembly()->currentAddress() < Base + 0x3000);
    bool warned = false;
    for (const auto &message : messages)
      warned |= message.first().toString() ==
                QLatin1String("Fixture PE entry is unknown.");
    QVERIFY(warned);
    QCOMPARE(bench.session.entryAddress(), Address(0));
  }

  void fileDropOpensFromWorkbenchViews_data() {
    QTest::addColumn<QString>("targetName");
    for (const auto *name : {"window", "listing", "functions", "hex", "code",
                             "output", "command", "floating"})
      QTest::newRow(name) << QString::fromLatin1(name);
  }

  void fileDropOpensFromWorkbenchViews() {
    QFETCH(QString, targetName);
    QTemporaryDir directory;
    const auto path = writeFixture(
        directory, QString::fromUtf8("\u4e2d\u6587 space #% fixture.bin"));
    QVERIFY(!path.isEmpty());
    Workbench bench;
    QWidget *target = bench.window.get();
    if (targetName == QLatin1String("listing"))
      target = bench.window->disassembly()->listing()->viewport();
    else if (targetName == QLatin1String("functions"))
      target = bench.functions()->table()->viewport();
    else if (targetName == QLatin1String("hex"))
      target = bench.window->findChild<HexView *>()->viewport();
    else if (targetName == QLatin1String("code")) {
      // Code docks created after startup must accept file drops too.
      bench.window->openFile(writeFixture(directory, "first.bin"));
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      bench.window->disassembly()->navigate(Base + 0x140);
      QTRY_VERIFY_WITH_TIMEOUT(
          bench.window->disassembly()->currentFunction().has_value(),
          OpenTimeoutMs);
      bench.action(ActionId::ViewPseudocode)->trigger();
      // Where the listing's jump is still on its way, the window opens once
      // it lands (MainWindow::showPseudocode).
      QTRY_VERIFY_WITH_TIMEOUT(bench.codeView(QStringLiteral("source")),
                               OpenTimeoutMs);
      auto *view = bench.codeView(QStringLiteral("source"));
      target = view->text()->viewport();
    } else if (targetName == QLatin1String("output"))
      target = bench.window->findChild<OutputWindow *>()
                   ->findChild<QPlainTextEdit *>()
                   ->viewport();
    else if (targetName == QLatin1String("command"))
      target =
          bench.window->findChild<OutputWindow *>()->findChild<QLineEdit *>();
    else if (targetName == QLatin1String("floating")) {
      auto *dock = qobject_cast<KDDockWidgets::QtWidgets::DockWidget *>(
          bench.functions()->parentWidget());
      QVERIFY(dock);
      dock->setFloating(true);
      target = bench.functions()->table()->viewport();
      QVERIFY(target->window() != bench.window.get());
    }
    QVERIFY(target);
    // A new file asks how to load it first.
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.identifiesFiles(), OpenTimeoutMs);
    LoadDialogAcceptor loadDialogs;
    QVERIFY(dropFile(target, path));
    QTRY_COMPARE_WITH_TIMEOUT(bench.session.filePath(), path, OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QCOMPARE(loadDialogs.accepted(), 1);
    QVERIFY(QFileInfo::exists(path));
    if (targetName == QLatin1String("command"))
      QVERIFY(static_cast<QLineEdit *>(target)->text().isEmpty());
  }

  void fileDropRejectsInvalidInputs() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    Workbench bench;
    const QList<QList<QUrl>> rejected{
        {},
        {QUrl(QStringLiteral("https://example.com/fixture.bin"))},
        {QUrl::fromLocalFile(directory.path())},
        {QUrl::fromLocalFile(directory.filePath("missing.bin"))},
        {QUrl::fromLocalFile(path), QUrl::fromLocalFile(path)},
        {QUrl(QStringLiteral("file:relative.bin"))}};
    for (const auto &urls : rejected) {
      QMimeData mime;
      mime.setUrls(urls);
      QDragEnterEvent enter(QPoint(10, 10), Qt::CopyAction, &mime,
                            Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(bench.window.get(), &enter);
      QVERIFY(!enter.isAccepted());
    }
    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(path)});
    QDragEnterEvent moveOnly(QPoint(10, 10), Qt::MoveAction, &mime,
                             Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(bench.window.get(), &moveOnly);
    QVERIFY(!moveOnly.isAccepted());
    QMimeData text;
    text.setText(path);
    QDragEnterEvent plainText(QPoint(10, 10), Qt::CopyAction, &text,
                              Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(bench.window.get(), &plainText);
    QVERIFY(!plainText.isAccepted());
    QVERIFY(bench.session.filePath().isEmpty());
  }

  void workspacePresetsReuseViewsAndToggleBack() {
    QTemporaryDir directory;
    Workbench bench;
    auto *compare = bench.action(ActionId::WindowsLayoutCompare);
    auto *types = bench.action(ActionId::WindowsLayoutTypes);
    auto *previous = bench.action(ActionId::WindowsLayoutPrevious);
    QVERIFY(!compare->isEnabled() && !types->isEnabled() &&
            !previous->isEnabled());
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "panes.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *listing = bench.window->disassembly();
    listing->navigate(Base + 0x140);
    QTRY_COMPARE(listing->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    QTRY_VERIFY(ListingViewTestAccess::settled(*listing->listing()));
    auto *functions = bench.functions();
    auto *hex = bench.window->findChild<HexView *>();
    auto *output = bench.window->findChild<OutputWindow *>();
    QVERIFY(functions && hex && output);
    const auto geometry = bench.window->geometry();
    const auto address = listing->currentItem();
    const auto dirty = bench.session.dirty();
    bench.action(ActionId::WindowsLayoutReading)->trigger();
    QTRY_VERIFY(listing->isVisible() && functions->isVisible());
    QVERIFY(!output->isVisible() && !hex->isVisible());
    QVERIFY(previous->isEnabled());
    compare->trigger();
    QTRY_VERIFY(hex->isVisible() && listing->isVisible());
    QVERIFY(!functions->isVisible());
    QVERIFY(!bench.codeView(QStringLiteral("source")));
    types->trigger();
    auto *local = bench.window->findChild<LocalTypesView *>();
    auto *libraries = bench.window->findChild<TypeLibrariesView *>();
    QVERIFY(local && libraries);
    QTRY_VERIFY(local->isVisible());
    QVERIFY(bench.dockFor(libraries)->isOpen());
    previous->trigger();
    QTRY_VERIFY(hex->isVisible() && listing->isVisible());
    QVERIFY(!local->isVisible() && !libraries->isVisible());
    previous->trigger();
    QTRY_VERIFY(local->isVisible() && !hex->isVisible());
    previous->trigger();
    listing->focusContent();
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *code = bench.codeView(QStringLiteral("source"));
    QVERIFY(code);
    QTRY_VERIFY(settled(code->text()) && code->text()->lineCount() > 3);
    code->text()->setFocus();
    QTRY_VERIFY(code->text()->hasFocus());
    const auto function = code->text()->function();
    bench.action(ActionId::WindowsLayoutReading)->trigger();
    QVERIFY(!code->isVisible());
    compare->trigger();
    QTRY_VERIFY(listing->isVisible() && code->isVisible() && !hex->isVisible());
    QCOMPARE(code->text()->function(), function);
    QCOMPARE(listing->currentItem(), address);
    QCOMPARE(bench.session.dirty(), dirty);
    QCOMPARE(bench.window->geometry(), geometry);
    bench.action(ActionId::WindowsResetDesktop)->trigger();
    QTRY_VERIFY(output->isVisible() && functions->isVisible());
    QVERIFY(!previous->isEnabled());
  }

  void namedWorkspacesSurviveRestartWithoutReplacingTheDesktop() {
    QTemporaryDir directory;
    const auto desktop = directory.filePath("desktop.json");
    const QString name = QStringLiteral("整理 & 阅读/1");
    {
      Workbench first;
      first.window->setLayoutPath(desktop);
      first.action(ActionId::WindowsLayoutReading)->trigger();
      auto *save = first.action(ActionId::WindowsLayoutSave);
      QCOMPARE(answerLayoutPrompts(save, "  " + name + "  "), 1);
      QVERIFY(!QFile::exists(desktop));
      first.action(ActionId::WindowsResetDesktop)->trigger();
      QCOMPARE(answerLayoutPrompts(save, name), 2); // Cancel replacement.
      first.action(ActionId::WindowsSaveDesktop)->trigger();
      QVERIFY(QFile::exists(desktop));
    }
    Workbench bench;
    bench.window->setLayoutPath(desktop);
    auto *menu = bench.window->actions().menu("WorkspaceLayouts");
    auto *rename = bench.window->actions().menu("LayoutRename");
    auto *remove = bench.window->actions().menu("LayoutDelete");
    QVERIFY(menu && rename && remove);
    const auto find = [](QMenu *parent, const QString &name) -> QAction * {
      for (auto *item : parent->actions())
        if (item->data().toString() == name)
          return item;
      return nullptr;
    };
    emit menu->aboutToShow();
    auto *entry = find(menu, name);
    QVERIFY(entry && entry->text().contains("&&") && !entry->isChecked());
    auto *output = bench.window->findChild<OutputWindow *>();
    QVERIFY(output && output->isVisible());
    bench.window->resize(1240, 780);
    const auto frame = bench.window->geometry();
    entry->trigger();
    QTRY_VERIFY(!output->isVisible());
    QCOMPARE(bench.window->geometry(), frame);
    emit menu->aboutToShow();
    QVERIFY(find(menu, name) && find(menu, name)->isChecked());
    auto *previous = bench.action(ActionId::WindowsLayoutPrevious);
    previous->trigger();
    QTRY_VERIFY(output->isVisible());
    emit menu->aboutToShow();
    QVERIFY(find(rename, name));
    QCOMPARE(answerLayoutPrompts(find(rename, name), "Reading 2"), 1);
    previous->trigger();
    QTRY_VERIFY(!output->isVisible());
    emit menu->aboutToShow();
    QVERIFY(!find(menu, name));
    auto *renamed = find(menu, "Reading 2");
    QVERIFY(renamed && renamed->isChecked());
    bench.action(ActionId::WindowsLoadDesktop)->trigger();
    QTRY_VERIFY(output->isVisible());
    QVERIFY(!previous->isEnabled());
    renamed->trigger();
    QTRY_VERIFY(!output->isVisible()); // Rename must not save current changes.
    emit menu->aboutToShow();
    QVERIFY(find(remove, "Reading 2"));
    QCOMPARE(answerLayoutPrompts(find(remove, "Reading 2"), {}), 1);
    emit menu->aboutToShow();
    QVERIFY(find(remove, "Reading 2"));
    QCOMPARE(
        answerLayoutPrompts(find(remove, "Reading 2"), {}, QMessageBox::Yes),
        1);
    emit menu->aboutToShow();
    QVERIFY(!find(menu, "Reading 2"));
    QVERIFY(!rename->menuAction()->isVisible() &&
            !remove->menuAction()->isVisible());
    QVERIFY(!output->isVisible());
  }

  void namedWorkspaceDoesNotPersistTheFocusWindow() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "focus-panes.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *listing = bench.window->disassembly();
    listing->navigate(Base + 0x140);
    QTRY_COMPARE(listing->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    QTRY_VERIFY(ListingViewTestAccess::settled(*listing->listing()));
    auto *output = bench.window->findChild<OutputWindow *>();
    QVERIFY(output);
    bench.action(ActionId::WindowsLayoutReading)->trigger();
    auto *focus = bench.action(ActionId::ViewFocusMode);
    focus->trigger();
    QTRY_VERIFY(focus->isChecked() && listing->window() != bench.window.get());
    QCOMPARE(answerLayoutPrompts(bench.action(ActionId::WindowsLayoutSave),
                                 "Before focus"),
             1);
    QVERIFY(focus->isChecked());
    bench.action(ActionId::WindowsLayoutTypes)->trigger();
    QTRY_VERIFY(!focus->isChecked());
    auto *menu = bench.window->actions().menu("WorkspaceLayouts");
    QVERIFY(menu);
    emit menu->aboutToShow();
    QAction *saved = nullptr;
    for (auto *item : menu->actions())
      if (item->data().toString() == "Before focus")
        saved = item;
    QVERIFY(saved);
    saved->trigger();
    QTRY_VERIFY(listing->isVisible() && bench.functions()->isVisible());
    QCOMPARE(listing->window(), bench.window.get());
    QVERIFY(!output->isVisible());
    bench.window->openFile(writeFixture(directory, "new-panes.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(
        !bench.action(ActionId::WindowsLayoutPrevious)->isEnabled(),
        OpenTimeoutMs);
  }

  void unreadableWorkspaceCatalogIsNotOverwritten() {
    Workbench bench;
    QFile catalog(bench.layout.filePath("workspaces.json"));
    QVERIFY(catalog.open(QIODevice::WriteOnly));
    const QByteArray broken = R"({"incomplete":)";
    QCOMPARE(catalog.write(broken), broken.size());
    catalog.close();
    QCOMPARE(answerLayoutPrompts(bench.action(ActionId::WindowsLayoutSave),
                                 "Reading", QMessageBox::Ok),
             2);
    QVERIFY(catalog.open(QIODevice::ReadOnly));
    QCOMPARE(catalog.readAll(), broken);
  }

  void automaticLayoutsPreserveMainWindow_data() {
    QTest::addColumn<bool>("maximized");
    QTest::addColumn<bool>("startupDesktop");
    QTest::newRow("normal-startup") << false << true;
    QTest::newRow("maximized-startup") << true << true;
    QTest::newRow("normal-project") << false << false;
    QTest::newRow("maximized-project") << true << false;
  }

  void automaticLayoutsPreserveMainWindow() {
    QFETCH(bool, maximized);
    QFETCH(bool, startupDesktop);
    Theme::instance().apply();
    QTemporaryDir directory;
    const auto path = writeFixture(directory, "startup-layout.bin");
    const auto desktop = directory.filePath("desktop.json");
    {
      Workbench previous;
      previous.window->setLayoutPath(desktop);
      previous.window->setGeometry(QRect(80, 90, 1200, 760));
      // Model a desktop saved while maximized, including its restore frame.
      auto layout = QJsonDocument::fromJson(
                        KDDockWidgets::LayoutSaver().serializeLayout())
                        .object();
      auto windows = layout.value("mainWindows").toArray();
      auto window = windows[0].toObject();
      window.insert("windowState", int(Qt::WindowMaximized));
      window.insert("isVisible", true);
      windows[0] = window;
      layout.insert("mainWindows", windows);
      QFile file(desktop);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write(QJsonDocument(layout).toJson());
      QCOMPARE(ProjectDatabase::writeProjectFile(
                   path, ProjectDatabase::WorkbenchSuffix,
                   QJsonDocument(QJsonObject{{"desktop", layout}})),
               QString());
    }
    Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
    if (startupDesktop)
      bench.window->setLayoutPath(desktop);
    bench.window->setGeometry(QRect(140, 150, 1300, 780));
    if (maximized)
      bench.window->setWindowState(Qt::WindowMaximized);
    const auto geometry = bench.window->geometry();
    const auto state = bench.window->windowState();
    bench.window->initializeLayout();
    // The desktop must not expose an unfinished window or override the
    // geometry already selected by the application's startup settings.
    QVERIFY(!bench.window->isVisible());
    QCOMPARE(bench.window->geometry(), geometry);
    QCOMPARE(bench.window->windowState(), state);
    bench.window->showWorkbench();
    QVERIFY(QTest::qWaitForWindowExposed(bench.window.get()));
    QTRY_COMPARE(bench.window->windowHandle()->windowState(),
                 maximized ? Qt::WindowMaximized : Qt::WindowNoState);
    const auto shownGeometry = bench.window->geometry();
    int visibleMoves = 0;
    struct Observer : QObject {
      std::function<void(QEvent *)> Observe;
      bool eventFilter(QObject *, QEvent *event) override {
        Observe(event);
        return false;
      }
    } observer;
    observer.Observe = [&](QEvent *event) {
      if (event->type() == QEvent::Move || event->type() == QEvent::Resize ||
          event->type() == QEvent::WindowStateChange)
        ++visibleMoves;
    };
    bench.window->installEventFilter(&observer);
    LoadDialogAcceptor loads;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QTRY_VERIFY(ListingViewTestAccess::settled(
        *bench.window->disassembly()->listing()));
    QCOMPARE(bench.window->geometry(), shownGeometry);
    QCOMPARE(bench.window->windowState(), state);
    QCOMPARE(visibleMoves, 0);
  }

  void quickStartMinimizesAndReopens_data() {
    QTest::addColumn<bool>("greeting");
    QTest::newRow("startup") << true;
    QTest::newRow("workbench") << false;
  }

  void quickStartMinimizesAndReopens() {
    QFETCH(bool, greeting);
    Workbench bench(QString::fromLocal8Bit(TEST_WORKER), !greeting);
    bench.window->showQuickStart();
    auto *dialog = visibleQuickStart();
    QVERIFY(dialog);
    QVERIFY(!QApplication::activeModalWidget());
    QVERIFY(QTest::qWaitForWindowExposed(dialog));
    const auto size = dialog->size();
    auto *minimize = dialog->findChild<QAbstractButton *>("minimizeButton");
    QVERIFY(minimize && minimize->isVisible());
    QTest::mouseClick(minimize, Qt::LeftButton);
    QTRY_VERIFY(dialog->isMinimized());
    // File > Quick start must restore the existing window on every desktop.
    bench.window->showQuickStart();
    QTRY_VERIFY(!dialog->isMinimized());
    QCOMPARE(visibleQuickStart(), dialog);
    QCOMPARE(dialog->size(), size);
    QCOMPARE(bench.window->isVisible(), !greeting);
  }

  void quickStartReusesItsWindowAndClosesWithTheWorkbench() {
    Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
    bench.window->showQuickStart();
    QPointer<QuickStartDialog> dialog = visibleQuickStart();
    QVERIFY(dialog);
    QVERIFY(!QApplication::activeModalWidget());
    QVERIFY(!bench.window->isVisible());
    QVERIFY(!dialog->parentWidget());
    bench.window->showQuickStart();
    QCOMPARE(visibleQuickStart(), dialog.data());
    auto *go = buttonNamed(dialog, QStringLiteral("&Go"));
    QVERIFY(go);
    go->click();
    QTRY_VERIFY(bench.window->isVisible());
    QTRY_VERIFY(!dialog);
    bench.window->showQuickStart();
    dialog = visibleQuickStart();
    QVERIFY(dialog);
    QVERIFY(!QApplication::activeModalWidget());
    QCOMPARE(dialog->parentWidget(), bench.window.get());
    bench.window.reset();
    QVERIFY(!dialog);

    Workbench startup(QString::fromLocal8Bit(TEST_WORKER), false);
    startup.window->showQuickStart();
    dialog = visibleQuickStart();
    QVERIFY(dialog);
    startup.window.reset();
    QVERIFY(!dialog);
  }

  void quickStartQuitsWhileMinimized() {
#ifdef Q_OS_MACOS
    if (QGuiApplication::platformName() != QLatin1String("cocoa"))
      QSKIP("Requires Cocoa application termination");
    // Run a real application event loop in a child so AppKit termination cannot
    // stop the surrounding test runner or leave its workers behind.
    if (!qEnvironmentVariableIsSet("NEVERD_TEST_MINIMIZED_QUIT")) {
      QProcess child;
      auto environment = QProcessEnvironment::systemEnvironment();
      environment.insert(QStringLiteral("NEVERD_TEST_MINIMIZED_QUIT"),
                         QStringLiteral("1"));
      child.setProcessEnvironment(environment);
      child.setProcessChannelMode(QProcess::MergedChannels);
      child.start(QCoreApplication::applicationFilePath(),
                  {QStringLiteral("quickStartQuitsWhileMinimized")});
      QVERIFY(child.waitForFinished(NativeOpenTimeoutMs));
      const auto output = child.readAll();
      QVERIFY2(child.exitStatus() == QProcess::NormalExit &&
                   child.exitCode() == 0,
               output.constData());
      return;
    }
    Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
    bool minimized = false, timedOut = false;
    QTimer deadline;
    deadline.setSingleShot(true);
    connect(&deadline, &QTimer::timeout, this, [&] {
      timedOut = true;
      QCoreApplication::exit(1);
    });
    deadline.start(OpenTimeoutMs);
    QTimer::singleShot(0, this, [&] {
      auto *dialog = visibleQuickStart();
      QVERIFY(dialog);
      auto close = qScopeGuard([&] { dialog->close(); });
      auto *button = dialog->findChild<QAbstractButton *>("minimizeButton");
      QVERIFY(button && button->isVisible());
      QTest::mouseClick(button, Qt::LeftButton);
      QTRY_VERIFY(test::nativeWindowIsMinimized(*dialog));
      minimized = true;
      close.dismiss();
      test::quitNativeApplication();
    });
    bench.window->showQuickStart();
    const auto result = qApp->exec();
    QVERIFY(!timedOut);
    QVERIFY(minimized);
    QCOMPARE(result, 0);
#else
    QSKIP("Requires Cocoa application termination");
#endif
  }

  void quickStartRestoresFromTheDock_data() {
    QTest::addColumn<bool>("greeting");
    QTest::newRow("startup") << true;
    QTest::newRow("workbench") << false;
  }

  void quickStartRestoresFromTheDock() {
#ifdef Q_OS_MACOS
    if (QGuiApplication::platformName() != QLatin1String("cocoa"))
      QSKIP("Requires native Cocoa window minimization and application reopen");
    QFETCH(bool, greeting);
    Workbench bench(QString::fromLocal8Bit(TEST_WORKER), !greeting);
    bool exercised = false;
    QTimer::singleShot(0, this, [&] {
      auto *dialog = visibleQuickStart();
      QVERIFY(dialog);
      const auto close = qScopeGuard([&] { dialog->close(); });
      QVERIFY(activateTestWindow(dialog));
      // A direct widget click bypasses Cocoa's activation before native input.
      // Settle the first activation before testing a later Dock reopen.
      QTRY_COMPARE(QGuiApplication::applicationState(), Qt::ApplicationActive);
      auto *minimize = dialog->findChild<QAbstractButton *>("minimizeButton");
      QVERIFY(minimize && minimize->isVisible());
      const auto size = dialog->size();
      QTest::mouseClick(minimize, Qt::LeftButton);
      QTRY_VERIFY(test::nativeWindowIsMinimized(*dialog));
      QVERIFY(test::reopenNativeApplication());
      QTRY_VERIFY_WITH_TIMEOUT(!test::nativeWindowIsMinimized(*dialog), 3000);
      QTRY_VERIFY(dialog->isVisible() && !dialog->isMinimized());
      QCOMPARE(dialog->size(), size);
      QVERIFY(!test::hasNativeApplicationModalWindow());
      exercised = true;
    });
    bench.window->showQuickStart();
    QTRY_VERIFY(exercised);
#else
    QSKIP("Requires native Cocoa window minimization and application reopen");
#endif
  }

  void startupQuickStartDoesNotWaitForExposureOrWorker_data() {
    QTest::addColumn<bool>("go");
    QTest::newRow("close") << false;
    QTest::newRow("go") << true;
  }

  void startupQuickStartDoesNotWaitForExposureOrWorker() {
    QFETCH(bool, go);
    QTemporaryDir directory;
    Workbench bench(directory.filePath(QStringLiteral("missing-worker.exe")));
    // The initial exposure has already happened, and no engine can become
    // ready.
    QVERIFY(QTest::qWaitForWindowExposed(bench.window.get()));
    int shown = 0;
    bool clickedGo = false;
    QTimer close;
    connect(&close, &QTimer::timeout, this, [&] {
      auto *dialog = visibleQuickStart();
      if (!dialog)
        return;
      ++shown;
      if (go)
        for (auto *button : dialog->findChildren<QPushButton *>())
          if (button->text() == QStringLiteral("&Go")) {
            clickedGo = true;
            QTest::mouseClick(button, Qt::LeftButton);
            return;
          }
      dialog->reject();
    });
    close.start(5);
    bench.window->scheduleQuickStart();
    QTRY_COMPARE_WITH_TIMEOUT(shown, 1, 1000);
    QCOMPARE(clickedGo, go);
    QVERIFY(bench.window->isVisible());
    QVERIFY(bench.session.filePath().isEmpty());
    QVERIFY(!bench.session.loaded());
    QVERIFY(!QApplication::activeModalWidget());
    bench.window->hide();
    bench.window->show();
    QTest::qWait(50);
    QCOMPARE(shown, 1);
  }

  void openingAFileCancelsStartupQuickStart_data() {
    QTest::addColumn<QString>("mode");
    QTest::newRow("before-worker-ready") << QStringLiteral("open");
    QTest::newRow("drop-before-queued-dialog") << QStringLiteral("drop");
    QTest::newRow("already-loaded") << QStringLiteral("loaded");
  }

  void openingAFileCancelsStartupQuickStart() {
    QFETCH(QString, mode);
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    Workbench bench;
    if (mode == QLatin1String("drop"))
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.identifiesFiles(), OpenTimeoutMs);
    if (mode == QLatin1String("loaded")) {
      bench.window->openFile(path);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    }
    int shown = 0;
    QTimer dismiss;
    connect(&dismiss, &QTimer::timeout, this, [&] {
      if (auto *dialog = visibleQuickStart()) {
        ++shown;
        dialog->reject();
      }
    });
    dismiss.start(5);
    LoadDialogAcceptor loadDialogs;
    bench.window->scheduleQuickStart();
    if (mode == QLatin1String("drop"))
      QVERIFY(dropFile(bench.window.get(), path));
    else if (mode == QLatin1String("open"))
      bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    // Process the startup callback even when the session was already loaded.
    QTest::qWait(50);
    QCOMPARE(shown, 0);
    QCOMPARE(bench.session.filePath(), path);
    // Explicitly opening Quick Start from the menu still works in a project.
    QTimer::singleShot(0, bench.window.get(), [&] {
      if (auto *dialog = visibleQuickStart()) {
        ++shown;
        dialog->reject();
      }
    });
    bench.window->showQuickStart();
    QTRY_COMPARE(shown, 1);
    QVERIFY(bench.session.loaded());
  }

  void startupQuickStartGreetsAlone_data() {
    QTest::addColumn<QString>("choice");
    QTest::addColumn<QString>("button");
    QTest::newRow("go") << QStringLiteral("go") << QStringLiteral("&Go");
    QTest::newRow("escape") << QStringLiteral("escape") << QString();
    QTest::newRow("new") << QStringLiteral("new") << QStringLiteral("&New");
    QTest::newRow("previous")
        << QStringLiteral("previous") << QStringLiteral("&Previous");
    QTest::newRow("drop") << QStringLiteral("drop") << QString();
    QTest::newRow("close") << QStringLiteral("close") << QString();
  }

  void startupQuickStartGreetsAlone() {
    // As IDA's: a startup without a file shows the quick start alone, as a
    // window of its own.  The workbench lays out its desktop and shows once
    // the user chooses how to start; closing the quick start quits instead,
    // without ever showing it.
    QFETCH(QString, choice);
    QFETCH(QString, button);
    // The file-selection timer drives QFileDialog's widgets.
    const bool nativeDialogsDisabled =
        QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    const auto restoreDialogs = qScopeGuard([nativeDialogsDisabled] {
      QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs,
                                     nativeDialogsDisabled);
    });
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    QSettings().setValue(settings::RecentFiles, QStringList{path});
    const auto restore = qScopeGuard([] {
      QSettings().remove(settings::RecentFiles);
      QSettings().remove(settings::RecentOpened);
    });
    Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
    LoadDialogAcceptor loadDialogs;
    // New asks for the file in a dialog over the quick start.
    QTimer files;
    connect(&files, &QTimer::timeout, this, [&] {
      if (auto *dialog =
              qobject_cast<QFileDialog *>(QApplication::activeModalWidget())) {
        dialog->selectFile(path);
        // selectFile preserves the name while its editor has the focus.
        if (auto *name =
                dialog->findChild<QLineEdit *>(QStringLiteral("fileNameEdit")))
          name->setText(path);
        // As pressing Open does; QFileDialog keeps its override protected.
        static_cast<QDialog *>(dialog)->accept();
      }
    });
    files.start(10);
    bool answered = false, alone = false, dropped = false;
    QTimer answer;
    connect(&answer, &QTimer::timeout, this, [&] {
      auto *dialog = visibleQuickStart();
      if (!dialog || answered)
        return;
      answered = true;
      alone = dialog->isVisible() && !dialog->parentWidget() &&
              !bench.window->isVisible();
      if (!button.isEmpty()) {
        if (auto *start = buttonNamed(dialog, button))
          start->click();
      } else if (choice == QLatin1String("escape")) {
        QTest::keyClick(dialog, Qt::Key_Escape);
      } else if (choice == QLatin1String("drop")) {
        // The drop opens the file on the next event-loop turn.
        dropped = dropFile(dialog, path);
      }
      // Close, or end a choice that failed to answer.
      if (!dropped && dialog->isVisible())
        dialog->close();
    });
    answer.start(5);
    bool startupTimedOut = false;
    QString startupState;
    QTimer deadline;
    deadline.setSingleShot(true);
    connect(&deadline, &QTimer::timeout, this, [&] {
      startupTimedOut = true;
      auto *modal = QApplication::activeModalWidget();
      startupState = QStringLiteral("modal=%1 answered=%2")
                         .arg(modal ? modal->metaObject()->className() : "none")
                         .arg(answered);
      if (auto *file = qobject_cast<QFileDialog *>(modal)) {
        auto *name =
            file->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
        startupState += QStringLiteral(" directory=%1 selected=%2 field=%3")
                            .arg(file->directory().path(),
                                 file->selectedFiles().join(QLatin1Char(';')),
                                 name ? name->text() : QStringLiteral("none"));
      }
      if (modal)
        modal->close();
    });
    deadline.start(OpenTimeoutMs);
    bench.window->scheduleQuickStart();
    QTRY_VERIFY_WITH_TIMEOUT(answered, 1000);
    deadline.stop();
    QVERIFY2(!startupTimedOut, qPrintable(startupState));
    QVERIFY(alone);
    QVERIFY(!QApplication::activeModalWidget());
    if (choice == QLatin1String("close")) {
      QVERIFY(!bench.window->isVisible());
      return;
    }
    // A chosen file shows the workbench as it starts to load.
    QTRY_VERIFY_WITH_TIMEOUT(bench.window->isVisible(), OpenTimeoutMs);
    QVERIFY(bench.functions() && bench.functions()->isVisible());
    if (choice == QLatin1String("go") || choice == QLatin1String("escape")) {
      QVERIFY(bench.session.filePath().isEmpty());
      return;
    }
    QCOMPARE(dropped, choice == QLatin1String("drop"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QCOMPARE(QFileInfo(bench.session.filePath()).canonicalFilePath(),
             QFileInfo(path).canonicalFilePath());
  }

  void pdbQuestionAtStartupGreetsAlone() {
    // As the quick start: a PE named at startup asks whether to load the PDB
    // it names in a window of its own, and the workbench shows once the
    // user answered, as the file starts to load.
    QTemporaryDir directory;
    const auto path =
        writeFixture(directory, QStringLiteral("symbols-missing.bin"));
    Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
    bool answered = false, alone = false;
    QTimer answer;
    connect(&answer, &QTimer::timeout, this, [&] {
      auto *dialog =
          qobject_cast<PdbPromptDialog *>(QApplication::activeModalWidget());
      if (!dialog || answered)
        return;
      answered = true;
      alone = dialog->isVisible() && !dialog->parentWidget() &&
              !bench.window->isVisible();
      if (auto *no = dialog->findChild<QPushButton *>(QStringLiteral("no")))
        no->click();
    });
    answer.start(5);
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(answered, OpenTimeoutMs);
    QVERIFY(alone);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(bench.window->isVisible());
    QCOMPARE(bench.session.metadata()
                 .value("pdb")
                 .toObject()
                 .value("mode")
                 .toString(),
             QStringLiteral("none"));
  }

  void pdbQuestionOnlyForNewProjects_data() {
    QTest::addColumn<QString>("state");
    QTest::newRow("new") << QStringLiteral("new");
    QTest::newRow("project-folder") << QStringLiteral("folder");
    QTest::newRow("packed-database") << QStringLiteral("database");
    QTest::newRow("legacy-sidecar") << QStringLiteral("legacy");
  }

  void pdbQuestionOnlyForNewProjects() {
    QFETCH(QString, state);
    QTemporaryDir directory;
    const auto input =
        writeFixture(directory, QStringLiteral("symbols-missing.bin"));
    auto path = input;
    if (state == QLatin1String("folder")) {
      QCOMPARE(ProjectDatabase::writeProjectFile(
                   input, ProjectDatabase::BookmarksSuffix,
                   QJsonDocument(QJsonArray())),
               QString());
    } else if (state == QLatin1String("database")) {
      path = ProjectDatabase::pathFor(input);
      QCOMPARE(ProjectDatabase::save(path, input, {}), QString());
    } else if (state == QLatin1String("legacy")) {
      QFile sidecar(input + QStringLiteral(".neverd-annotations.json"));
      QVERIFY(sidecar.open(QIODevice::WriteOnly));
      QCOMPARE(sidecar.write("[]"), qint64(2));
    }
    Workbench bench;
    int questions = 0;
    QTimer answer;
    connect(&answer, &QTimer::timeout, this, [&] {
      auto *dialog =
          qobject_cast<PdbPromptDialog *>(QApplication::activeModalWidget());
      if (dialog) {
        ++questions;
        dialog->reject();
      }
    });
    answer.start(5);
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QTest::qWait(OfferWaitMs);
    const int expected = state == QLatin1String("new") ? 1 : 0;
    QCOMPARE(questions, expected);
    bench.session.closeFile();
    QTRY_VERIFY(!bench.session.loaded());
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QTest::qWait(OfferWaitMs);
    QCOMPARE(questions, expected);
  }

  void unattendedRunsAskNoPdbQuestion() {
    // A run nobody answers, such as a capture, loads as discovery finds.
    QTemporaryDir directory;
    const auto path =
        writeFixture(directory, QStringLiteral("symbols-missing.bin"));
    Workbench bench;
    bench.window->setAsksForDebugInfo(false);
    bool asked = false;
    QTimer watch;
    connect(&watch, &QTimer::timeout, this, [&] {
      if (qobject_cast<PdbPromptDialog *>(QApplication::activeModalWidget())) {
        asked = true;
        QApplication::activeModalWidget()->close();
      }
    });
    watch.start(5);
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    // Nor once the file lacks its PDB, which an answered run would offer.
    QTest::qWait(OfferWaitMs);
    QVERIFY(!asked);
  }

  void dwarfQuestionAtStartupGreetsAlone_data() {
    QTest::addColumn<QString>("fixture");
    QTest::addColumn<bool>("accept");
    QTest::addColumn<QString>("kind");
    QTest::newRow("embedded, yes") << QStringLiteral("dwarf-embedded.bin")
                                   << true << QStringLiteral("dwarf");
    QTest::newRow("embedded, no") << QStringLiteral("dwarf-embedded.bin")
                                  << false << QStringLiteral("none");
    QTest::newRow("split, no")
        << QStringLiteral("dwarf-split.bin") << false << QStringLiteral("none");
  }

  void dwarfQuestionAtStartupGreetsAlone() {
    // As IDA asks "Load DWARF debug information?": an image with DWARF asks
    // in a window of its own before it loads, names the file that holds the
    // DWARF when that is not the input, and No opens it without the DWARF.
    QFETCH(QString, fixture);
    QFETCH(bool, accept);
    QFETCH(QString, kind);
    QTemporaryDir directory;
    const auto path = writeFixture(directory, fixture);
    const bool split = fixture == QLatin1String("dwarf-split.bin");
    if (split)
      QVERIFY(!writeFixture(directory, fixture + QStringLiteral(".debug"))
                   .isEmpty());
    Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
    bool answered = false, alone = false, named = false;
    QTimer answer;
    connect(&answer, &QTimer::timeout, this, [&] {
      auto *dialog =
          qobject_cast<DwarfPromptDialog *>(QApplication::activeModalWidget());
      if (!dialog || answered)
        return;
      answered = true;
      alone = dialog->isVisible() && !dialog->parentWidget() &&
              !bench.window->isVisible();
      named = dialog->findChild<QLabel *>(QStringLiteral("path")) != nullptr;
      if (auto *button = dialog->findChild<QPushButton *>(
              accept ? QStringLiteral("yes") : QStringLiteral("no")))
        button->click();
    });
    answer.start(5);
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(answered, OpenTimeoutMs);
    QVERIFY(alone);
    QCOMPARE(named, split);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(bench.window->isVisible());
    const auto metadata = bench.session.metadata();
    QCOMPARE(metadata.value("debug_info").toObject().value("kind").toString(),
             kind);
    QCOMPARE(metadata.value("dwarf").toObject().value("mode").toString(),
             accept ? QString() : QStringLiteral("none"));
  }

  void unattendedRunsAskNoDwarfQuestion() {
    // A capture or benchmark reads the DWARF that discovery finds.
    QTemporaryDir directory;
    const auto path =
        writeFixture(directory, QStringLiteral("dwarf-embedded.bin"));
    Workbench bench;
    bench.window->setAsksForDebugInfo(false);
    bool asked = false;
    QTimer watch;
    connect(&watch, &QTimer::timeout, this, [&] {
      if (qobject_cast<DwarfPromptDialog *>(
              QApplication::activeModalWidget())) {
        asked = true;
        QApplication::activeModalWidget()->close();
      }
    });
    watch.start(5);
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(!asked);
    QCOMPARE(bench.session.metadata()
                 .value("debug_info")
                 .toObject()
                 .value("kind")
                 .toString(),
             QStringLiteral("dwarf"));
  }

  void declinedDwarfStaysDeclinedInTheProject() {
    // The answer is kept with the project, as IDA keeps it in its database:
    // reopening the project asks nothing and reads no DWARF.
    QTemporaryDir directory;
    const auto path =
        writeFixture(directory, QStringLiteral("dwarf-embedded.bin"));
    const auto database = ProjectDatabase::pathFor(path);
    {
      Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
      QTimer answer;
      connect(&answer, &QTimer::timeout, this, [&] {
        if (auto *dialog = qobject_cast<DwarfPromptDialog *>(
                QApplication::activeModalWidget()))
          if (auto *no = dialog->findChild<QPushButton *>(QStringLiteral("no")))
            no->click();
      });
      answer.start(5);
      bench.window->openFile(path);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      answer.stop();
      // The answer is the project's as soon as it is given, in a file
      // beside the binary rather than a database.
      const auto debug =
          QJsonDocument::fromJson(readAll(path + ".neverd/debug.json"))
              .object();
      QCOMPARE(debug.value("dwarf").toObject().value("mode").toString(),
               QStringLiteral("none"));
      QVERIFY(!bench.session.dirty());
    }
    QVERIFY(!QFileInfo::exists(database));
    Workbench bench;
    bool asked = false;
    QTimer watch;
    connect(&watch, &QTimer::timeout, this, [&] {
      if (auto *dialog = qobject_cast<DwarfPromptDialog *>(
              QApplication::activeModalWidget())) {
        asked = true;
        dialog->close();
      }
    });
    watch.start(5);
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(!asked);
    const auto metadata = bench.session.metadata();
    QCOMPARE(metadata.value("dwarf").toObject().value("mode").toString(),
             QStringLiteral("none"));
    QVERIFY(metadata.value("debug_info").toObject().value("kind").toString() !=
            QLatin1String("dwarf"));
  }

  /// Write \p text as the MAP beside the fixture \p fixture in \p directory.
  static bool writeMapBeside(const QTemporaryDir &directory,
                             const QString &fixture, const QByteArray &text) {
    QFile map(directory.filePath(QFileInfo(fixture).completeBaseName() +
                                 QStringLiteral(".map")));
    return map.open(QIODevice::WriteOnly) && map.write(text) == text.size();
  }

  void mapQuestionAtStartupGreetsAlone_data() {
    QTest::addColumn<QByteArray>("map");
    QTest::addColumn<bool>("accept");
    QTest::addColumn<QString>("kind");
    QTest::addColumn<QString>("mode");
    QTest::newRow("same build, yes") << QByteArray("same build") << true
                                     << QStringLiteral("map") << QString();
    QTest::newRow("same build, no")
        << QByteArray("same build") << false << QStringLiteral("none")
        << QStringLiteral("none");
    QTest::newRow("other build, yes")
        << QByteArray("other build") << true << QStringLiteral("map")
        << QStringLiteral("unchecked");
  }

  void mapQuestionAtStartupGreetsAlone() {
    // An image no PDB or DWARF describes asks before it loads the MAP beside
    // it, in a window of its own that says which linker wrote the MAP and
    // whether it is of the input's build; one of another build defaults to
    // No, and Yes still loads it, as the user chose.
    QFETCH(QByteArray, map);
    QFETCH(bool, accept);
    QFETCH(QString, kind);
    QFETCH(QString, mode);
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("map.bin"));
    QVERIFY(writeMapBeside(directory, QStringLiteral("map.bin"), map));
    Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
    bool answered = false, alone = false, cautious = false;
    QString description;
    QTimer answer;
    connect(&answer, &QTimer::timeout, this, [&] {
      auto *dialog =
          qobject_cast<MapPromptDialog *>(QApplication::activeModalWidget());
      if (!dialog || answered)
        return;
      answered = true;
      alone = dialog->isVisible() && !dialog->parentWidget() &&
              !bench.window->isVisible();
      if (auto *label =
              dialog->findChild<QLabel *>(QStringLiteral("description")))
        description = label->text();
      if (auto *no = dialog->findChild<QPushButton *>(QStringLiteral("no")))
        cautious = no->isDefault();
      if (auto *button = dialog->findChild<QPushButton *>(
              accept ? QStringLiteral("yes") : QStringLiteral("no")))
        button->click();
    });
    answer.start(5);
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(answered, OpenTimeoutMs);
    QVERIFY(alone);
    QCOMPARE(cautious, map == "other build");
    QVERIFY2(description.startsWith(QLatin1String("link.exe MAP, 3 names.")),
             qPrintable(description));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(bench.window->isVisible());
    const auto metadata = bench.session.metadata();
    QCOMPARE(metadata.value("debug_info").toObject().value("kind").toString(),
             kind);
    QCOMPARE(metadata.value("map").toObject().value("mode").toString(), mode);
  }

  void unattendedRunsAskNoMapQuestion() {
    // A capture or benchmark reads the MAP that discovery finds.
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("map.bin"));
    QVERIFY(writeMapBeside(directory, QStringLiteral("map.bin"), "same build"));
    Workbench bench;
    bench.window->setAsksForDebugInfo(false);
    bool asked = false;
    QTimer watch;
    connect(&watch, &QTimer::timeout, this, [&] {
      if (qobject_cast<MapPromptDialog *>(QApplication::activeModalWidget())) {
        asked = true;
        QApplication::activeModalWidget()->close();
      }
    });
    watch.start(5);
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(!asked);
    QCOMPARE(bench.session.metadata()
                 .value("debug_info")
                 .toObject()
                 .value("kind")
                 .toString(),
             QStringLiteral("map"));
  }

  void anAcceptedPdbLeavesTheMapUnasked() {
    // A PDB outranks the MAP beside the PE: once the user takes the PDB,
    // the MAP is not asked about, and the open reads no MAP before the PDB.
    QTemporaryDir directory;
    const auto path =
        writeFixture(directory, QStringLiteral("symbols-local.bin"));
    QFile pdb(directory.filePath(QStringLiteral("fixture.pdb")));
    QVERIFY(pdb.open(QIODevice::WriteOnly));
    pdb.write("matching fixture PDB");
    pdb.close();
    QVERIFY(writeMapBeside(directory, QStringLiteral("symbols-local.bin"),
                           "same build"));
    Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
    bool answeredPdb = false, askedMap = false;
    QTimer answer;
    connect(&answer, &QTimer::timeout, this, [&] {
      auto *modal = QApplication::activeModalWidget();
      if (auto *dialog = qobject_cast<PdbPromptDialog *>(modal)) {
        answeredPdb = true;
        if (auto *yes = dialog->findChild<QPushButton *>(QStringLiteral("yes")))
          yes->click();
      } else if (qobject_cast<MapPromptDialog *>(modal)) {
        askedMap = true;
        modal->close();
      }
    });
    answer.start(5);
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(answeredPdb);
    QVERIFY(!askedMap);
    const auto debug = bench.session.metadata().value("debug_info").toObject();
    QCOMPARE(debug.value("kind").toString(), QStringLiteral("pdb"));
    QVERIFY(debug.value("files").toArray().isEmpty());
  }

  void declinedMapStaysDeclinedInTheProject() {
    // The project keeps the answer, as it keeps the DWARF one: reopening it
    // asks nothing and reads no MAP.
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("map.bin"));
    QVERIFY(writeMapBeside(directory, QStringLiteral("map.bin"), "same build"));
    const auto database = ProjectDatabase::pathFor(path);
    {
      Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
      QTimer answer;
      connect(&answer, &QTimer::timeout, this, [&] {
        if (auto *dialog = qobject_cast<MapPromptDialog *>(
                QApplication::activeModalWidget()))
          if (auto *no = dialog->findChild<QPushButton *>(QStringLiteral("no")))
            no->click();
      });
      answer.start(5);
      bench.window->openFile(path);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      answer.stop();
      // The answer is the project's as soon as it is given, in a file
      // beside the binary rather than a database.
      const auto debug =
          QJsonDocument::fromJson(readAll(path + ".neverd/debug.json"))
              .object();
      QCOMPARE(debug.value("map").toObject().value("mode").toString(),
               QStringLiteral("none"));
      QVERIFY(!bench.session.dirty());
    }
    QVERIFY(!QFileInfo::exists(database));
    Workbench bench;
    bool asked = false;
    QTimer watch;
    connect(&watch, &QTimer::timeout, this, [&] {
      if (auto *dialog = qobject_cast<MapPromptDialog *>(
              QApplication::activeModalWidget())) {
        asked = true;
        dialog->close();
      }
    });
    watch.start(5);
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(!asked);
    const auto metadata = bench.session.metadata();
    QCOMPARE(metadata.value("map").toObject().value("mode").toString(),
             QStringLiteral("none"));
    QVERIFY(metadata.value("debug_info").toObject().value("kind").toString() !=
            QLatin1String("map"));
  }

  void loadFileOffersTheDebugFilesTheImageCanHave() {
    // File, Load file offers a PDB for a PE, DWARF for an ELF or Mach-O
    // image, and a MAP for any image; a chosen MAP loads beside the image's
    // other debug information.
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("map.bin"));
    QFile map(directory.filePath(QStringLiteral("chosen.map")));
    QVERIFY(map.open(QIODevice::WriteOnly));
    map.write("same build");
    map.close();
    Workbench bench;
    bench.window->setAsksForDebugInfo(false);
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *loadMap = bench.action(ActionId::FileLoadMap);
    auto *loadDwarf = bench.action(ActionId::FileLoadDwarf);
    QVERIFY(loadMap && loadDwarf);
    QTRY_VERIFY(loadMap->isEnabled());
    QCOMPARE(loadDwarf->isEnabled(),
             bench.session.format() == QLatin1String("ELF") ||
                 bench.session.format() == QLatin1String("Mach-O"));
    QSignalSpy changed(&bench.session, &Session::functionsChanged);
    bench.session.loadMap({{"path", map.fileName()}, {"mode", "checked"}});
    QTRY_COMPARE_WITH_TIMEOUT(changed.size(), 1, OpenTimeoutMs);
    const auto metadata = bench.session.metadata();
    QCOMPARE(metadata.value("map").toObject().value("mode").toString(),
             QStringLiteral("checked"));
    const auto files =
        metadata.value("debug_info").toObject().value("files").toArray();
    QCOMPARE(files.size(), 1);
    QCOMPARE(files.first().toObject().value("kind").toString(),
             QStringLiteral("map"));
  }

  void symbolQuestionAtStartupGreetsAlone_data() {
    QTest::addColumn<bool>("accept");
    QTest::newRow("yes") << true;
    QTest::newRow("no") << false;
  }

  void symbolQuestionAtStartupGreetsAlone() {
    // Anyone can write names into a symbol table: an image with one asks
    // before it loads, in a window of its own that shows the first names it
    // holds, and No reads the image as if stripped, its functions unnamed.
    QFETCH(bool, accept);
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("symtab.bin"));
    Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
    bool answered = false, alone = false;
    QString shown;
    QTimer answer;
    connect(&answer, &QTimer::timeout, this, [&] {
      auto *dialog = qobject_cast<SymbolTablePromptDialog *>(
          QApplication::activeModalWidget());
      if (!dialog || answered)
        return;
      answered = true;
      alone = dialog->isVisible() && !dialog->parentWidget() &&
              !bench.window->isVisible();
      if (auto *names = dialog->findChild<QLabel *>(QStringLiteral("names")))
        shown = names->toolTip();
      if (auto *button = dialog->findChild<QPushButton *>(
              accept ? QStringLiteral("yes") : QStringLiteral("no")))
        button->click();
    });
    answer.start(5);
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(answered, OpenTimeoutMs);
    QVERIFY(alone);
    QCOMPARE(shown, QStringLiteral("function_0\nfunction_1\nfunction_2"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(bench.window->isVisible());
    QCOMPARE(bench.session.metadata()
                 .value("symbols")
                 .toObject()
                 .value("mode")
                 .toString(),
             accept ? QString() : QStringLiteral("none"));
    // The function after the entry, which the analysis names "start" when
    // nothing else does, has only the table's name.
    auto &model = bench.functions()->model();
    QTRY_VERIFY(!model.rowObject(1).isEmpty());
    const QString second = model.rowObject(1).value("name").toString();
    QVERIFY2(accept ? second == QLatin1String("function_1")
                    : second.startsWith(QLatin1String("sub_")),
             qPrintable(second));
  }

  void unattendedRunsAskNoSymbolQuestion() {
    // A capture or benchmark reads the image's symbol table.
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("symtab.bin"));
    Workbench bench;
    bench.window->setAsksForDebugInfo(false);
    bool asked = false;
    QTimer watch;
    connect(&watch, &QTimer::timeout, this, [&] {
      if (qobject_cast<SymbolTablePromptDialog *>(
              QApplication::activeModalWidget())) {
        asked = true;
        QApplication::activeModalWidget()->close();
      }
    });
    watch.start(5);
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(!asked);
    QVERIFY(bench.session.metadata().value("symbols").isNull());
  }

  void declinedSymbolTableStaysDeclinedInTheProject() {
    // The project keeps the answer, as it keeps the DWARF one: reopening it
    // asks nothing and still reads the image as if stripped.
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("symtab.bin"));
    const auto database = ProjectDatabase::pathFor(path);
    {
      Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
      QTimer answer;
      connect(&answer, &QTimer::timeout, this, [&] {
        if (auto *dialog = qobject_cast<SymbolTablePromptDialog *>(
                QApplication::activeModalWidget()))
          if (auto *no = dialog->findChild<QPushButton *>(QStringLiteral("no")))
            no->click();
      });
      answer.start(5);
      bench.window->openFile(path);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      answer.stop();
      // The answer is the project's as soon as it is given, in a file
      // beside the binary rather than a database.
      const auto debug =
          QJsonDocument::fromJson(readAll(path + ".neverd/debug.json"))
              .object();
      QCOMPARE(debug.value("symbols").toObject().value("mode").toString(),
               QStringLiteral("none"));
      QVERIFY(!bench.session.dirty());
    }
    QVERIFY(!QFileInfo::exists(database));
    Workbench bench;
    bool asked = false;
    QTimer watch;
    connect(&watch, &QTimer::timeout, this, [&] {
      if (auto *dialog = qobject_cast<SymbolTablePromptDialog *>(
              QApplication::activeModalWidget())) {
        asked = true;
        dialog->close();
      }
    });
    watch.start(5);
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(!asked);
    QCOMPARE(bench.session.metadata()
                 .value("symbols")
                 .toObject()
                 .value("mode")
                 .toString(),
             QStringLiteral("none"));
  }

  void quickStartShowsRecentFilesAndStartsAsChosen() {
    // As IDA's Quick start: New, Go and Previous, the recent files and
    // whether it greets the next start.  Each recent file shows its format,
    // name, folder and when it was last opened.
    QTemporaryDir directory;
    const QString elf = directory.filePath(QStringLiteral("program"));
    {
      QFile file(elf);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write(QByteArray("\x7F"
                            "ELF\x02\x01\x01\0",
                            8));
    }
    const QString missing = directory.filePath(QStringLiteral("gone.bin"));
    QSettings().setValue(settings::RecentFiles, QStringList{elf, missing});
    QSettings().setValue(settings::RecentOpened,
                         QVariantMap{{elf, QDateTime::currentDateTime()}});
    const auto restore = qScopeGuard([] {
      QSettings().remove(settings::RecentFiles);
      QSettings().remove(settings::RecentOpened);
      QSettings().remove(settings::QuickStart);
      QSettings().remove(settings::QuickStartSize);
    });

    QuickStartDialog dialog(noFile);
    auto *recent =
        dialog.findChild<QListWidget *>(QStringLiteral("quickStartRecent"));
    QVERIFY(recent);
    QCOMPARE(recent->count(), 2);
    QCOMPARE(recent->item(0)->text(), QStringLiteral("program"));
    QCOMPARE(recent->item(0)->data(Qt::UserRole + 1).toString(),
             QStringLiteral("ELF"));
    QVERIFY(recent->item(0)
                ->data(Qt::UserRole + 3)
                .toString()
                .startsWith(QStringLiteral("Today, ")));
    QCOMPARE(recent->item(1)->data(Qt::UserRole + 3).toString(),
             QStringLiteral("Missing"));

    // Delete forgets the selected file.
    recent->setCurrentRow(1);
    QTest::keyClick(recent, Qt::Key_Delete);
    QCOMPARE(recent->count(), 1);
    QCOMPARE(QSettings().value(settings::RecentFiles).toStringList(),
             QStringList{elf});

    // Display at startup is the setting the next start reads.
    auto *atStartup = dialog.findChild<QCheckBox *>();
    QVERIFY(atStartup && atStartup->isChecked());
    atStartup->setChecked(false);
    QVERIFY(!QSettings().value(settings::QuickStart, true).toBool());

    // Previous loads the selected file.
    QPushButton *previous = nullptr;
    for (auto *button : dialog.findChildren<QPushButton *>())
      if (button->text() == QStringLiteral("&Previous"))
        previous = button;
    QVERIFY(previous && previous->isEnabled() && previous->isDefault());
    recent->setCurrentRow(0);
    previous->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(dialog.start(), QuickStartDialog::Start::Previous);
    QCOMPARE(dialog.file(), elf);
  }

  void quickStartOffersAChoiceForMissingFiles() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("gone & back.bin"));
    const QString replacement = directory.filePath(QStringLiteral("other.bin"));
    QVERIFY(QFile(replacement).open(QIODevice::WriteOnly));
    const QStringList files{replacement, path};
    QSettings().setValue(settings::RecentFiles, files);
    const auto restore = qScopeGuard([] {
      QSettings().remove(settings::RecentFiles);
      QSettings().remove(settings::QuickStartSize);
    });

    int requests = 0;
    QString chosen;
    const auto pick = [&](QWidget *) {
      ++requests;
      return chosen;
    };
    QuickStartDialog start(pick);
    start.show();
    QVERIFY(QTest::qWaitForWindowExposed(&start));
    auto *list = start.findChild<QListWidget *>();
    auto *pickFile =
        start.findChild<QToolButton *>(QStringLiteral("quickStartChooseFile"));
    auto *count = start.findChild<QLabel *>(QStringLiteral("quickStartCount"));
    QVERIFY(list && pickFile && count);
    QVERIFY(!pickFile->isVisible());
    const auto geometry = list->geometry();
    list->setCurrentRow(1);
    QTRY_VERIFY(pickFile->isVisible());
    QCOMPARE(list->geometry(), geometry);
    QVERIFY(!pickFile->accessibleName().isEmpty());
    QVERIFY(list->currentItem()
                ->data(Qt::AccessibleDescriptionRole)
                .toString()
                .contains(path));

    // Cancelling the picker leaves both the history and the selection alone.
    QTest::keyClick(list, Qt::Key_Return);
    QCOMPARE(requests, 1);
    QVERIFY(start.isVisible());
    QCOMPARE(list->currentRow(), 1);
    QCOMPARE(start.start(), QuickStartDialog::Start::None);
    QCOMPARE(QSettings().value(settings::RecentFiles).toStringList(), files);
    chosen = replacement;
    pickFile->click();
    QCOMPARE(start.start(), QuickStartDialog::Start::New);
    QCOMPARE(start.file(), replacement);
    QCOMPARE(QSettings().value(settings::RecentFiles).toStringList(), files);

    // Previous checks again rather than trusting the startup snapshot.
    QuickStartDialog restored(pick);
    auto *recent = restored.findChild<QListWidget *>();
    QVERIFY(recent);
    recent->setCurrentRow(1);
    QVERIFY(QFile(path).open(QIODevice::WriteOnly));
    auto *previous = buttonNamed(&restored, QStringLiteral("&Previous"));
    QVERIFY(previous);
    previous->click();
    QCOMPARE(restored.start(), QuickStartDialog::Start::Previous);
    QCOMPARE(restored.file(), path);
    QCOMPARE(requests, 2);

    QuickStartDialog empty(noFile);
    auto *history = empty.findChild<QListWidget *>();
    auto *newFile = buttonNamed(&empty, QStringLiteral("&New"));
    auto *total = empty.findChild<QLabel *>(QStringLiteral("quickStartCount"));
    QVERIFY(history && newFile && total);
    QTest::keyClick(history, Qt::Key_Delete);
    QCOMPARE(total->text(), empty.locale().toString(1));
    QTest::keyClick(history, Qt::Key_Delete);
    QVERIFY(total->text().isEmpty());
    QVERIFY(newFile->isDefault());
  }

  void aboutShowsCreditsAndCopiesOnlyBuildInfo() {
    Workbench bench;
    bench.action(ActionId::HelpAbout)->trigger();
    QTRY_VERIFY(visibleDialog(QStringLiteral("aboutDialog")));
    auto *dialog = visibleDialog(QStringLiteral("aboutDialog"));
    auto *buttons = dialog->findChild<QDialogButtonBox *>();
    auto *copy =
        dialog->findChild<QToolButton *>(QStringLiteral("aboutCopyVersion"));
    QVERIFY(copy && !copy->accessibleName().isEmpty() && buttons);
    QVERIFY(buttons->button(QDialogButtonBox::Ok)->isDefault());
    QString links;
    for (auto *label : dialog->findChildren<QLabel *>())
      if (label->openExternalLinks())
        links += label->text();
    QVERIFY(links.contains(
        QStringLiteral("https://github.com/microsoft/vscode-codicons")));
    QVERIFY(links.contains(
        QStringLiteral("https://creativecommons.org/licenses/by/4.0/")));
    QVERIFY(
        links.contains(QStringLiteral("https://github.com/NeverSight/NeverD")));

    // Only write to the isolated test clipboard, never a desktop session.
    if (QGuiApplication::platformName() == QStringLiteral("offscreen")) {
      copy->setFocus();
      QTest::keyClick(copy, Qt::Key_Space);
      QCOMPARE(QApplication::clipboard()->text(),
               QStringLiteral("NeverD %1\nQt %2 · %3")
                   .arg(QCoreApplication::applicationVersion(),
                        QString::fromLatin1(qVersion()),
                        QSysInfo::buildCpuArchitecture()));
      QVERIFY(dialog->isVisible());
    }
    dialog->reject();
  }

  void quickStartKeysFollowTheTranslatedAccessKeys() {
    // A translation moves a button's access key, and the key that presses
    // it without Alt and its key cap move with it: French "&Continuer"
    // takes C, and G no longer works on one's own.
    class French final : public QTranslator {
    public:
      bool isEmpty() const override { return false; }
      QString translate(const char *context, const char *source, const char *,
                        int) const override {
        if (qstrcmp(context, "neverd::gui::QuickStartDialog") == 0 &&
            qstrcmp(source, "&Go") == 0)
          return QStringLiteral("&Continuer");
        return {};
      }
    } french;
    QCoreApplication::installTranslator(&french);
    const auto restore =
        qScopeGuard([&] { QCoreApplication::removeTranslator(&french); });
    const auto pick = [](QWidget *) { return QString(); };

    QuickStartDialog ignored(pick);
    ignored.show();
    QVERIFY(QTest::qWaitForWindowExposed(&ignored));
    QVERIFY(activateTestWindow(&ignored));
    QTest::keyClick(&ignored, Qt::Key_G);
    QVERIFY(ignored.isVisible());
    QCOMPARE(ignored.start(), QuickStartDialog::Start::None);

    QuickStartDialog dialog(pick);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    QVERIFY(activateTestWindow(&dialog));
    QVERIFY(buttonNamed(&dialog, QStringLiteral("&Continuer")));
    QTest::keyClick(&dialog, Qt::Key_C);
    QVERIFY(!dialog.isVisible());
    QCOMPARE(dialog.start(), QuickStartDialog::Start::Go);
  }

  void quickStartWidensForALongerTranslation() {
    // A translation longer than English, here the longest catalog's, widens
    // the side rather than cut the action's description off.
    class German final : public QTranslator {
    public:
      bool isEmpty() const override { return false; }
      QString translate(const char *context, const char *source, const char *,
                        int) const override {
        if (qstrcmp(context, "neverd::gui::QuickStartDialog") == 0 &&
            qstrcmp(source, "Load the selected recent file") == 0)
          return QStringLiteral("Ausgewählte zuletzt verwendete Datei laden");
        return {};
      }
    } german;
    QCoreApplication::installTranslator(&german);
    const auto restore =
        qScopeGuard([&] { QCoreApplication::removeTranslator(&german); });
    QuickStartDialog dialog([](QWidget *) { return QString(); });
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    // Even at its smallest the dialog keeps the side's width.
    dialog.resize(dialog.minimumSize());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
    const auto actions =
        dialog.findChildren<QPushButton *>(QStringLiteral("quickStartAction"));
    QCOMPARE(actions.size(), 3);
    for (const auto *action : actions)
      QVERIFY2(
          action->width() >= action->sizeHint().width(),
          qPrintable(QStringLiteral("%1: %2 < %3, side %4, font %5, dpi %6")
                         .arg(action->text())
                         .arg(action->width())
                         .arg(action->sizeHint().width())
                         .arg(action->parentWidget()->width())
                         .arg(action->font().toString())
                         .arg(action->logicalDpiX())));
    QVERIFY(actions.front()->parentWidget()->width() > 300);
  }

  void quickStartAsksForANewFileOverItself() {
    // New asks for the file over the quick start, which stays when the user
    // cancels.  Escape works on one's own as Go does; only closing the
    // window leaves the start unchosen.
    QWidget *askedOver = nullptr;
    QString picked;
    const auto pick = [&](QWidget *parent) {
      askedOver = parent;
      return picked;
    };
    QuickStartDialog dialog(pick);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *newButton = buttonNamed(&dialog, QStringLiteral("&New"));
    QVERIFY(newButton);
    newButton->click();
    QVERIFY(askedOver == &dialog);
    QVERIFY(dialog.isVisible());
    QCOMPARE(dialog.start(), QuickStartDialog::Start::None);
    picked = QStringLiteral("/data/program");
    newButton->click();
    QVERIFY(!dialog.isVisible());
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(dialog.start(), QuickStartDialog::Start::New);
    QCOMPARE(dialog.file(), picked);

    QuickStartDialog escaped(pick);
    escaped.show();
    QVERIFY(QTest::qWaitForWindowExposed(&escaped));
    QTest::keyClick(&escaped, Qt::Key_Escape);
    QVERIFY(!escaped.isVisible());
    QCOMPARE(escaped.start(), QuickStartDialog::Start::Go);

    QuickStartDialog closed(pick);
    closed.show();
    QVERIFY(QTest::qWaitForWindowExposed(&closed));
    QVERIFY(closed.close());
    QCOMPARE(closed.result(), int(QDialog::Rejected));
    QCOMPARE(closed.start(), QuickStartDialog::Start::None);
  }

  void quickStartResizesAndRemembersItsSize() {
    QSettings().remove(settings::QuickStartSize);
    const auto restore =
        qScopeGuard([] { QSettings().remove(settings::QuickStartSize); });
    QuickStartDialog dialog(noFile);
    dialog.resize(dialog.minimumSize());
    dialog.move(20, 20);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *recent =
        dialog.findChild<QListWidget *>(QStringLiteral("quickStartRecent"));
    auto *action =
        dialog.findChild<QPushButton *>(QStringLiteral("quickStartAction"));
    QVERIFY(recent && action);
    QVERIFY(dialog.findChild<TitleBar *>());
    QVERIFY(!dialog.isSizeGripEnabled());
    const QSize initialSize = dialog.size();
    const QSize initialListSize = recent->size();
    const QSize actionSize = action->size();

    // Native edge gestures are covered by the shared frame tests. Here the
    // dialog's content and saved size must follow the resulting geometry.
    dialog.resize(initialSize + QSize(24, 24));
    QTRY_VERIFY(dialog.width() > initialSize.width());
    QTRY_VERIFY(dialog.height() > initialSize.height());
    const QSize chosenSize = dialog.size();
    QCOMPARE(recent->size() - initialListSize, chosenSize - initialSize);
    QCOMPARE(action->size(), actionSize);

    dialog.showDropTarget(true);
    auto *drop =
        dialog.findChild<QWidget *>(QStringLiteral("quickStartDropTarget"));
    QVERIFY(drop && drop->isVisible());
    QCOMPARE(drop->geometry(), dialog.rect());
    dialog.resize(initialSize);
    QCOMPARE(drop->geometry(), dialog.rect());
    dialog.showDropTarget(false);
    dialog.resize(chosenSize);
    QTest::keyClick(&dialog, Qt::Key_Escape);

    QuickStartDialog reopened(noFile);
    QCOMPARE(reopened.size(), chosenSize);
    reopened.resize(1, 1);
    QCOMPARE(reopened.size(), reopened.minimumSize());
  }

  void fileDropOpensFromQuickStart() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    QTimer drag;
    bool accepted = false;
    connect(&drag, &QTimer::timeout, this, [&] {
      auto *dialog = visibleQuickStart();
      if (!dialog)
        return;
      drag.stop();
      accepted = dropFile(dialog, path);
      if (!accepted)
        dialog->reject();
    });
    drag.start(10);
    bench.window->showQuickStart();
    QTRY_VERIFY(accepted);
    QTRY_COMPARE_WITH_TIMEOUT(bench.session.filePath(), path, OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(!QApplication::activeModalWidget());
  }

  void quickStartShowsWhatADropWouldDo() {
    // A file dragged over the quick start shows that a drop opens it, until
    // it leaves; a folder, which cannot open, shows nothing.
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    Workbench bench;
    QTimer drag;
    bool shown = false, hidden = false, folderShown = true;
    connect(&drag, &QTimer::timeout, this, [&] {
      auto *dialog = visibleQuickStart();
      if (!dialog)
        return;
      drag.stop();
      auto *target =
          dialog->findChild<QWidget *>(QStringLiteral("quickStartDropTarget"));
      const auto enter = [dialog](const QString &dragged) {
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(dragged)});
        QDragEnterEvent event(QPoint(10, 10), Qt::CopyAction, &mime,
                              Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(dialog, &event);
      };
      QDragLeaveEvent leave;
      enter(path);
      shown = target && target->isVisible();
      QApplication::sendEvent(dialog, &leave);
      hidden = target && !target->isVisible();
      enter(directory.path());
      folderShown = target && target->isVisible();
      dialog->reject();
    });
    drag.start(10);
    bench.window->showQuickStart();
    QTRY_VERIFY(shown);
    QVERIFY(hidden);
    QVERIFY(!folderShown);
  }

  void reloadReadsTheInputFileAgainWithItsSavedComments() {
    // As IDA's File, Load file, Reload the input file: a fresh worker reads
    // the file again, with the comments that were saved; unsaved ones go
    // when the user discards them.
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.session.setComment(Base, QStringLiteral("saved comment"));
    QTRY_VERIFY(bench.session.dirty());
    bench.session.save();
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(path + ".neverd/annotations.json"),
                             OpenTimeoutMs);
    QTRY_VERIFY(!bench.session.dirty());
    bench.session.setComment(Base + 0x140, QStringLiteral("unsaved comment"));
    QTRY_VERIFY(bench.session.dirty());

    const quint64 epoch = bench.session.epoch();
    LoadDialogAcceptor loadDialogs;
    QTimer discard;
    bool prompted = false;
    connect(&discard, &QTimer::timeout, this, [&] {
      if (auto *box =
              qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
        prompted = true;
        box->button(QMessageBox::Discard)->click();
      }
    });
    discard.start(10);
    bench.action(ActionId::FileReload)->trigger();
    QTRY_VERIFY(prompted);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded() &&
                                 bench.session.epoch() != epoch,
                             OpenTimeoutMs);
    QCOMPARE(bench.session.filePath(), path);
    QVERIFY(!bench.session.dirty());
    const auto saved = readAll(path + ".neverd/annotations.json");
    QVERIFY(saved.contains("saved comment"));
    QVERIFY(!saved.contains("unsaved comment"));
    auto *log = bench.window->findChild<OutputWindow *>()
                    ->findChild<QPlainTextEdit *>();
    QVERIFY(log);
    QTRY_VERIFY(
        log->toPlainText().contains(QStringLiteral("Reloaded the input file")));
  }

  void commentsCommittedAheadOfAnEditAreNotASave() {
    // A comment stays staged until it is saved.  An edit the worker refuses
    // over staged comments commits them first, one more step written behind
    // the reply as the edit is, which the files then hold.  The user did not
    // save: nothing says so, and Save still answers once the files hold it.
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *log = bench.window->findChild<OutputWindow *>()
                    ->findChild<QPlainTextEdit *>();
    QVERIFY(log);
    const auto saved = QStringLiteral("Project changes saved");
    bench.session.setComment(Base, QStringLiteral("committed ahead"));
    QTRY_VERIFY(bench.session.dirty());
    bench.session.rename(Base + 16, QStringLiteral("after_the_comment"));
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.dirty() &&
                                 !bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(readAll(path + ".neverd/annotations.json")
                                     .contains("committed ahead") &&
                                 readAll(path + ".neverd/renames.json")
                                     .contains("after_the_comment"),
                             OpenTimeoutMs);
    QVERIFY(!log->toPlainText().contains(saved));
    bench.session.setComment(Base, QStringLiteral("saved by the user"));
    QTRY_VERIFY(bench.session.dirty());
    bench.session.save();
    QTRY_VERIFY_WITH_TIMEOUT(log->toPlainText().contains(saved), OpenTimeoutMs);
    QVERIFY(readAll(path + ".neverd/annotations.json")
                .contains("saved by the user"));
  }

  void anUndoAskedBeforeTheHistoryIsReadWaitsForIt() {
    // The session reads the history after each edit.  Undo asked before that
    // read is back, as a script that makes an edit and takes it back at once
    // asks, is taken once the history says there is a step, rather than
    // refused by the history from before the edit.
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    QVERIFY(!bench.session.canUndo());
    bool asked = false, known = true;
    connect(&bench.session, &Session::renamed, &bench.session,
            [&](Address, const QString &) {
              if (std::exchange(asked, true))
                return;
              // The rename is taken, and its history is yet to be read.
              known = bench.session.canUndo();
              bench.session.undo();
            });
    bench.session.rename(Base + 16, QStringLiteral("taken_back_at_once"));
    QTRY_VERIFY_WITH_TIMEOUT(asked, OpenTimeoutMs);
    QVERIFY(!known);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.canRedo() &&
                                 !bench.session.canUndo() &&
                                 !bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(
        !readAll(path + ".neverd/renames.json").contains("taken_back_at_once"),
        OpenTimeoutMs);
    // A step no history read is on its way for is refused as before: once
    // what the session reads behind the edits is in, nothing has changed.
    bench.session.undo();
    QTest::qWait(50);
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.queries().hasPending(),
                             OpenTimeoutMs);
    QVERIFY(bench.session.canRedo() && !bench.session.canUndo());
    QVERIFY(
        !readAll(path + ".neverd/renames.json").contains("taken_back_at_once"));
  }

  void undoTakesBackANameAfterAComment() {
    // As IDA's Undo does: a name, then a comment, then Undo twice takes back
    // the comment and then the name, the staged comments committed on the way
    // rather than blocking the second step.
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *log = bench.window->findChild<OutputWindow *>()
                    ->findChild<QPlainTextEdit *>();
    QVERIFY(log);
    const auto settled = [&] {
      return !bench.session.queries().hasPending() &&
             bench.session.history().contains("cursor");
    };
    bench.session.rename(Base + 16, QStringLiteral("taken_back_name"));
    QTRY_VERIFY_WITH_TIMEOUT(settled() && bench.session.canUndo(),
                             OpenTimeoutMs);
    bench.session.setComment(Base, QStringLiteral("taken back comment"));
    QTRY_VERIFY_WITH_TIMEOUT(settled() && bench.session.dirty(), OpenTimeoutMs);
    const auto steps = bench.session.history().value("cursor").toInt();
    bench.session.undo();
    QTRY_VERIFY_WITH_TIMEOUT(
        settled() &&
            bench.session.history().value("cursor").toInt() == steps - 1,
        OpenTimeoutMs);
    bench.session.undo();
    QTRY_VERIFY_WITH_TIMEOUT(
        settled() &&
            bench.session.history().value("cursor").toInt() == steps - 2,
        OpenTimeoutMs);
    QVERIFY(!log->toPlainText().contains(QStringLiteral("staged annotations")));
    QTRY_VERIFY_WITH_TIMEOUT(
        !readAll(path + ".neverd/renames.json").contains("taken_back_name"),
        OpenTimeoutMs);
    QVERIFY(!readAll(path + ".neverd/annotations.json")
                 .contains("taken back comment"));
  }

  void fileInAReadOnlyFolderKeepsItsProjectInTheDataDirectory() {
    // IDA asks for another place for its database when the input's folder
    // is read-only.  The workbench opens the file anyway: its database,
    // sidecars and lock sit in the user's data directory, beside a copy.
    QTemporaryDir data;
    const QByteArray dataHome = qgetenv("XDG_DATA_HOME");
    qputenv("XDG_DATA_HOME", data.path().toUtf8());
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    QFile::setPermissions(directory.path(),
                          QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    const auto restore = qScopeGuard([&] {
      QFile::setPermissions(directory.path(), QFileDevice::ReadOwner |
                                                  QFileDevice::WriteOwner |
                                                  QFileDevice::ExeOwner);
      if (dataHome.isNull())
        qunsetenv("XDG_DATA_HOME");
      else
        qputenv("XDG_DATA_HOME", dataHome);
    });
    if (QFileInfo(directory.path()).isWritable())
      QSKIP("This user can write to a read-only folder");
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QCOMPARE(bench.session.projectPath(), path);
    const QString copy = bench.session.filePath();
    // XDG_DATA_HOME moves the data directory on Linux; macOS and Windows
    // keep their own, which Qt names.
    QVERIFY2(copy.startsWith(QStandardPaths::writableLocation(
                 QStandardPaths::AppLocalDataLocation)),
             qPrintable(copy));
    QVERIFY2(!copy.startsWith(directory.path()), qPrintable(copy));
    QCOMPARE(readAll(copy), readAll(path));
    auto *log = bench.window->findChild<OutputWindow *>()
                    ->findChild<QPlainTextEdit *>();
    QVERIFY(log);
    QTRY_VERIFY(log->toPlainText().contains(
        QStringLiteral("is in a folder you cannot write to")));

    bench.session.setComment(Base, QStringLiteral("kept elsewhere"));
    QTRY_VERIFY(bench.session.dirty());
    bench.session.save();
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(copy + ".neverd/annotations.json"),
                             OpenTimeoutMs);
    QVERIFY(!QFile::exists(path + ".neverd/annotations.json"));
    QTRY_VERIFY(!bench.session.dirty());

    // Reloading reads the file the user opened, with what was saved.
    const quint64 epoch = bench.session.epoch();
    LoadDialogAcceptor loadDialogs;
    bench.action(ActionId::FileReload)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded() &&
                                 bench.session.epoch() != epoch,
                             OpenTimeoutMs);
    QCOMPARE(bench.session.projectPath(), path);
    QCOMPARE(bench.session.filePath(), copy);
    QVERIFY(
        readAll(copy + ".neverd/annotations.json").contains("kept elsewhere"));
  }

  void fileDropKeepsUnsavedChangesWhenCancelled() {
    QTemporaryDir directory;
    const auto first = writeFixture(directory, QStringLiteral("first.bin"));
    const auto second = writeFixture(directory, QStringLiteral("second.bin"));
    Workbench bench;
    bench.window->openFile(first);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.session.setComment(Base, QStringLiteral("unsaved comment"));
    QTRY_VERIFY(bench.session.dirty());
    LoadDialogAcceptor loadDialogs;
    QTimer cancel;
    bool prompted = false;
    connect(&cancel, &QTimer::timeout, this, [&] {
      if (auto *box =
              qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
        prompted = true;
        box->reject();
      }
    });
    cancel.start(10);
    QVERIFY(dropFile(bench.window.get(), second));
    QTRY_VERIFY(prompted);
    QCOMPARE(bench.session.filePath(), first);
    QVERIFY(bench.session.loaded());
    QVERIFY(bench.session.dirty());
  }

  void init() { stalePaints_ = PaintCheck::stalePaints(); }

  void cleanup() {
    // No view kept a row that another state of it had painted.
    if (PaintCheck::stalePaints() != stalePaints_)
      if (const auto captures =
              qEnvironmentVariable("NEVERD_GUI_TEST_CAPTURES");
          !captures.isEmpty()) {
        const QString stem =
            captures + '/' + QLatin1String(QTest::currentTestFunction());
        PaintCheck::lastKept().save(stem + QStringLiteral("-kept.png"));
        PaintCheck::lastAfresh().save(stem + QStringLiteral("-afresh.png"));
      }
    QCOMPARE(PaintCheck::stalePaints(), stalePaints_);
  }

  void initTestCase() {
    QVERIFY(settingsDirectory_.isValid());
    // The views that repaint rows of themselves are compared, at each paint,
    // with all of themselves painted afresh.
    PaintCheck::setEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("NeverDTests"));
    QCoreApplication::setApplicationName(QStringLiteral("WorkbenchTests"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       settingsDirectory_.path());
    // A test binary is no workbench to start again: what replaces a program
    // does so here, and the test of the new instance turns this back on.
    QSettings().setValue(settings::OpenInNewInstance, false);
    // How the workbench starts, before a test of fast pseudocode turns it on.
    startedFast_ = SourceDefaults::instance().fast();
    configureDocking();
    WindowFrame::frameDialogs(*qApp);
    if (privateWayland()) {
      QTRY_VERIFY_WITH_TIMEOUT(
          privateShell(QStringLiteral("if (Main.layoutManager._startingUp) "
                                      "throw Error('desktop starting');")),
          NativeOpenTimeoutMs);
      QVERIFY(privateShell(QStringLiteral(
          "global.neverdWorkbenchPointer = "
          "imports.gi.Clutter.get_default_backend().get_default_seat()"
          ".create_virtual_device(imports.gi.Clutter.InputDeviceType.POINTER_"
          "DEVICE); global.neverdWorkbenchPointer.notify_absolute_motion("
          "imports.gi.GLib.get_monotonic_time(), global.stage.width / 2, "
          "global.stage.height / 2); Main.overview.hide();")));
    }
  }

  void appearanceChoicesPreviewOnlyUntilAccepted_data() {
    QTest::addColumn<int>("command");
    QTest::newRow("colors") << int(ActionId::OptionsColors);
    QTest::newRow("general") << int(ActionId::OptionsGeneral);
    QTest::newRow("font") << int(ActionId::OptionsFont);
  }

  void appearanceChoicesPreviewOnlyUntilAccepted() {
    QFETCH(int, command);
    Workbench bench;
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto font = theme.codeFont();
    const auto restore = qScopeGuard([&] {
      theme.setChoice(choice);
      if (theme.codeFont() != font)
        theme.setCodeFont(font);
    });
    auto *listing = bench.window->disassembly()->listing();
    listing->setShowPrefixes(false);
    const bool general = ActionId(command) == ActionId::OptionsGeneral;
    const bool fonts = ActionId(command) == ActionId::OptionsFont;
    const auto target =
        theme.dark() ? Theme::Choice::Light : Theme::Choice::Dark;
    const auto savedTheme = QSettings().value("appearance/theme");
    const auto savedFont = QSettings().value("appearance/codeFont");
    const int size = QFontInfo(font).pointSize() + 2;
    QSignalSpy changed(&theme, &Theme::changed);
    for (const bool accept : {false, true}) {
      bool inspected = false;
      QTimer::singleShot(0, this, [&] {
        auto *dialog = visibleDialog();
        QVERIFY(dialog);
        // Never leave the modal loop open on a failed assertion.
        auto close = qScopeGuard([&] { dialog->reject(); });
        auto *sample = dialog->findChild<QWidget *>("appearancePreview");
        QVERIFY(sample && sample->isVisible());
        QVERIFY(!sample->accessibleName().isEmpty());
        const auto first = sample->grab().toImage();
        if (fonts) {
          auto *picker = qobject_cast<QFontDialog *>(dialog);
          QVERIFY(picker);
          auto larger = font;
          larger.setPointSize(size);
          picker->setCurrentFont(larger);
        } else {
          auto *options = dialog->findChild<QComboBox *>("appearanceTheme");
          QVERIFY(options);
          options->setCurrentIndex(options->findData(int(target)));
        }
        const auto second = sample->grab().toImage();
        QVERIFY(first != second);
        if (general) {
          auto *prefix = dialog->findChild<QCheckBox *>("optionsShowPrefixes");
          auto *bytes = dialog->findChild<QSpinBox *>();
          QVERIFY(prefix && !prefix->isChecked() && bytes);
          prefix->click();
          const auto addressed = sample->grab().toImage();
          QVERIFY(addressed != second);
          const int original = bytes->value();
          bytes->setValue(original ? 0 : 3);
          QVERIFY(sample->grab().toImage() != addressed);
          bytes->setValue(original);
          QVERIFY(!listing->showsPrefixes());
        }
        QCOMPARE(changed.count(), 0);
        QCOMPARE(theme.choice(), choice);
        QCOMPARE(theme.codeFont(), font);
        QCOMPARE(QSettings().value("appearance/theme"), savedTheme);
        QCOMPARE(QSettings().value("appearance/codeFont"), savedFont);
        inspected = true;
        if (accept) {
          close.dismiss();
          dialog->accept();
        }
      });
      bench.action(ActionId(command))->trigger();
      QVERIFY(inspected);
      QCOMPARE(listing->showsPrefixes(), general && accept);
      QCOMPARE(theme.choice(), accept && !fonts ? target : choice);
      QCOMPARE(QFontInfo(theme.codeFont()).pointSize(),
               accept && fonts ? size : QFontInfo(font).pointSize());
      QCOMPARE(changed.count(), int(accept));
    }
  }

  void windowChromeLeavesRoomToType() {
    Workbench bench;
    // The window manager resizes the window from its edges.
    QVERIFY(!bench.window->statusBar()->isSizeGripEnabled());
    // Input dialogs leave room for a full name, comment or expression.
    QInputDialog input(bench.window.get());
    input.show();
    QVERIFY(QTest::qWaitForWindowExposed(&input));
    QVERIFY2(input.width() >= 420, qPrintable(QString::number(input.width())));
  }

  void localTypesPageAndLocateBeyondTheFirstPage() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("local-types-pages.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.action(ActionId::ViewLocalTypes)->trigger();
    auto *types = bench.window->findChild<LocalTypesView *>();
    QVERIFY(types);
    auto *list = types->findChild<QTreeView *>("localTypesList");
    auto *previous = types->findChild<QToolButton *>("localTypesPreviousPage");
    auto *next = types->findChild<QToolButton *>("localTypesNextPage");
    auto *page = types->findChild<QSpinBox *>("localTypesPage");
    auto *filter = types->findChild<QLineEdit *>("localTypesFilter");
    QVERIFY(list && previous && next && page && filter);
    QTRY_COMPARE(list->model()->rowCount(), 256);
    QTRY_VERIFY(next->isEnabled());
    QVERIFY(previous->isVisible() && next->isVisible() && page->isVisible());
    const int listTop = list->mapTo(types, QPoint()).y();
    QVERIFY(page->mapTo(types, QPoint()).y() > listTop);
    auto *summary = types->findChild<QLabel *>("localTypesSummary");
    auto *details = types->findChild<QToolButton *>("localTypesDetails");
    auto *sources = types->findChild<QLabel *>("localTypesSources");
    QVERIFY(summary && details && sources);
    QVERIFY(summary->text().contains("1–256"));
    QVERIFY(details->isVisible() && !details->accessibleName().isEmpty());
    QVERIFY(!sources->isVisible() && !sources->text().isEmpty());
    QVERIFY(!summary->text().contains(sources->text()));
    const auto name = types->currentType();
    details->setFocus();
    QTest::keyClick(details, Qt::Key_Space);
    QTRY_VERIFY(sources->isVisible());
    QCOMPARE(types->currentType(), name);
    QCOMPARE(list->mapTo(types, QPoint()).y(), listTop);
    details->click();
    QVERIFY(!sources->isVisible());
    next->click();
    QTRY_COMPARE(list->model()->index(0, 1).data().toString(),
                 QStringLiteral("PageType253"));
    types->showType(QStringLiteral("PageType599"));
    QTRY_COMPARE(types->currentType(), QStringLiteral("PageType599"));
    QTRY_VERIFY(!next->isEnabled());
    auto *layout = types->findChild<QTreeWidget *>("localTypesLayout");
    QVERIFY(layout);
    QTRY_COMPARE(layout->topLevelItemCount(), 1);
    emit layout->itemDoubleClicked(layout->topLevelItem(0), 0);
    QTRY_COMPARE(types->currentType(), QStringLiteral("_DEVICE"));
    types->showType(QStringLiteral("PageType599"));
    QTRY_COMPARE(types->currentType(), QStringLiteral("PageType599"));
    filter->setText(QStringLiteral("PageType598"));
    QTRY_COMPARE(list->model()->rowCount(), 1);
    QTRY_COMPARE(list->model()->index(0, 1).data().toString(),
                 QStringLiteral("PageType598"));
    // Filtering away the other pages gives their space to the list without
    // moving the first row under the pointer.
    QVERIFY(!previous->isVisible() && !next->isVisible() && !page->isVisible());
    QCOMPARE(list->mapTo(types, QPoint()).y(), listTop);
    details->click();
    QVERIFY(sources->isVisible());
    filter->setText(QStringLiteral("not_a_real_type_name"));
    QTRY_VERIFY(summary->text().contains("not_a_real_type_name"));
    QVERIFY(!sources->isVisible() && !details->isVisible());
    types->showType(QStringLiteral("_DEVICE"));
    QTRY_COMPARE(types->currentType(), QStringLiteral("_DEVICE"));
    QTRY_VERIFY(next->isVisible() && next->isEnabled());
    QCOMPARE(page->value(), 1);
  }

  void localTypesLayOutAndRenderTheProgramsTypes() {
    QTemporaryDir directory;
    // A choice kept before exact widths became the default starts over.
    QSettings().setValue(QStringLiteral("localTypes/spelling"),
                         QStringLiteral("ida"));
    QSettings().setValue(QStringLiteral("localTypes/luaSpelling"),
                         QStringLiteral("windows"));
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("local-types.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.action(ActionId::ViewLocalTypes)->trigger();
    auto *types = bench.window->findChild<LocalTypesView *>();
    QVERIFY(types);
    auto *list =
        types->findChild<QTreeView *>(QStringLiteral("localTypesList"));
    auto *layout =
        types->findChild<QTreeWidget *>(QStringLiteral("localTypesLayout"));
    auto *source =
        types->findChild<QPlainTextEdit *>(QStringLiteral("localTypesSource"));
    auto *filter =
        types->findChild<QLineEdit *>(QStringLiteral("localTypesFilter"));
    QVERIFY(list && layout && source && filter);
    QTRY_COMPARE(list->model()->rowCount(), 3);
    // The filter has the focus, as IDA's quick filter does.
    QTRY_VERIFY(filter->hasFocus());
    auto *origin = types->findChild<QComboBox *>("localTypesOrigin");
    auto *summary = types->findChild<QLabel *>("localTypesSummary");
    QVERIFY(origin && !origin->hasFrame());
    QVERIFY(origin->findData(QStringLiteral("btf")) >= 0);
    QVERIFY(summary && summary->wordWrap() &&
            summary->property("statusLine").toBool());

    // The list leaves the ordinal and the member count out until asked.
    auto *listHeader = list->header();
    QVERIFY(listHeader->isSectionHidden(0));
    QVERIFY(!listHeader->isSectionHidden(1));
    QVERIFY(listHeader->isSectionHidden(4));

    // A record shows its members, the padding between and the union it
    // holds, the union's bitfield at its bit: where each lies first, as a
    // memory map reads, the tree in the member's column.
    types->showType(QStringLiteral("_DEVICE"));
    QTRY_COMPARE(types->currentType(), QStringLiteral("_DEVICE"));
    QTRY_COMPARE(layout->topLevelItemCount(), 4);
    QCOMPARE(layout->headerItem()->text(0), QStringLiteral("Offset"));
    QCOMPARE(layout->headerItem()->text(2), QStringLiteral("Member"));
    QCOMPARE(layout->treePosition(), 2);
    QCOMPARE(layout->columnCount(), 4);
    QCOMPARE(layout->topLevelItem(0)->text(2), QStringLiteral("Type"));
    QCOMPARE(layout->topLevelItem(1)->text(2), QStringLiteral("(padding)"));
    QCOMPARE(layout->topLevelItem(1)->text(1), QStringLiteral("0x6"));
    QCOMPARE(layout->topLevelItem(3)->text(2), QStringLiteral("union"));
    QCOMPARE(layout->topLevelItem(3)->child(1)->text(0),
             QStringLiteral("0x18.0"));
    QCOMPARE(layout->topLevelItem(3)->child(1)->text(1), QStringLiteral(":1"));
    // What only source takes is not on the layout's options.
    auto *dependencies = types->findChild<QCheckBox *>();
    QVERIFY(dependencies);
    for (auto *box : types->findChildren<QCheckBox *>())
      if (box->text() != QLatin1String("Hex offsets"))
        QVERIFY2(box->isHidden(), qPrintable(box->text()));

    // A member's type opens on a double click; Back returns.
    auto *links = layout->topLevelItem(2);
    QCOMPARE(links->text(2), QStringLiteral("Links"));
    emit layout->itemDoubleClicked(links, 0);
    QTRY_COMPARE(types->currentType(), QStringLiteral("_LIST_ENTRY"));
    QTest::keyClick(layout, Qt::Key_Escape);
    QTRY_COMPARE(types->currentType(), QStringLiteral("_DEVICE"));

    // The source in the language of its tab, with the options asked: C/C++
    // shows C, and each language chooses among its own spellings, apart
    // from the others'.
    auto *spelling =
        types->findChild<QComboBox *>(QStringLiteral("localTypesSpelling"));
    QVERIFY(spelling);
    QVERIFY(!spelling->hasFrame());
    const auto choices = [spelling] {
      QStringList ids;
      for (int index = 0; index < spelling->count(); ++index)
        ids.append(spelling->itemData(index).toString());
      return ids;
    };
    // Exact widths come first, every language's default.
    const QStringList twoSpellings{QStringLiteral("portable"),
                                   QStringLiteral("windows")};
    types->setPage(2);
    QTRY_VERIFY(source->toPlainText().startsWith(
        QStringLiteral("// language rust spelling portable")));
    QVERIFY(!spelling->isHidden());
    QCOMPARE(choices(), twoSpellings);
    spelling->setCurrentIndex(1);
    QTRY_VERIFY(source->toPlainText().startsWith(
        QStringLiteral("// language rust spelling windows")));
    types->setPage(3);
    QTRY_VERIFY(source->toPlainText().startsWith(
        QStringLiteral("// language go spelling portable")));
    QVERIFY(!spelling->isHidden());
    QCOMPARE(choices(), twoSpellings);
    QCOMPARE(spelling->itemText(0), QStringLiteral("Exact widths (uint32)"));
    spelling->setCurrentIndex(1);
    QTRY_VERIFY(source->toPlainText().startsWith(
        QStringLiteral("// language go spelling windows")));
    // Python renders through ctypes, with its own two spellings.
    types->setPage(4);
    QTRY_VERIFY(source->toPlainText().startsWith(
        QStringLiteral("// language python spelling portable")));
    QVERIFY(!spelling->isHidden());
    QCOMPARE(choices(), twoSpellings);
    QCOMPARE(spelling->itemText(0), QStringLiteral("Exact widths (c_uint32)"));
    // JavaScript whose JSDoc TypeScript checks, as one tab.
    const auto *tabBar =
        types->findChild<QTabBar *>(QStringLiteral("localTypesTabs"));
    QVERIFY(tabBar);
    QCOMPARE(tabBar->tabText(5), QStringLiteral("JS/TS"));
    types->setPage(5);
    QTRY_VERIFY(source->toPlainText().startsWith(
        QStringLiteral("// language javascript spelling portable")));
    QCOMPARE(choices(), twoSpellings);
    QCOMPARE(spelling->itemText(0),
             QStringLiteral("JavaScript types (number, bigint)"));
    // Lua, whose spelling names the C types its comments give.
    QCOMPARE(tabBar->tabText(6), QStringLiteral("Lua"));
    types->setPage(6);
    QTRY_VERIFY(source->toPlainText().startsWith(
        QStringLiteral("// language lua spelling portable")));
    QCOMPARE(choices(), twoSpellings);
    types->setPage(1);
    QTRY_VERIFY(source->toPlainText().startsWith(
        QStringLiteral("// language c spelling portable")));
    QVERIFY(source->toPlainText().contains(QStringLiteral("struct _DEVICE")));
    QVERIFY(!spelling->isHidden());
    for (auto *box : types->findChildren<QCheckBox *>())
      QVERIFY2(!box->isHidden(), qPrintable(box->text()));
    QCOMPARE(choices(),
             (QStringList{QStringLiteral("portable"), QStringLiteral("windows"),
                          QStringLiteral("keywords")}));
    QCOMPARE(spelling->currentData().toString(), QStringLiteral("portable"));
    QCOMPARE(QSettings().value(QStringLiteral("localTypes/view")).toString(),
             QStringLiteral("c"));
    QCOMPARE(QSettings()
                 .value(QStringLiteral("localTypes/spellings/rust"))
                 .toString(),
             QStringLiteral("windows"));
    QCOMPARE(
        QSettings().value(QStringLiteral("localTypes/spellings/go")).toString(),
        QStringLiteral("windows"));
    QVERIFY(!QSettings().contains(QStringLiteral("localTypes/spelling")));
    QVERIFY(!QSettings().contains(QStringLiteral("localTypes/luaSpelling")));

    // The command line shows a type by name, and says when none has it.
    auto *output = bench.window->findChild<OutputWindow *>();
    QVERIFY(output);
    output->run(QStringLiteral("t _LIST_ENTRY"));
    QTRY_COMPARE(types->currentType(), QStringLiteral("_LIST_ENTRY"));
    output->run(QStringLiteral("types _NO_SUCH_TYPE"));
    QTRY_VERIFY(summary->text().contains(QStringLiteral("_NO_SUCH_TYPE")));

    // The filter keeps the types whose name holds its text.
    filter->setText(QStringLiteral("list"));
    QTRY_COMPARE(list->model()->rowCount(), 1);
    QTRY_VERIFY(!source->toPlainText().isEmpty());
    filter->setText(QStringLiteral("no_matching_type"));
    QTRY_COMPARE(list->model()->rowCount(), 0);
    QTRY_VERIFY(source->toPlainText().isEmpty());
    QVERIFY(source->extraSelections().isEmpty());
    filter->clear();
    QTRY_VERIFY(!source->extraSelections().isEmpty());
    types->setPage(0);
  }

  void localTypesShowKindsPathsAndCards() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("local-types.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    // A local Esc must win even when the disassembly has a place to return to.
    QTRY_VERIFY(bench.window->disassembly()->currentAddress().has_value());
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_VERIFY(bench.action(ActionId::JumpBack)->isEnabled());
    bench.action(ActionId::ViewLocalTypes)->trigger();
    auto *types = bench.window->findChild<LocalTypesView *>();
    QVERIFY(types);
    auto *list =
        types->findChild<QTreeView *>(QStringLiteral("localTypesList"));
    auto *layout =
        types->findChild<QTreeWidget *>(QStringLiteral("localTypesLayout"));
    auto *source =
        types->findChild<QPlainTextEdit *>(QStringLiteral("localTypesSource"));
    auto *path = types->findChild<QLabel *>(QStringLiteral("localTypesPath"));
    QVERIFY(list && layout && source && path);
    QTRY_COMPARE(list->model()->rowCount(), 3);

    // Each type shows the icon of its kind, and hovering its name says what
    // it is, how big and where it comes from.
    for (int row = 0; row < list->model()->rowCount(); ++row) {
      const QModelIndex name = list->model()->index(row, 1);
      QVERIFY2(!name.data(Qt::DecorationRole).value<QIcon>().isNull(),
               qPrintable(name.data().toString()));
      QVERIFY(name.data(Qt::ToolTipRole)
                  .toString()
                  .contains(
                      QStringLiteral("<b>%1</b>").arg(name.data().toString())));
    }
    const QModelIndexList device =
        list->model()->match(list->model()->index(0, 1), Qt::DisplayRole,
                             QStringLiteral("_DEVICE"), 1, Qt::MatchExactly);
    QCOMPARE(device.size(), 1);
    const QString card = device.first().data(Qt::ToolTipRole).toString();
    QVERIFY2(card.contains(QStringLiteral("structure")) &&
                 card.contains(QStringLiteral("bytes")),
             qPrintable(card));

    // The breadcrumb names the records that hold the member selected, and
    // a crumb selects the record it names.
    types->showType(QStringLiteral("_DEVICE"));
    QTRY_COMPARE(layout->topLevelItemCount(), 4);
    QTreeWidgetItem *bit = layout->topLevelItem(3)->child(1);
    layout->setCurrentItem(bit);
    QVERIFY(path->isVisibleTo(types));
    QVERIFY2(path->text().contains(QStringLiteral("_DEVICE")) &&
                 path->text().contains(QStringLiteral("union")) &&
                 path->text().contains(bit->text(2)),
             qPrintable(path->text()));
    emit path->linkActivated(QStringLiteral("3/"));
    QCOMPARE(layout->currentItem(), layout->topLevelItem(3));
    emit path->linkActivated(QString());
    QCOMPARE(layout->currentItem(), nullptr);
    QVERIFY(!path->isVisibleTo(types));
    // A member's row says where it lies.
    QVERIFY2(bit->toolTip(2).contains(QStringLiteral("bits")),
             qPrintable(bit->toolTip(2)));
    QVERIFY(layout->topLevelItem(2)->toolTip(2).contains(
        QStringLiteral("<b>Links</b>")));

    // The member selected shows its line in the source, which marks the line
    // its cursor is on.
    layout->setCurrentItem(layout->topLevelItem(2));
    types->setPage(1);
    QTRY_VERIFY(
        source->textCursor().block().text().contains(QStringLiteral("Links;")));
    QCOMPARE(source->extraSelections().size(), 1);
    QCOMPARE(source->extraSelections().first().cursor.block(),
             source->textCursor().block());

    // Hovering a type's name in the source says what it is; Ctrl+click opens
    // it, as an editor follows a definition.
    const QTextCursor word =
        source->document()->find(QStringLiteral("_LIST_ENTRY"));
    QVERIFY(!word.isNull());
    QTextCursor inside(source->document());
    inside.setPosition(word.selectionStart() + 3);
    const QPoint point = source->cursorRect(inside).center();
    QHelpEvent help(QEvent::ToolTip, point,
                    source->viewport()->mapToGlobal(point));
    QApplication::sendEvent(source->viewport(), &help);
    QTRY_VERIFY(QToolTip::text().contains(QStringLiteral("_LIST_ENTRY")));
    QTest::mouseClick(source->viewport(), Qt::LeftButton, Qt::ControlModifier,
                      point);
    QTRY_COMPARE(types->currentType(), QStringLiteral("_LIST_ENTRY"));
    QTest::keyClick(source, Qt::Key_Escape);
    QTRY_COMPARE(types->currentType(), QStringLiteral("_DEVICE"));

    // So does Ctrl+click on a member's type in the layout.
    types->setPage(0);
    QTRY_COMPARE(layout->topLevelItemCount(), 4);
    QTreeWidgetItem *links = layout->topLevelItem(2);
    const QRect row = layout->visualItemRect(links);
    QTest::mouseClick(layout->viewport(), Qt::LeftButton, Qt::ControlModifier,
                      row.center());
    QTRY_COMPARE(types->currentType(), QStringLiteral("_LIST_ENTRY"));
  }

  void structureOffsetsRankTypesByTheCodesAccesses() {
    // T on `mov rax, [rcx+8]` lists the local types by how function_7's
    // accesses through rcx land on their members, the one that holds them
    // all first and previewed as the operand becomes; Apply shows the
    // operand, and every other access through rcx, as members of it in one
    // step of the history.
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("local-types.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(bench.session.showsStructOffsets());
    auto *disassembly = bench.window->findChild<DisassemblyView *>();
    QVERIFY(disassembly);
    const Address read = Base + 0x70;
    const auto lineAt = [&](Address at) {
      disassembly->navigate(at);
      return disassembly->listing()->currentLineText();
    };
    disassembly->navigate(read);
    disassembly->focusContent();
    QTRY_COMPARE(disassembly->currentItem(), std::optional<Address>(read));
    QTRY_VERIFY(disassembly->listing()->currentLineText().contains(
        QLatin1String("[rcx+8]")));
    QTRY_VERIFY(bench.action(ActionId::EditOperandStruct)->isEnabled());

    QStringList listed;
    QString expression, every, summary;
    auto *picker = new QTimer(&bench.session);
    connect(picker, &QTimer::timeout, picker, [&, picker] {
      auto *dialog =
          qobject_cast<TypePickerDialog *>(QApplication::activeModalWidget());
      if (!dialog || !dialog->isActiveWindow())
        return;
      auto *list =
          dialog->findChild<QListWidget *>(QStringLiteral("typePickerList"));
      auto *search =
          dialog->findChild<QLineEdit *>(QStringLiteral("typePickerSearch"));
      if (!list || !search || list->count() < 2 || !search->hasFocus())
        return;
      picker->stop();
      picker->deleteLater();
      for (int row = 0; row < list->count(); ++row)
        listed << list->item(row)->text();
      expression =
          dialog->findChild<QLabel *>(QStringLiteral("typePickerExpression"))
              ->text();
      summary = dialog->findChild<QLabel *>(QStringLiteral("typePickerSummary"))
                    ->text();
      auto *box =
          dialog->findChild<QCheckBox *>(QStringLiteral("typePickerEvery"));
      every = box->isVisibleTo(dialog) ? box->text() : QString();
      box->setChecked(true);
      QTest::keyClick(search, Qt::Key_Return);
    });
    picker->start(10);
    bench.action(ActionId::EditOperandStruct)->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(
        listed,
        (QStringList{QStringLiteral("_DEVICE"), QStringLiteral("_LIST_ENTRY")}),
        OpenTimeoutMs);
    QCOMPARE(expression, QStringLiteral("[rcx+_DEVICE.Links.Flink]"));
    QCOMPARE(every, QStringLiteral("Also show the 2 other instructions that "
                                   "go through rcx as members"));
    QCOMPARE(summary, QStringLiteral("2 types"));
    QTRY_VERIFY_WITH_TIMEOUT(
        lineAt(read).contains(QLatin1String("[rcx+_DEVICE.Links.Flink]")),
        OpenTimeoutMs);
    QTRY_VERIFY(lineAt(read + 1).contains(QLatin1String("[rcx+_DEVICE.Type]")));
    QTRY_VERIFY(
        lineAt(read + 2).contains(QLatin1String("[rcx+_DEVICE.Links.Blink]")));
    // The number of `add rcx, 18h` stays: no access went through it.
    QTRY_VERIFY(lineAt(read + 3).contains(QLatin1String("rcx, 18h")));

    // One undo takes the three back.
    // Updated listing rows can arrive before the separate history query.
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.canUndo(), OpenTimeoutMs);
    bench.session.undo();
    QTRY_VERIFY_WITH_TIMEOUT(
        lineAt(read + 2).contains(QLatin1String("[rcx+10h]")), OpenTimeoutMs);
    QTRY_VERIFY(lineAt(read).contains(QLatin1String("[rcx+8]")));
    QVERIFY2(bench.session.lastError().isEmpty(),
             qPrintable(bench.session.lastError()));
  }

  void pseudocodeParametersTakeTypesByConvertAndY() {
    // In function_7's pseudocode, Convert to struct * on arg0 ranks the local
    // types by the reads through rcx and makes it a _DEVICE * under the name
    // the user gives, whose members the code then reads; Y on arg1 completes
    // a type's name, refuses one the program lacks and states one that
    // reads; Y on the function shows its declaration and hands it back to
    // analysis.
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("local-types.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(bench.session.convertsParameters());
    const Address function = Base + 0x70;
    bench.window->disassembly()->navigate(function);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(function));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    auto *code = view->text();
    QTRY_VERIFY_WITH_TIMEOUT(
        settled(code) && code->allText().contains("void* arg0"), OpenTimeoutMs);
    const auto onParameter = [&](const QString &name, int position) {
      code->setCursorLine(0);
      if (!code->findText(name, true))
        return false;
      code->setFocus();
      const auto target = code->renameTarget();
      return target && target->value("parameter").toInt(-1) == position;
    };
    QTRY_VERIFY(onParameter(QStringLiteral("arg0"), 0));
    // The commands follow the view the focus moves to, at once: T is the
    // disassembly's, Convert to struct * the pseudocode's.
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    bench.window->disassembly()->focusContent();
    QVERIFY(bench.action(ActionId::EditOperandStruct)->isEnabled());
    QVERIFY(!bench.action(ActionId::EditConvertToStruct)->isEnabled());
    code->setFocus();
    QVERIFY(bench.action(ActionId::EditConvertToStruct)->isEnabled());
    QVERIFY(!bench.action(ActionId::EditOperandStruct)->isEnabled());

    QStringList listed;
    QString member;
    bool pickerRan = false;
    auto *picker = new QTimer(&bench.session);
    connect(picker, &QTimer::timeout, picker, [&, picker] {
      auto *dialog =
          qobject_cast<TypePickerDialog *>(QApplication::activeModalWidget());
      if (!dialog || !dialog->isActiveWindow())
        return;
      auto *list =
          dialog->findChild<QListWidget *>(QStringLiteral("typePickerList"));
      auto *search =
          dialog->findChild<QLineEdit *>(QStringLiteral("typePickerSearch"));
      auto *name =
          dialog->findChild<QLineEdit *>(QStringLiteral("typePickerName"));
      if (!list || !search || !name || list->count() < 2 || !search->hasFocus())
        return;
      pickerRan = true;
      picker->stop();
      picker->deleteLater();
      for (int row = 0; row < list->count(); ++row)
        listed << list->item(row)->text();
      name->setText(QStringLiteral("Device"));
      member = dialog->findChild<QLabel *>(QStringLiteral("typePickerMember"))
                   ->text();
      QTest::keyClick(search, Qt::Key_Return);
    });
    picker->start(10);
    bool pickerTimedOut = false;
    QString pickerState;
    int stage = 0;
    QTimer pickerDeadline;
    pickerDeadline.setSingleShot(true);
    connect(&pickerDeadline, &QTimer::timeout, this, [&] {
      pickerTimedOut = true;
      auto *dialog = QApplication::activeModalWidget();
      auto *focus = QApplication::focusWidget();
      pickerState =
          QStringLiteral("modal=%1 active=%2 focus=%3")
              .arg(dialog ? dialog->metaObject()->className() : "none")
              .arg(dialog && dialog->isActiveWindow())
              .arg(focus ? focus->objectName() : QStringLiteral("none"));
      if (dialog) {
        auto *list =
            dialog->findChild<QListWidget *>(QStringLiteral("typePickerList"));
        auto *summary =
            dialog->findChild<QLabel *>(QStringLiteral("typePickerSummary"));
        auto *search =
            dialog->findChild<QLineEdit *>(QStringLiteral("typePickerSearch"));
        auto *name =
            dialog->findChild<QLineEdit *>(QStringLiteral("typePickerName"));
        auto *apply =
            dialog->findChild<QPushButton *>(QStringLiteral("typePickerApply"));
        pickerState +=
            QStringLiteral(" pickerRan=%1 rows=%2 row=%3 searchFocus=%4"
                           " name=%5 apply=%6 summary=%7")
                .arg(pickerRan)
                .arg(list ? list->count() : -1)
                .arg(list ? list->currentRow() : -1)
                .arg(search && search->hasFocus())
                .arg(name ? name->text() : QStringLiteral("missing"))
                .arg(apply && apply->isEnabled())
                .arg(summary ? summary->text() : QString());
        auto *field =
            dialog->findChild<QLineEdit *>(QStringLiteral("setTypeField"));
        auto *status =
            dialog->findChild<QLabel *>(QStringLiteral("setTypeStatus"));
        pickerState += QStringLiteral(" stage=%1 field=%2 status=%3")
                           .arg(stage)
                           .arg(field ? field->text() : QString())
                           .arg(status ? status->text() : QString());
        dialog->close();
      }
    });
    pickerDeadline.start(OpenTimeoutMs);
    bench.action(ActionId::EditConvertToStruct)->trigger();
    pickerDeadline.stop();
    QVERIFY2(!pickerTimedOut, qPrintable(pickerState));
    QTRY_COMPARE_WITH_TIMEOUT(
        listed,
        (QStringList{QStringLiteral("_DEVICE"), QStringLiteral("_LIST_ENTRY")}),
        OpenTimeoutMs);
    QCOMPARE(member, QStringLiteral("_DEVICE *Device"));
    QTRY_VERIFY_WITH_TIMEOUT(code->allText().contains("_DEVICE *Device") &&
                                 code->allText().contains("Device->Type"),
                             OpenTimeoutMs);

    // Y on arg1: its type, a name completed, one refused, one stated.
    QTRY_VERIFY(onParameter(QStringLiteral("arg1"), 1));
    QTRY_VERIFY(bench.action(ActionId::EditSetType)->isEnabled());
    QString subject, completed, refused;
    auto *typer = new QTimer(&bench.session);
    connect(typer, &QTimer::timeout, typer, [&, typer] {
      auto *dialog =
          qobject_cast<SetTypeDialog *>(QApplication::activeModalWidget());
      if (!dialog)
        return;
#ifdef Q_OS_MACOS
      // On macOS the completion list takes the activation while it shows.
      // The system hands it back to the dialog when the list closes; the
      // offscreen platform does not.
      if (stage == 2 && !dialog->isActiveWindow())
        dialog->activateWindow();
#endif
      // The completion list is a window of its own while it shows.
      if (stage != 1 && !dialog->isActiveWindow())
        return;
      auto *field =
          dialog->findChild<QLineEdit *>(QStringLiteral("setTypeField"));
      auto *status =
          dialog->findChild<QLabel *>(QStringLiteral("setTypeStatus"));
      auto *apply =
          dialog->findChild<QPushButton *>(QStringLiteral("setTypeApply"));
      if (!field || !status || !apply || !field->isEnabled())
        return;
      if (stage == 0) {
        if (field->text() != QLatin1String("int64_t") || !apply->isEnabled())
          return;
        subject = dialog->findChild<QLabel *>(QStringLiteral("setTypeSubject"))
                      ->text();
        field->selectAll();
        QTest::keyClicks(field, QStringLiteral("_LIS"));
        stage = 1;
      } else if (stage == 1) {
        auto *completer = dialog->findChild<QCompleter *>();
        auto *popup = completer ? completer->popup() : nullptr;
        if (!popup || !popup->isVisible() || !popup->model()->rowCount())
          return;
        completed = popup->model()->index(0, 0).data().toString();
        popup->setCurrentIndex(popup->model()->index(0, 0));
        QTest::keyClick(popup, Qt::Key_Return);
        stage = 2;
      } else if (stage == 2) {
        if (field->text() != QLatin1String("_LIST_ENTRY"))
          return;
        QTest::keyClicks(field, QStringLiteral(" *NOPE"));
        stage = 3;
      } else if (stage == 3) {
        if (!status->text().startsWith(QStringLiteral("✗")))
          return;
        refused = status->text();
        QVERIFY(!apply->isEnabled());
        field->selectAll();
        QTest::keyClicks(field, QStringLiteral("_LIST_ENTRY *"));
        stage = 4;
      } else if (stage == 4) {
        if (!apply->isEnabled() ||
            !status->text().contains(QLatin1String("_LIST_ENTRY *arg1")))
          return;
        typer->stop();
        typer->deleteLater();
        QTest::keyClick(field, Qt::Key_Return);
      }
    });
    typer->start(10);
    pickerDeadline.start(OpenTimeoutMs);
    bench.action(ActionId::EditSetType)->trigger();
    pickerDeadline.stop();
    QVERIFY2(!pickerTimedOut, qPrintable(pickerState));
    QTRY_VERIFY_WITH_TIMEOUT(code->allText().contains("_LIST_ENTRY *arg1"),
                             OpenTimeoutMs);
    QCOMPARE(subject, QStringLiteral(
                          "arg1, parameter 2 of function_7, arrives in rdx."));
    QCOMPARE(completed, QStringLiteral("_LIST_ENTRY"));
    QVERIFY2(refused.contains(QLatin1String("'NOPE' names no type")),
             qPrintable(refused));

    // Y on the function: the declaration the user gave it, which goes back
    // to analysis.
    code->setCursorLine(0);
    QVERIFY(code->findText(QStringLiteral("function_7"), true));
    code->setFocus();
    QString declaration;
    auto *resetter = new QTimer(&bench.session);
    connect(resetter, &QTimer::timeout, resetter, [&, resetter] {
      auto *dialog =
          qobject_cast<SetTypeDialog *>(QApplication::activeModalWidget());
      if (!dialog || !dialog->isActiveWindow())
        return;
      auto *field =
          dialog->findChild<QLineEdit *>(QStringLiteral("setTypeField"));
      auto *reset =
          dialog->findChild<QPushButton *>(QStringLiteral("setTypeReset"));
      if (!field || !reset || !field->isEnabled() || !reset->isVisible())
        return;
      resetter->stop();
      resetter->deleteLater();
      declaration = field->text();
      reset->click();
    });
    resetter->start(10);
    pickerDeadline.start(OpenTimeoutMs);
    bench.action(ActionId::EditSetType)->trigger();
    pickerDeadline.stop();
    QVERIFY2(!pickerTimedOut, qPrintable(pickerState));
    QTRY_VERIFY_WITH_TIMEOUT(code->allText().contains("void* arg0"),
                             OpenTimeoutMs);
    QCOMPARE(declaration, QStringLiteral("int64_t function_7(_DEVICE *Device, "
                                         "_LIST_ENTRY *arg1)"));
    // One undo states the declaration again.
    bench.session.undo();
    QTRY_VERIFY_WITH_TIMEOUT(code->allText().contains("_LIST_ENTRY *arg1"),
                             OpenTimeoutMs);
    QVERIFY2(bench.session.lastError().isEmpty(),
             qPrintable(bench.session.lastError()));
  }

  void localTypesAreDeclaredEditedAndDeletedByIdasKeys() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("local-types.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(bench.session.declaresLocalTypes());
    bench.action(ActionId::ViewLocalTypes)->trigger();
    auto *types = bench.window->findChild<LocalTypesView *>();
    QVERIFY(types);
    auto *list =
        types->findChild<QTreeView *>(QStringLiteral("localTypesList"));
    QVERIFY(list);
    QTRY_COMPARE(list->model()->rowCount(), 3);
    types->showType(QStringLiteral("_DEVICE"));
    QTRY_COMPARE(types->currentType(), QStringLiteral("_DEVICE"));

    // Ins opens the editor over the list, the main window's keys notwith-
    // standing; a problem stays in it at its place, and a declaration that
    // reads adds its type and shows it.
    QStringList titles, languages;
    QString chosen;
    bool problemShown = false, problemAtItsPlace = false;
    int answers = 0;
    QTimer editor;
    connect(&editor, &QTimer::timeout, this, [&] {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      auto *text = dialog ? dialog->findChild<QPlainTextEdit *>(
                                QStringLiteral("declareEditor"))
                          : nullptr;
      if (auto *language = dialog ? dialog->findChild<QComboBox *>(
                                        QStringLiteral("declareLanguage"))
                                  : nullptr;
          language && languages.isEmpty()) {
        chosen = language->currentData().toString();
        for (int index = 0; index < language->count(); ++index)
          languages.append(language->itemText(index) + QLatin1Char('=') +
                           language->itemData(index).toString());
      }
      auto *declare =
          dialog ? dialog->findChild<QPushButton *>(QStringLiteral("declare"))
                 : nullptr;
      auto *problems = dialog ? dialog->findChild<QListWidget *>(
                                    QStringLiteral("declareProblems"))
                              : nullptr;
      if (!text || !declare || !problems || !declare->isEnabled())
        return;
      if (titles.size() == answers)
        titles.append(dialog->windowTitle());
      if (answers == 0 && !problems->isVisible()) {
        text->setPlainText(QStringLiteral("struct BAD {\n  NOPE x;\n};"));
        QTest::mouseClick(declare, Qt::LeftButton);
        return;
      }
      if (answers == 0) {
        problemShown = problems->count() == 1;
        problemAtItsPlace = text->textCursor().blockNumber() == 1 &&
                            text->textCursor().positionInBlock() == 2;
        text->setPlainText(QStringLiteral("struct OWNER { void *Next; };"));
        // Ctrl+Return declares from the editor.
        ++answers;
        QTest::keyClick(text, Qt::Key_Return, Qt::ControlModifier);
        return;
      }
      if (answers == 1 &&
          text->toPlainText().contains(QStringLiteral("struct OWNER"))) {
        // Edit: the type shown, declared in the language shown.
        ++answers;
        QTest::mouseClick(declare, Qt::LeftButton);
      }
    });
    editor.start(10);
    QTimer::singleShot(OpenTimeoutMs, &bench.session, [] {
      if (auto *dialog =
              qobject_cast<QDialog *>(QApplication::activeModalWidget()))
        dialog->reject();
    });
    // From a tab that renders only, as Python's, the editor declares C.
    types->setPage(4);
    list->setFocus();
    QTest::keyClick(list, Qt::Key_Insert);
    QVERIFY(problemShown);
    QVERIFY(problemAtItsPlace);
    QCOMPARE(chosen, QStringLiteral("c"));
    // C/C++ declares C, the language the window shows it in.
    QCOMPARE(languages, (QStringList{QStringLiteral("C/C++=c"),
                                     QStringLiteral("Rust=rust"),
                                     QStringLiteral("Go=go")}));
    QTRY_COMPARE(list->model()->rowCount(), 4);
    QTRY_COMPARE(types->currentType(), QStringLiteral("OWNER"));

    // The list shows one origin when asked.
    auto *origin =
        types->findChild<QComboBox *>(QStringLiteral("localTypesOrigin"));
    QVERIFY(origin);
    origin->setCurrentIndex(origin->findData(QStringLiteral("user")));
    QTRY_COMPARE(list->model()->rowCount(), 1);
    origin->setCurrentIndex(origin->findData(QStringLiteral("pdb")));
    QTRY_COMPARE(list->model()->rowCount(), 3);
    // A type of another origin opens all of them again.
    types->showType(QStringLiteral("OWNER"));
    QTRY_COMPARE(types->currentType(), QStringLiteral("OWNER"));
    QCOMPARE(origin->currentIndex(), 0);
    QTRY_COMPARE(list->model()->rowCount(), 4);

    // Ctrl+E edits it, though the main window jumps to an entry point by
    // the same key.
    list->setFocus();
    QTest::keyClick(list, Qt::Key_E, Qt::ControlModifier);
    QTRY_COMPARE(answers, 2);
    editor.stop();
    QCOMPARE(titles.value(0), QStringLiteral("Add types"));
    QCOMPARE(titles.value(1), QStringLiteral("Edit OWNER"));
    QTRY_COMPARE(types->currentType(), QStringLiteral("OWNER"));

    // Del deletes the selected type once asked.
    QTimer confirm;
    connect(&confirm, &QTimer::timeout, this, [&] {
      if (auto *box =
              qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
        confirm.stop();
        QTest::mouseClick(box->button(QMessageBox::Yes), Qt::LeftButton);
      }
    });
    confirm.start(10);
    list->setFocus();
    QTest::keyClick(list, Qt::Key_Delete);
    QTRY_COMPARE(list->model()->rowCount(), 3);
    auto *summary =
        types->findChild<QLabel *>(QStringLiteral("localTypesSummary"));
    QVERIFY(summary);
    QTRY_VERIFY(summary->text().contains(QStringLiteral("Deleted OWNER")));

    // Undo takes the deletion back, and redo makes it again.
    QTRY_VERIFY(bench.action(ActionId::EditUndo)->isEnabled());
    bench.action(ActionId::EditUndo)->trigger();
    QTRY_COMPARE(list->model()->rowCount(), 4);
    QTRY_VERIFY(bench.action(ActionId::EditRedo)->isEnabled());
    bench.action(ActionId::EditRedo)->trigger();
    QTRY_COMPARE(list->model()->rowCount(), 3);
  }

  void headerFilesDeclareTheirTypesByCtrlF9() {
    // Ctrl+F9, as IDA parses a C header, opens the editor with a header
    // file's declarations, which declare its types; undo takes them away.
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("local-types.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.action(ActionId::ViewLocalTypes)->trigger();
    auto *types = bench.window->findChild<LocalTypesView *>();
    QVERIFY(types);
    auto *list =
        types->findChild<QTreeView *>(QStringLiteral("localTypesList"));
    QVERIFY(list);
    QTRY_COMPARE_WITH_TIMEOUT(list->model()->rowCount(), 3, OpenTimeoutMs);
    const QString header = directory.filePath(QStringLiteral("owner.h"));
    {
      QFile file(header);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("#pragma once\nstruct FROM_HEADER { int x; };\n");
    }
    QCOMPARE(bench.action(ActionId::FileLoadHeader)->shortcut(),
             QKeySequence(QStringLiteral("Ctrl+F9")));
    QString parsed;
    QStringList messages;
    QTimer files;
    connect(&files, &QTimer::timeout, this, [&] {
      QWidget *modal = QApplication::activeModalWidget();
      if (!modal || !modal->isVisible())
        return;
      // A message, as the file dialog's when it finds no such file, is
      // reported rather than waited on.
      if (auto *box = qobject_cast<QMessageBox *>(modal)) {
        messages.append(box->text());
        box->reject();
        return;
      }
      if (auto *dialog = qobject_cast<QFileDialog *>(modal)) {
        // The name typed, as a user types it: selectFile leaves the name
        // alone while its edit has the focus.
        if (auto *name =
                dialog->findChild<QLineEdit *>(QStringLiteral("fileNameEdit")))
          name->setText(header);
        else
          dialog->selectFile(header);
        static_cast<QDialog *>(dialog)->accept();
        return;
      }
      auto *dialog = qobject_cast<QDialog *>(modal);
      auto *text = dialog ? dialog->findChild<QPlainTextEdit *>(
                                QStringLiteral("declareEditor"))
                          : nullptr;
      auto *declare =
          dialog ? dialog->findChild<QPushButton *>(QStringLiteral("declare"))
                 : nullptr;
      if (!text || !declare || !declare->isEnabled() || !parsed.isEmpty())
        return;
      parsed = text->toPlainText();
      // As pressing Declare does, whether or not the window is shown yet.
      declare->click();
    });
    files.start(10);
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.action(ActionId::FileLoadHeader)->isEnabled(), OpenTimeoutMs);
    bench.action(ActionId::FileLoadHeader)->trigger();
    files.stop();
    QVERIFY2(parsed.contains(QStringLiteral("struct FROM_HEADER")),
             qPrintable(parsed + messages.join(QLatin1Char('\n'))));
    QTRY_COMPARE_WITH_TIMEOUT(list->model()->rowCount(), 4, OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(bench.action(ActionId::EditUndo)->isEnabled(),
                             OpenTimeoutMs);
    bench.action(ActionId::EditUndo)->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(list->model()->rowCount(), 3, OpenTimeoutMs);
  }

  void typeLibrariesWaitForTheirCatalogueBeforeOfferingChoices() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("local-types.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.session.indexReady() && !bench.session.busy(), OpenTimeoutMs);
    bench.action(ActionId::ViewTypeLibraries)->trigger();
    auto *view = bench.window->findChild<TypeLibrariesView *>();
    QVERIFY(view);
    auto *add =
        view->findChild<QToolButton *>(QStringLiteral("typeLibrariesAdd"));
    QVERIFY(add);

    bool premature = false;
    QStringList offered;
    QTimer closer;
    closer.setSingleShot(true);
    connect(&closer, &QTimer::timeout, this, [&] {
      if (auto *dialog = visibleDialog(QStringLiteral("addTypeLibraryDialog"));
          dialog &&
          dialog->objectName() == QLatin1String("addTypeLibraryDialog")) {
        auto *choices = dialog->findChild<QTreeWidget *>(
            QStringLiteral("typeLibraryChoices"));
        premature = choices && choices->topLevelItemCount() == 0;
        if (choices)
          for (int row = 0; row < choices->topLevelItemCount(); ++row) {
            offered.push_back(choices->topLevelItem(row)->text(0));
            // A library on offer shows the same icon as a library joined.
            if (choices->topLevelItem(row)->icon(0).cacheKey() !=
                rowIcon(QStringLiteral("type_libraries")).cacheKey())
              offered.push_back(QStringLiteral("without its icon"));
          }
        dialog->reject();
      }
    });
    closer.start(0);
    // The catalogue reply is deferred. An immediate click must not open an
    // empty snapshot that stays empty even after that reply arrives.
    QTest::mouseClick(add, Qt::LeftButton);
    closer.stop();
    QVERIFY2(!premature,
             "Add opened before the type-library catalogue arrived.");
    QTRY_VERIFY_WITH_TIMEOUT(add->isEnabled(), OpenTimeoutMs);

    closer.start(0);
    QTest::mouseClick(add, Qt::LeftButton);
    QTRY_COMPARE(offered, QStringList{QStringLiteral("uefi-x64")});
  }

  void typeLibrariesAreAddedAndLeftOutByShiftF11() {
    // Shift+F11, as IDA lists its type libraries: the program's two join
    // its types; Del leaves the kernel's out, Ins adds UEFI's, and the
    // project keeps the choice.
    QTemporaryDir directory;
    Workbench bench;
    const QString input =
        writeFixture(directory, QStringLiteral("local-types.bin"));
    bench.window->openFile(input);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QCOMPARE(bench.action(ActionId::ViewTypeLibraries)->shortcut(),
             QKeySequence(QStringLiteral("Shift+F11")));
    bench.action(ActionId::ViewTypeLibraries)->trigger();
    auto *view = bench.window->findChild<TypeLibrariesView *>();
    QVERIFY(view);
    auto *table = view->table();
    const auto names = [table] {
      QStringList listed;
      for (int row = 0; row < table->topLevelItemCount(); ++row)
        listed << table->topLevelItem(row)->text(0);
      return listed;
    };
    QTRY_COMPARE_WITH_TIMEOUT(
        names(),
        (QStringList{QStringLiteral("windows-user-x64"),
                     QStringLiteral("windows-kernel-x64")}),
        OpenTimeoutMs);
    QCOMPARE(table->topLevelItem(0)->text(1), QStringLiteral("The program"));
    QCOMPARE(table->topLevelItem(0)->text(4), QStringLiteral("2"));
    // Each library shows its icon before its name, and the other columns
    // none.
    for (int row = 0; row < table->topLevelItemCount(); ++row) {
      QCOMPARE(table->topLevelItem(row)->icon(0).cacheKey(),
               rowIcon(QStringLiteral("type_libraries")).cacheKey());
      QVERIFY(table->topLevelItem(row)->icon(1).isNull());
    }
    auto *status =
        view->findChild<QLabel *>(QStringLiteral("typeLibrariesStatus"));
    QVERIFY(status);
    QVERIFY(status->wordWrap() && status->property("statusLine").toBool());
    QCOMPARE(status->text(),
             QStringLiteral("2 type libraries join the program's types."));

    // Del leaves the selected library out.
    table->setCurrentItem(table->topLevelItem(1));
    view->removeLibrary();
    QTRY_COMPARE_WITH_TIMEOUT(names(),
                              QStringList{QStringLiteral("windows-user-x64")},
                              OpenTimeoutMs);
    QCOMPARE(status->text(),
             QStringLiteral("1 type library joins the program's types. Left "
                            "out: windows-kernel-x64."));

    // Ins offers the libraries that lay out as the program's and join none
    // of its types now, the kernel's left out among them.
    QStringList offered;
    int headingsWidth = -1, listWidth = 0;
    QTimer chooser;
    connect(&chooser, &QTimer::timeout, this, [&] {
      auto *dialog = visibleDialog(QStringLiteral("addTypeLibraryDialog"));
      if (!dialog || !dialog->isVisible() || !offered.isEmpty() ||
          dialog->objectName() != QLatin1String("addTypeLibraryDialog"))
        return;
      auto *choices = dialog->findChild<QTreeWidget *>(
          QStringLiteral("typeLibraryChoices"));
      if (!choices)
        return;
      for (int row = 0; row < choices->topLevelItemCount(); ++row) {
        offered << choices->topLevelItem(row)->text(0);
        if (offered.back() == QLatin1String("uefi-x64"))
          choices->setCurrentItem(choices->topLevelItem(row));
      }
      // The list's columns fill it: at the tree's own width hint the last
      // heading was cut and a scroll bar crossed the list, and a last
      // column that ends before the list does leaves a selected row short
      // of its edge.
      headingsWidth = choices->header()->length();
      listWidth = choices->viewport()->width();
      dialog->accept();
    });
    chooser.start(10);
    QTRY_VERIFY_WITH_TIMEOUT(
        view->findChild<QToolButton *>(QStringLiteral("typeLibrariesAdd"))
            ->isEnabled(),
        OpenTimeoutMs);
    view->addLibrary();
    QTRY_VERIFY(!offered.isEmpty());
    chooser.stop();
    QCOMPARE(headingsWidth, listWidth);
    QTRY_COMPARE(offered, (QStringList{QStringLiteral("windows-kernel-x64"),
                                       QStringLiteral("uefi-x64")}));
    QTRY_COMPARE_WITH_TIMEOUT(names(),
                              (QStringList{QStringLiteral("windows-user-x64"),
                                           QStringLiteral("uefi-x64")}),
                              OpenTimeoutMs);
    QCOMPARE(table->topLevelItem(1)->text(1), QStringLiteral("Added"));

    // The project keeps the choice, which the next session joins.
    QFile kept(input + QStringLiteral(".neverd/libraries.json"));
    QVERIFY(kept.open(QIODevice::ReadOnly));
    const QJsonObject choice = QJsonDocument::fromJson(kept.readAll()).object();
    QCOMPARE(choice.value(QStringLiteral("added")).toArray(),
             QJsonArray{QStringLiteral("uefi-x64")});
    QCOMPARE(choice.value(QStringLiteral("removed")).toArray(),
             QJsonArray{QStringLiteral("windows-kernel-x64")});
  }

  void newInstanceStartsAWorkbenchOfItsOwn() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
#ifndef Q_OS_WIN
    const WorkbenchStandIn standIn(directory);
#endif
    Workbench bench;
    auto *action = bench.action(ActionId::FileNewInstance);
    // First in File, as IDA's, and there with or without a program open.
    auto *file = bench.window->findChild<QMenu *>(QStringLiteral("menuFile"));
    QVERIFY(file);
    QCOMPARE(file->actions().first(), action);
    QVERIFY(action->isEnabled());
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(writeFixture(directory, QStringLiteral("open.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(action->isEnabled());
    // A program that cannot start says why.
    bench.window->setWorkbenchProgram(
        directory.filePath(QStringLiteral("missing")));
    action->trigger();
    auto *log = bench.window->findChild<OutputWindow *>()
                    ->findChild<QPlainTextEdit *>();
    QVERIFY(log);
    QTRY_VERIFY(log->toPlainText().contains(
        QStringLiteral("Cannot start a new instance: ")));
#ifndef Q_OS_WIN
    bench.window->setWorkbenchProgram(standIn.program());
    // The new workbench has this one's worker and kind of layout, and not its
    // program: it starts as a start without a file does.
    const QStringList inherited{QStringLiteral("--worker"),
                                bench.session.workerPath(),
                                QStringLiteral("--fresh-layout")};
    action->trigger();
    QCOMPARE(standIn.received(), inherited);
    // A workbench on the user's own layout starts another on it.
    const QString disposable =
        bench.layout.filePath(QStringLiteral("layout.json"));
    bench.window->setLayoutPath({});
    action->trigger();
    const QStringList arguments = standIn.received();
    bench.window->setLayoutPath(disposable);
    QCOMPARE(arguments, inherited.first(2));
    // A link to a recent program nobody has open starts a workbench for it,
    // which names its file and link after those.
    const QString linked =
        writeFixture(directory, QStringLiteral("linked.bin"));
    const auto original = QSettings().value(settings::RecentFiles);
    const auto restore = qScopeGuard([&] {
      if (original.isValid())
        QSettings().setValue(settings::RecentFiles, original);
      else
        QSettings().remove(settings::RecentFiles);
    });
    QSettings().setValue(settings::RecentFiles, QStringList{linked});
    LinkOpener opener(*bench.window, bench.session);
    qApp->installEventFilter(&opener);
    const QUrl link(QStringLiteral("neverd:///linked.bin/addresses?ea=") +
                    hexAddress(Base + 0x42));
    QFileOpenEvent event(link);
    QCoreApplication::sendEvent(qApp, &event);
    QCOMPARE(standIn.received(),
             inherited + QStringList({linked, link.toString()}));
#endif
  }

  void recentFilesKeepThePathBehindTheCompactMenuLabel() {
    const auto original = QSettings().value(settings::RecentFiles);
    const auto restore = qScopeGuard(
        [&] { QSettings().setValue(settings::RecentFiles, original); });
    Workbench bench;
    const QString path = QStringLiteral("/folder").repeated(40) +
                         QStringLiteral("/R&D\tReport\n2026.bin");
    QSettings().setValue(settings::RecentFiles, QStringList{path});
    auto *menu = bench.window->findChild<QMenu *>("menuFile");
    QVERIFY(menu);
    emit menu->aboutToShow();
    for (auto *action : menu->actions()) {
      if (!action->property("recent").toBool())
        continue;
      QCOMPARE(action->data().toString(), path);
      QVERIFY(action->text().startsWith(QStringLiteral("&0 ")));
      QVERIFY(action->text().endsWith(QStringLiteral("R&&D Report 2026.bin")));
      QVERIFY(action->text().size() < path.size());
      QVERIFY(action->statusTip().startsWith(
          QDir::toNativeSeparators(QStringLiteral("/folder/folder/"))));
      QVERIFY(!action->icon().isNull());
      return;
    }
    QFAIL("The File menu did not list the recent project");
  }

  void aFilePickedWithAProgramOpenGoesToAWorkbenchOfItsOwn() {
#ifdef Q_OS_WIN
    QSKIP("The stand-in for the program is a shell script.");
#else
    QSettings().setValue(settings::OpenInNewInstance, true);
    const auto off = qScopeGuard(
        [] { QSettings().setValue(settings::OpenInNewInstance, false); });
    const auto originalRecent = QSettings().value(settings::RecentFiles);
    const auto restoreRecent = qScopeGuard([&] {
      if (originalRecent.isValid())
        QSettings().setValue(settings::RecentFiles, originalRecent);
      else
        QSettings().remove(settings::RecentFiles);
    });
    QTemporaryDir directory;
    const WorkbenchStandIn standIn(directory);
    const QString first = writeFixture(directory, QStringLiteral("first.bin"));
    const QString second =
        writeFixture(directory, QStringLiteral("second.bin"));
    const QString held = writeFixture(directory, QStringLiteral("held.bin"));
    Session holder(QString::fromLocal8Bit(TEST_WORKER));
    holder.open(held);
    QTRY_VERIFY_WITH_TIMEOUT(holder.loaded(), OpenTimeoutMs);

    Workbench bench;
    bench.window->setWorkbenchProgram(standIn.program());
    LoadDialogAcceptor loadDialogs;
    const QStringList inherited{QStringLiteral("--worker"),
                                bench.session.workerPath(),
                                QStringLiteral("--fresh-layout")};
    // With nothing open, a file opens here.
    QVERIFY(dropFile(bench.window.get(), first));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(standIn.received(0).isEmpty());
    bench.session.setComment(Base, QStringLiteral("staged here"));
    QTRY_VERIFY(bench.session.dirty());

    const auto pickRecent = [&](const QString &path) {
      QSettings().setValue(settings::RecentFiles,
                           QStringList{first, second, held});
      auto *menu = bench.window->findChild<QMenu *>(QStringLiteral("menuFile"));
      emit menu->aboutToShow();
      for (auto *action : menu->actions())
        if (action->property("recent").toBool() &&
            action->data().toString() == path) {
          action->trigger();
          return true;
        }
      return false;
    };
    auto *log = bench.window->findChild<OutputWindow *>()
                    ->findChild<QPlainTextEdit *>();
    QVERIFY(log);
    QSignalSpy asked(&bench.session, &Session::transitionRequested);
    // Answered from here on, so that a question that should not come up fails
    // this test instead of waiting for an answer.
    QTimer answering;
    auto answer = QMessageBox::Cancel;
    connect(&answering, &QTimer::timeout, &answering, [&answer] {
      if (auto *box =
              qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
        box->button(answer)->click();
    });
    answering.start(5);
    // Another file goes to a new workbench, which asks how to load what a
    // drop names, and this one stays as it is, unsaved edits and all.
    QVERIFY(dropFile(bench.window.get(), second));
    QCOMPARE(standIn.received(),
             inherited + QStringList({QStringLiteral("--ask-loader"), second}));
    QVERIFY(pickRecent(second));
    QCOMPARE(standIn.received(), inherited + QStringList({second}));
    QCOMPARE(asked.size(), 0);
    QCOMPARE(bench.session.filePath(), first);
    QVERIFY(bench.session.dirty());

    // A file another process holds starts nothing that could not have it.
    QVERIFY(pickRecent(held));
    QTRY_VERIFY_WITH_TIMEOUT(
        log->toPlainText().contains(QStringLiteral("may already be open")),
        OpenTimeoutMs);
    QVERIFY(standIn.received(0).isEmpty());
    // A workbench that says it has the file comes to the front.
    int raises = 0;
    QString raisedWith = QStringLiteral("unset");
    InstanceServer responder;
    responder.setInfo(
        [&held] { return QJsonObject{{"loaded", true}, {"project", held}}; });
    responder.setRaiseHandler([&](const QString &token) {
      ++raises;
      raisedWith = token;
    });
    QVERIFY(responder.start());
    QVERIFY(pickRecent(held));
    QTRY_COMPARE_WITH_TIMEOUT(raises, 1, OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(
        log->toPlainText().contains(QStringLiteral("switching to it")),
        OpenTimeoutMs);
    QVERIFY(standIn.received(0).isEmpty());
    QCOMPARE(bench.session.filePath(), first);
    // The token that lets it take the focus reaches it.
    auto handed = QtConcurrent::run([&held] {
      return raiseWorkbenchWith(held, QStringLiteral("handed-token"));
    });
    QTRY_VERIFY_WITH_TIMEOUT(handed.isFinished(), OpenTimeoutMs);
    QVERIFY(handed.result());
    QCOMPARE(raisedWith, QStringLiteral("handed-token"));

    // The file this workbench has stays here, which asks about the edits.
    QVERIFY(pickRecent(first));
    QTRY_COMPARE_WITH_TIMEOUT(asked.size(), 1, OpenTimeoutMs);
    QVERIFY(standIn.received(0).isEmpty());

    // Turned off, another file replaces the program here, as it asks first.
    QSettings().setValue(settings::OpenInNewInstance, false);
    answer = QMessageBox::Discard;
    QSignalSpy opened(&bench.session, &Session::opened);
    QVERIFY(pickRecent(second));
    QTRY_COMPARE_WITH_TIMEOUT(opened.size(), 1, OpenTimeoutMs);
    QCOMPARE(asked.size(), 2);
    QCOMPARE(bench.session.filePath(), second);
    QVERIFY(standIn.received(0).isEmpty());

    // A file closed here is another file again, even while one is opening.
    QSettings().setValue(settings::OpenInNewInstance, true);
    answering.stop();
    QTRY_VERIFY(!bench.session.dirty());
    bench.session.closeFile();
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.connected(), OpenTimeoutMs);
    bench.session.open(first);
    QVERIFY(bench.session.opening());
    QVERIFY(pickRecent(second));
    QCOMPARE(standIn.received(), inherited + QStringList({second}));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QCOMPARE(bench.session.filePath(), first);
#endif
  }

  void aHiddenWorkbenchShowsWhenItsWorkerCannotAsk() {
    QTemporaryDir directory;
    const QString file = writeFixture(directory, QStringLiteral("asked.bin"));
    {
      // The worker stops while the question is on its way.
      Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.connected(), OpenTimeoutMs);
      bench.window->askHowToLoad(file);
      bench.session.restart();
      QTRY_VERIFY_WITH_TIMEOUT(bench.window->isVisible(), OpenTimeoutMs);
    }
    // No worker can start at all: the workbench says so, and stays open.
    const QString worker = directory.filePath(QStringLiteral("late-worker"));
    Workbench bench(worker, false);
    QSignalSpy closed(bench.window.get(), &MainWindow::shutdownAccepted);
    bench.window->askHowToLoad(file);
    QTRY_VERIFY_WITH_TIMEOUT(bench.window->isVisible(), OpenTimeoutMs);
    QCOMPARE(closed.size(), 0);
#ifndef Q_OS_WIN
    // Once one can, declining a load no longer closes it.
    QVERIFY(QFile::link(QString::fromLocal8Bit(TEST_WORKER), worker));
    bench.session.restart();
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.connected(), OpenTimeoutMs);
    int declined = 0;
    QTimer declining;
    connect(&declining, &QTimer::timeout, &declining, [&declined] {
      if (auto *dialog = qobject_cast<LoadFileDialog *>(
              QApplication::activeModalWidget())) {
        ++declined;
        dialog->reject();
      }
    });
    declining.start(10);
    QVERIFY(dropFile(bench.window.get(), file));
    QTRY_COMPARE_WITH_TIMEOUT(declined, 1, OpenTimeoutMs);
    QTest::qWait(50);
    QCOMPARE(closed.size(), 0);
    QVERIFY(bench.window->isVisible());
#endif
  }

  void aWorkbenchStartedToLoadAFileClosesWhenThatIsDeclined() {
    QTemporaryDir directory;
    const QString file = writeFixture(directory, QStringLiteral("asked.bin"));
    {
      Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
      QSignalSpy closed(bench.window.get(), &MainWindow::shutdownAccepted);
      int declined = 0;
      QTimer declining;
      connect(&declining, &QTimer::timeout, &declining, [&declined] {
        if (auto *dialog = qobject_cast<LoadFileDialog *>(
                QApplication::activeModalWidget())) {
          ++declined;
          dialog->reject();
        }
      });
      declining.start(10);
      bench.window->askHowToLoad(file);
      QTRY_COMPARE_WITH_TIMEOUT(closed.size(), 1, OpenTimeoutMs);
      QCOMPARE(declined, 1);
      QVERIFY(!bench.window->isVisible());
      QVERIFY(!bench.session.loaded());
    }
    // Accepted, it loads the file and shows like any other.
    Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
    LoadDialogAcceptor loadDialogs;
    QSignalSpy closed(bench.window.get(), &MainWindow::shutdownAccepted);
    bench.window->askHowToLoad(file);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(loadDialogs.accepted() > 0);
    QTRY_VERIFY(bench.window->isVisible());
    QCOMPARE(closed.size(), 0);
  }

  void commandHistoryKeepsAnotherWorkbenchsLines() {
    const QString key = QStringLiteral("output/history");
    const auto original = QSettings().value(key);
    const auto restore = qScopeGuard([&] {
      if (original.isValid())
        QSettings().setValue(key, original);
      else
        QSettings().remove(key);
    });
    QSettings().remove(key);
    Workbench bench;
    // Another workbench adds a line after this one read the history.
    QSettings().setValue(key, QStringList{QStringLiteral("theirs")});
    auto *command =
        bench.window->findChild<OutputWindow *>()->findChild<QLineEdit *>();
    QVERIFY(command);
    command->setText(QStringLiteral("ours"));
    QTest::keyClick(command, Qt::Key_Return);
    QCOMPARE(QSettings().value(key).toStringList(),
             QStringList({QStringLiteral("theirs"), QStringLiteral("ours")}));
  }

  void aRefusedOpenForgetsWhatWaitedForIt() {
    QTemporaryDir directory;
    const QString file = writeFixture(directory, QStringLiteral("held.bin"));
    Session holder(QString::fromLocal8Bit(TEST_WORKER));
    holder.open(file);
    QTRY_VERIFY_WITH_TIMEOUT(holder.loaded(), OpenTimeoutMs);
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    QSignalSpy refused(&bench.session, &Session::openFailed);
    // A command line and a link wait for the file named with them.
    const QString waiting = QStringLiteral("waiting-command");
    bench.window->runAfterOpen({waiting});
    const auto parsed =
        parseDeepLink(QStringLiteral("neverd:///held.bin/addresses?ea=") +
                      hexAddress(Base + 0x44));
    QVERIFY(parsed.link);
    bench.window->openLinkAfterOpen(*parsed.link);
    bench.window->openFile(file);
    QTRY_COMPARE_WITH_TIMEOUT(refused.size(), 1, OpenTimeoutMs);
    // The next file the user opens gets neither.
    QSignalSpy opened(&bench.session, &Session::opened);
    bench.window->openFile(writeFixture(directory, QStringLiteral("next.bin")));
    QTRY_COMPARE_WITH_TIMEOUT(opened.size(), 1, OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(bench.window->disassembly()->currentItem(),
                             OpenTimeoutMs);
    QTest::qWait(100);
    QVERIFY(bench.window->disassembly()->currentItem() !=
            std::optional<Address>(Base + 0x44));
    auto *log = bench.window->findChild<OutputWindow *>()
                    ->findChild<QPlainTextEdit *>();
    QVERIFY(log);
    QVERIFY2(!log->toPlainText().contains(waiting),
             qPrintable(log->toPlainText()));
    QVERIFY(!log->toPlainText().contains(QStringLiteral("names held.bin")));
  }

  void aFileOpenInAnotherWorkbenchSaysSo() {
    QTemporaryDir directory;
    const QString file = writeFixture(directory, QStringLiteral("held.bin"));
    Workbench holder;
    LoadDialogAcceptor loadDialogs;
    holder.window->openFile(file);
    QTRY_VERIFY_WITH_TIMEOUT(holder.session.loaded(), OpenTimeoutMs);
    Session other(QString::fromLocal8Bit(TEST_WORKER));
    other.open(writeFixture(directory, QStringLiteral("own.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(other.loaded(), OpenTimeoutMs);
    const QString own = other.filePath();
    QSignalSpy messages(&other, &Session::message);
    QSignalSpy refused(&other, &Session::openFailed);
    other.open(file);
    QTRY_COMPARE_WITH_TIMEOUT(refused.size(), 1, OpenTimeoutMs);
    const auto refusal = [&messages] {
      for (const auto &message : messages)
        if (message.at(1).toInt() == 2)
          return message.at(0).toString();
      return QString();
    };
    QVERIFY2(refusal().contains(QStringLiteral("another NeverD")),
             qPrintable(refusal()));
    // Each keeps the program it had.
    QVERIFY(other.loaded());
    QCOMPARE(other.filePath(), own);
    QVERIFY(holder.session.loaded());
  }

  void aHeldFileIsRefusedBeforeAskingToSaveOrDiscard() {
    QTemporaryDir directory;
    const QString held = writeFixture(directory, QStringLiteral("held.bin"));
    const QString free = writeFixture(directory, QStringLiteral("free.bin"));
    const QString database = directory.filePath(QStringLiteral("held.nddb"));
    Session holder(QString::fromLocal8Bit(TEST_WORKER));
    holder.open(held);
    QTRY_VERIFY_WITH_TIMEOUT(holder.loaded(), OpenTimeoutMs);
    QSignalSpy packed(&holder, &Session::databaseSaved);
    holder.packDatabase(database);
    QTRY_COMPARE_WITH_TIMEOUT(packed.size(), 1, OpenTimeoutMs);
    Session databaseHolder(QString::fromLocal8Bit(TEST_WORKER));
    databaseHolder.open(database);
    QTRY_VERIFY_WITH_TIMEOUT(databaseHolder.loaded(), OpenTimeoutMs);

    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("edited.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    const QString edited = bench.session.filePath();
    bench.session.setComment(Base, QStringLiteral("staged here"));
    QTRY_VERIFY(bench.session.dirty());
    QSignalSpy asked(&bench.session, &Session::transitionRequested);
    QSignalSpy refused(&bench.session, &Session::openFailed);
    QSignalSpy messages(&bench.session, &Session::message);
    // Answered from here on, so that a question that should not come up fails
    // this test instead of waiting for an answer.
    auto answer = QMessageBox::Cancel;
    std::function<void()> whileAsked;
    QTimer answering;
    connect(&answering, &QTimer::timeout, &answering, [&] {
      auto *box =
          qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
      if (!box)
        return;
      if (whileAsked)
        std::exchange(whileAsked, {})();
      box->button(answer)->click();
    });
    answering.start(5);
    // Neither question comes up, and the edited program stays as it was.
    for (const auto &[path, says] :
         {std::pair(held, QStringLiteral("This file may")),
          std::pair(database, QStringLiteral("This database may"))}) {
      messages.clear();
      refused.clear();
      bench.session.open(path);
      QCOMPARE(refused.size(), 1);
      QCOMPARE(asked.size(), 0);
      QCOMPARE(messages.size(), 1);
      QVERIFY2(messages.first().first().toString().contains(says),
               qPrintable(messages.first().first().toString()));
      QVERIFY(bench.session.loaded());
      QVERIFY(bench.session.dirty());
      QCOMPARE(bench.session.filePath(), edited);
    }
    // A file nobody holds still asks, and asking leaves nothing beside it.
    refused.clear();
    bench.session.open(free);
    QCOMPARE(asked.size(), 1);
    QCOMPARE(refused.size(), 0);
    QVERIFY(!QFileInfo::exists(free + QStringLiteral(".neverd")));
    QCOMPARE(bench.session.filePath(), edited);
#ifndef Q_OS_WIN
    // Its own program under another name is not another workbench's.
    const QString alias = directory.filePath(QStringLiteral("alias.bin"));
    QVERIFY(QFile::link(edited, alias));
    bench.session.open(alias);
    QCOMPARE(asked.size(), 2);
    QCOMPARE(refused.size(), 0);
    QCOMPARE(bench.session.filePath(), edited);
#endif
    // A refused open leaves the open that is waiting for an answer.
    answer = QMessageBox::Discard;
    whileAsked = [&] {
      bench.session.open(held);
      QCOMPARE(refused.size(), 1);
    };
    QSignalSpy opened(&bench.session, &Session::opened);
    bench.session.open(free);
    QTRY_COMPARE_WITH_TIMEOUT(opened.size(), 1, OpenTimeoutMs);
    QCOMPARE(bench.session.filePath(), free);
  }

  void savingADatabaseChangedSinceItOpenedAsksFirst() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("shared.bin"));
    const auto database = directory.filePath(QStringLiteral("shared.nddb"));
    // Another workbench, on the binary, packs into the database.
    Session other(QString::fromLocal8Bit(TEST_WORKER));
    other.open(path);
    QTRY_VERIFY_WITH_TIMEOUT(other.loaded(), OpenTimeoutMs);
    QSignalSpy packed(&other, &Session::databaseSaved);
    const auto packTheirs = [&](const QString &name) -> bool {
      const auto before = packed.size();
      other.rename(Base + 0x140, name);
      if (!QTest::qWaitFor(
              [&] {
                return readAll(path + ".neverd/renames.json")
                    .contains(name.toUtf8());
              },
              OpenTimeoutMs))
        return false;
      other.packDatabase(database);
      return QTest::qWaitFor([&] { return packed.size() > before; },
                             OpenTimeoutMs);
    };
    QVERIFY(packTheirs(QStringLiteral("theirs_first")));
    const auto held = [&] {
      QString error;
      const auto contents = ProjectDatabase::read(database, &error);
      return contents ? contents->sidecars.value(
                            QStringLiteral(".neverd-renames.json"))
                      : QByteArray();
    };

    Workbench bench;
    bench.window->openFile(database);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.session.rename(Base + 0x140, QStringLiteral("ours"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.databaseOutOfDate(), OpenTimeoutMs);
    QVERIFY(packTheirs(QStringLiteral("theirs_second")));

    int conflicts = 0;
    bool cancelIsDefault = true;
    QString question;
    auto answer = QMessageBox::Cancel;
    QTimer answering;
    connect(&answering, &QTimer::timeout, &answering, [&] {
      auto *box =
          qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
      if (!box)
        return;
      if (box->text().contains(QStringLiteral("changed after"))) {
        ++conflicts;
        question = box->text();
        cancelIsDefault =
            cancelIsDefault &&
            box->defaultButton() == box->button(QMessageBox::Cancel);
        box->button(answer)->click();
      } else {
        box->button(QMessageBox::Save)->click();
      }
    });
    answering.start(5);
    QSignalSpy saved(&bench.session, &Session::databaseSaved);

    // Cancelling leaves the database as the other workbench left it.
    bench.session.save();
    QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, OpenTimeoutMs);
    QVERIFY(!saved.last().first().toBool());
    QCOMPARE(conflicts, 1);
    QVERIFY2(question.contains(QStringLiteral("shared.nddb")),
             qPrintable(question));
    QVERIFY(held().contains("theirs_second"));
    QVERIFY(!held().contains("ours"));
    QVERIFY(bench.session.databaseOutOfDate());

    // Quitting stops with it, and so can go on being asked.
    QSignalSpy approved(&bench.session, &Session::quitApproved);
    QVERIFY(!bench.session.requestQuit());
    QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 2, OpenTimeoutMs);
    QVERIFY(!saved.last().first().toBool());
    QCOMPARE(conflicts, 2);
    QTest::qWait(50);
    QCOMPARE(approved.size(), 0);
    QVERIFY(bench.session.databaseOutOfDate());

    // Replacing writes this workbench's project, which it then knows the
    // database holds: the next save asks nothing.
    answer = QMessageBox::Save;
    bench.session.save();
    QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 3, OpenTimeoutMs);
    QVERIFY(saved.last().first().toBool());
    QCOMPARE(conflicts, 3);
    QVERIFY(held().contains("ours"));
    QVERIFY(!held().contains("theirs_second"));
    QTRY_VERIFY(!bench.session.databaseOutOfDate());
    bench.session.rename(Base + 0x140, QStringLiteral("ours_again"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.databaseOutOfDate(), OpenTimeoutMs);
    bench.session.save();
    QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 4, OpenTimeoutMs);
    QVERIFY(saved.last().first().toBool());
    QCOMPARE(conflicts, 3);
    QVERIFY(held().contains("ours_again"));

    // Saves that overlap do not take each other for another workbench.
    for (const auto &name :
         {QStringLiteral("overlap_one"), QStringLiteral("overlap_two"),
          QStringLiteral("overlap_three")}) {
      bench.session.rename(Base + 0x140, name);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.databaseOutOfDate(),
                               OpenTimeoutMs);
      bench.session.save();
      bench.session.save();
      bench.session.save();
      QTRY_VERIFY_WITH_TIMEOUT(!bench.session.databaseOutOfDate() &&
                                   held().contains(name.toUtf8()),
                               OpenTimeoutMs);
    }
    QCOMPARE(conflicts, 3);
    QTRY_VERIFY(!bench.session.dirty());
#ifndef Q_OS_WIN
    // So does a pack into the same database under another spelling.
    const QString folder = directory.filePath(QStringLiteral("folder"));
    QVERIFY(QFile::link(directory.path(), folder));
    bench.session.rename(Base + 0x140, QStringLiteral("before_alias"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.databaseOutOfDate(), OpenTimeoutMs);
    const auto packs = saved.size();
    bench.session.packDatabase(folder + QStringLiteral("/shared.nddb"));
    QTRY_COMPARE_WITH_TIMEOUT(saved.size(), packs + 1, OpenTimeoutMs);
    QVERIFY(saved.last().first().toBool());
    bench.session.rename(Base + 0x140, QStringLiteral("after_alias"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.databaseOutOfDate(), OpenTimeoutMs);
    bench.session.save();
    QTRY_VERIFY_WITH_TIMEOUT(held().contains("after_alias"), OpenTimeoutMs);
    QCOMPARE(conflicts, 3);
    QTRY_VERIFY(!bench.session.dirty());
#endif

    // A save a quit asks for can replace it too, and the quit then goes on.
    QVERIFY(packTheirs(QStringLiteral("theirs_third")));
    bench.session.rename(Base + 0x140, QStringLiteral("ours_last"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.databaseOutOfDate(), OpenTimeoutMs);
    QVERIFY(!bench.session.requestQuit());
    QTRY_COMPARE_WITH_TIMEOUT(approved.size(), 1, OpenTimeoutMs);
    answering.stop();
    QCOMPARE(conflicts, 4);
    QVERIFY(cancelIsDefault);
    QVERIFY(held().contains("ours_last"));
  }

  void aDatabaseThatCannotBeSavedStopsTheQuit() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("stuck.bin"));
    const auto database = directory.filePath(QStringLiteral("stuck.nddb"));
    {
      Workbench packer;
      packer.window->openFile(path);
      QTRY_VERIFY_WITH_TIMEOUT(packer.session.loaded(), OpenTimeoutMs);
      QSignalSpy packed(&packer.session, &Session::databaseSaved);
      packer.session.packDatabase(database);
      QTRY_COMPARE_WITH_TIMEOUT(packed.size(), 1, OpenTimeoutMs);
    }
    Workbench bench;
    bench.window->openFile(database);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.session.rename(Base + 0x140, QStringLiteral("kept_edit"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.databaseOutOfDate(), OpenTimeoutMs);
    // Something else takes the database's name.
    {
      QFile replaced(database);
      QVERIFY(replaced.open(QIODevice::WriteOnly | QIODevice::Truncate));
      replaced.write("no longer a database, and too short to be taken for one");
    }
    QTimer answering;
    connect(&answering, &QTimer::timeout, &answering, [] {
      if (auto *box =
              qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
        box->button(QMessageBox::Save)->click();
    });
    answering.start(5);
    QSignalSpy saved(&bench.session, &Session::databaseSaved);
    QSignalSpy approved(&bench.session, &Session::quitApproved);
    QVERIFY(!bench.session.requestQuit());
    QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, OpenTimeoutMs);
    answering.stop();
    QVERIFY(!saved.first().first().toBool());
    QTest::qWait(50);
    QCOMPARE(approved.size(), 0);
    QVERIFY(bench.session.loaded());
    QVERIFY(bench.session.databaseOutOfDate());
    QVERIFY(readAll(bench.session.filePath() +
                    QStringLiteral(".neverd/renames.json"))
                .contains("kept_edit"));
  }

  void aDatabaseOpenInAnotherWorkbenchKeepsItsEdits() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("team.bin"));
    const auto database = directory.filePath(QStringLiteral("team.nddb"));
    {
      Workbench packer;
      LoadDialogAcceptor loadDialogs;
      packer.window->openFile(path);
      QTRY_VERIFY_WITH_TIMEOUT(packer.session.loaded(), OpenTimeoutMs);
      QSignalSpy packed(&packer.session, &Session::databaseSaved);
      packer.session.packDatabase(database);
      QTRY_COMPARE_WITH_TIMEOUT(packed.size(), 1, OpenTimeoutMs);
    }
    Workbench holder;
    holder.window->openFile(database);
    QTRY_VERIFY_WITH_TIMEOUT(holder.session.loaded(), OpenTimeoutMs);
    // An edit lives beside the working copy until Save writes it back.
    holder.session.rename(Base + 0x140, QStringLiteral("held_edit"));
    QTRY_VERIFY_WITH_TIMEOUT(holder.session.databaseOutOfDate(), OpenTimeoutMs);
    const QString renames =
        holder.session.filePath() + QStringLiteral(".neverd/renames.json");
    QVERIFY(readAll(renames).contains("held_edit"));

    // Another workbench is refused before it unpacks over that working copy.
    Session other(QString::fromLocal8Bit(TEST_WORKER));
    QSignalSpy messages(&other, &Session::message);
    other.open(database);
    const auto refusal = [&messages] {
      for (const auto &message : messages)
        if (message.at(1).toInt() == 2)
          return message.at(0).toString();
      return QString();
    };
    QTRY_VERIFY_WITH_TIMEOUT(!refusal().isEmpty(), OpenTimeoutMs);
    QVERIFY2(refusal().contains(QStringLiteral("another NeverD")),
             qPrintable(refusal()));
    QVERIFY(!other.loaded());
    QVERIFY(readAll(renames).contains("held_edit"));
    QVERIFY(holder.session.databaseOutOfDate());

    // The holder's own worker has the lock, so it can open the database again
    // once its edit is saved.
    QSignalSpy saved(&holder.session, &Session::databaseSaved);
    holder.session.save();
    QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, OpenTimeoutMs);
    QTRY_VERIFY(!holder.session.dirty());
    QSignalSpy reopened(&holder.session, &Session::opened);
    holder.session.open(database);
    QTRY_COMPARE_WITH_TIMEOUT(reopened.size(), 1, OpenTimeoutMs);
    QVERIFY(holder.session.loaded());

    // Once the holder lets go, the other workbench opens it with the edit.
    holder.session.closeFile();
    QTRY_VERIFY_WITH_TIMEOUT(holder.session.connected(), OpenTimeoutMs);
    other.open(database);
    QTRY_VERIFY_WITH_TIMEOUT(other.loaded(), OpenTimeoutMs);
    QVERIFY(readAll(renames).contains("held_edit"));
  }

  void linksCopyAndOpenTheirPlaces() {
    // Copy link names the place the disassembly shows, and a link opens its
    // place in the view it asks for, as IDA's open_ida_link does; another
    // build, an address the program lacks or a bookmark it lacks is refused.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("fixture.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    const QString hash =
        bench.session.metadata().value(QStringLiteral("sha256")).toString();
    QCOMPARE(hash.size(), 64);
    auto *disassembly = bench.window->disassembly();
    disassembly->navigate(Base + 0x44);
    QTRY_COMPARE(disassembly->currentItem(),
                 std::optional<Address>(Base + 0x44));
    disassembly->focusContent();
    clearClipboard();
    QTRY_VERIFY(bench.action(ActionId::EditCopyLink)->isEnabled());
    bench.action(ActionId::EditCopyLink)->trigger();
    QCOMPARE(QApplication::clipboard()->text(),
             QStringLiteral("neverd:///fixture.bin/addresses?rva=0x44"
                            "&sha256=%1")
                 .arg(hash.left(16)));

    QString error;
    const auto open = [&](const QString &text) {
      error = QStringLiteral("unanswered");
      const ParsedLink parsed = parseDeepLink(text);
      if (!parsed.link) {
        error = parsed.error;
        return;
      }
      bench.window->openLink(*parsed.link,
                             [&](const QString &result) { error = result; });
    };
    // A function by an address inside it, shown from its entry.
    open(QStringLiteral(
        "neverd:///fixture.bin/functions?rva=0x48&view=pseudocode"));
    QTRY_COMPARE_WITH_TIMEOUT(error, QString(), OpenTimeoutMs);
    QTRY_VERIFY(bench.codeView(QStringLiteral("source")));
    QTRY_COMPARE_WITH_TIMEOUT(
        bench.codeView(QStringLiteral("source"))->text()->function(),
        std::optional<Address>(Base + 0x40), OpenTimeoutMs);
    open(QStringLiteral("neverd:///addresses?ea=%1&view=graph")
             .arg(hexAddress(Base + 0x52)));
    QTRY_COMPARE_WITH_TIMEOUT(error, QString(), OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(disassembly->graphMode() &&
                                 disassembly->graph()->loaded(),
                             OpenTimeoutMs);
    QTRY_COMPARE(disassembly->currentFunction(),
                 std::optional<Address>(Base + 0x50));

    open(QStringLiteral("neverd:///addresses?rva=0x52&view=disasm"));
    QTRY_COMPARE_WITH_TIMEOUT(error, QString(), OpenTimeoutMs);
    QTRY_COMPARE(disassembly->currentItem(),
                 std::optional<Address>(Base + 0x52));
    open(QStringLiteral("neverd:///fixture.bin/functions?rva=0x40&sha256=%1")
             .arg(hash.startsWith(QLatin1String("00000000"))
                      ? QStringLiteral("ffffffff")
                      : QStringLiteral("00000000")));
    QTRY_VERIFY(error.startsWith(
        QStringLiteral("The link names another build of the input")));
    QCOMPARE(disassembly->currentItem(), std::optional<Address>(Base + 0x52));
    open(QStringLiteral("neverd:///addresses?rva=0x7fffffff"));
    QTRY_VERIFY(error.startsWith(QStringLiteral("The link's address")));
    QCOMPARE(disassembly->currentItem(), std::optional<Address>(Base + 0x52));
    open(QStringLiteral("neverd:///bookmarks?rva=0x40"));
    QTRY_VERIFY(error.startsWith(QStringLiteral("No bookmark is at")));
    QCOMPARE(disassembly->currentItem(), std::optional<Address>(Base + 0x52));
  }

  void externalLinksPreserveWindowState_data() {
    QTest::addColumn<bool>("maximized");
    QTest::addColumn<bool>("minimized");
    QTest::newRow("normal") << false << false;
    QTest::newRow("maximized") << true << false;
    QTest::newRow("normal-minimized") << false << true;
    QTest::newRow("maximized-minimized") << true << true;
  }

  void externalLinksPreserveWindowState() {
    QFETCH(bool, maximized);
    QFETCH(bool, minimized);
    Theme::instance().apply();
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    if (maximized)
      bench.window->showMaximized();
    bench.window->openFile(writeFixture(directory, "window-link.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(QTest::qWaitForWindowExposed(bench.window.get()));
    const auto state = maximized ? Qt::WindowMaximized : Qt::WindowNoState;
    QTRY_COMPARE(bench.window->windowHandle()->windowState(), state);
    const auto geometry = bench.window->geometry();
    if (minimized) {
      bench.window->showMinimized();
      QTRY_VERIFY(bench.window->isMinimized());
    }

    QLocalSocket socket;
    socket.connectToServer(bench.window->instanceServer().serverName());
    QVERIFY(socket.waitForConnected(1000));
    socket.write("{\"cmd\":\"open_link\",\"uri\":\"neverd:///"
                 "window-link.bin/addresses?rva=0x52\"}\n");
    QByteArray reply;
    QTRY_VERIFY_WITH_TIMEOUT((reply += socket.readAll()).contains('\n'),
                             OpenTimeoutMs);
    const auto result =
        QJsonDocument::fromJson(reply.left(reply.indexOf('\n'))).object();
    QCOMPARE(result.value("status").toString(), QStringLiteral("ok"));
    QTRY_VERIFY(!bench.window->isMinimized());
    QVERIFY(QTest::qWaitForWindowExposed(bench.window.get()));
    QCOMPARE(bench.window->isMaximized(), maximized);
    QTRY_COMPARE(bench.window->windowHandle()->windowState(), state);
    QCOMPARE(bench.window->geometry(), geometry);
    QTRY_COMPARE(bench.window->disassembly()->currentItem(),
                 std::optional<Address>(Base + 0x52));
  }

  void otherProgramsFindTheWorkbenchAndOpenLinksInIt() {
    // As IDA 9.4's IPC server: get_info names the program, and open_link
    // opens a link in this window; hcli's requests, without a newline, are
    // answered too.  The server lives where only this user can reach it.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    auto &server = bench.window->instanceServer();
    QVERIFY2(server.listening(), qPrintable(server.errorString()));
#ifndef Q_OS_WIN
    QCOMPARE(QFileInfo(server.serverName()).absolutePath(),
             InstanceServer::directory());
    QCOMPARE(QFileInfo(InstanceServer::directory()).permissions() &
                 (QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup |
                  QFile::ReadOther | QFile::WriteOther | QFile::ExeOther),
             QFileDevice::Permissions());
#endif
    const auto instances = InstanceServer::discover();
    const auto instance = std::find_if(
        instances.begin(), instances.end(),
        [&](const InstanceServer::Instance &instance) {
          return instance.server == server.serverName() &&
                 instance.pid == QCoreApplication::applicationPid();
        });
    QVERIFY(instance != instances.end());
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("fixture.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);

    QLocalSocket socket;
    socket.connectToServer(instance->server);
    QVERIFY(socket.waitForConnected(1000));
    const auto ask = [&](const QByteArray &request) {
      socket.write(request);
      QByteArray reply;
      QTest::qWaitFor(
          [&] {
            reply += socket.readAll();
            return reply.contains('\n');
          },
          OpenTimeoutMs);
      return QJsonDocument::fromJson(reply.left(reply.indexOf('\n'))).object();
    };
    const QJsonObject info = ask("{\"cmd\":\"get_info\"}\n");
    QCOMPARE(info.value(QStringLiteral("status")).toString(),
             QStringLiteral("ok"));
    QVERIFY(info.value(QStringLiteral("loaded")).toBool());
    QCOMPARE(info.value(QStringLiteral("input_name")).toString(),
             QStringLiteral("fixture.bin"));
    QCOMPARE(info.value(QStringLiteral("input")).toString(),
             bench.session.filePath());
    QVERIFY(info.value(QStringLiteral("analysis_complete")).isBool());
    QCOMPARE(
        info.value(QStringLiteral("sha256")).toString(),
        bench.session.metadata().value(QStringLiteral("sha256")).toString());
    QCOMPARE(info.value(QStringLiteral("pid")).toInteger(),
             QCoreApplication::applicationPid());
    QCOMPARE(ask("{\"cmd\":\"ping\"}").value(QStringLiteral("status")),
             QJsonValue(QStringLiteral("ok")));
    QCOMPARE(ask("{\"cmd\":\"is_analysis_complete\"}\n")
                 .value(QStringLiteral("status")),
             QJsonValue(QStringLiteral("ok")));
    const QJsonObject opened =
        ask("{\"cmd\":\"open_link\",\"uri\":\"neverd:///fixture.bin/"
            "addresses?rva=0x52\"}\n");
    QVERIFY2(opened.value(QStringLiteral("status")).toString() ==
                 QLatin1String("ok"),
             qPrintable(QJsonDocument(opened).toJson()));
    QTRY_COMPARE(bench.window->disassembly()->currentItem(),
                 std::optional<Address>(Base + 0x52));
    const QJsonObject location = ask("{\"cmd\":\"get_info\"}\n")
                                     .value(QStringLiteral("location"))
                                     .toObject();
    QCOMPARE(addressValue(location.value(QStringLiteral("address"))),
             std::optional<Address>(Base + 0x52));
    QCOMPARE(addressValue(location.value(QStringLiteral("rva"))),
             std::optional<Address>(0x52));
    QCOMPARE(ask("{\"cmd\":\"open_link\",\"uri\":\"neverd:///types\"}\n")
                 .value(QStringLiteral("message"))
                 .toString(),
             QStringLiteral("A types link names its type with name=."));
    QCOMPARE(ask("{\"cmd\":\"rename\"}\n")
                 .value(QStringLiteral("message"))
                 .toString(),
             QStringLiteral("Unknown command: rename"));
    QCOMPARE(ask("[1]\n").value(QStringLiteral("message")).toString(),
             QStringLiteral("Expected a JSON object"));
  }

  void instanceRequestsRespectTheirByteLimit_data() {
    QTest::addColumn<int>("extraBytes");
    QTest::addColumn<bool>("newline");
    QTest::addColumn<bool>("complete");
    QTest::addColumn<int>("requests");
    QTest::newRow("limit-newline") << 0 << true << true << 1;
    QTest::newRow("limit-no-newline") << 0 << false << true << 1;
    QTest::newRow("oversized-newline") << 1 << true << true << 1;
    QTest::newRow("oversized-no-newline") << 1 << false << true << 1;
    QTest::newRow("oversized-incomplete") << 1 << false << false << 1;
    QTest::newRow("limit-per-message") << 0 << true << true << 2;
  }

  void instanceRequestsRespectTheirByteLimit() {
    QFETCH(int, extraBytes);
    QFETCH(bool, newline);
    QFETCH(bool, complete);
    QFETCH(int, requests);
    InstanceServer server;
    int opened = 0;
    server.setLinkHandler([&](const DeepLink &, auto done) {
      ++opened;
      done({});
    });
    QVERIFY2(server.start(), qPrintable(server.errorString()));
    QLocalSocket socket;
    socket.connectToServer(server.serverName());
    QVERIFY(socket.waitForConnected(
        ::neverd::limits::gui::kInstanceServerRequestTimeoutMs));
    // The same valid link at the boundary must open, while a larger JSON
    // object must be refused before the handler sees it, with or without
    // a newline. Multiple bounded requests may share a connection.
    QByteArray request = "{\"cmd\":\"open_link\",\"uri\":\"neverd:///"
                         "addresses?ea=1\",\"padding\":\"";
    const QByteArray suffix = complete ? "\"}" : "\" ";
    const int limit = ::neverd::limits::gui::kInstanceServerMaxRequestBytes;
    request +=
        QByteArray(limit + extraBytes - request.size() - suffix.size(), 'x');
    request += suffix;
    if (newline)
      request += '\n';
    const QByteArray wire = request.repeated(requests);
    QCOMPARE(socket.write(wire), qint64(wire.size()));
    QByteArray replies;
    QVERIFY(QTest::qWaitFor(
        [&] {
          replies += socket.readAll();
          return replies.count('\n') == requests;
        },
        OpenTimeoutMs));
    const bool accepted = extraBytes == 0;
    QCOMPARE(opened, accepted ? requests : 0);
    for (const QByteArray &line : replies.trimmed().split('\n')) {
      const QJsonObject reply = QJsonDocument::fromJson(line).object();
      QCOMPARE(reply.value(QStringLiteral("status")).toString(),
               accepted ? QStringLiteral("ok") : QStringLiteral("error"));
      if (!accepted)
        QCOMPARE(reply.value(QStringLiteral("message")).toString(),
                 QStringLiteral("Request exceeds %1 bytes").arg(limit));
    }
    if (!accepted)
      QTRY_COMPARE(socket.state(), QLocalSocket::UnconnectedState);
  }

  void instanceServingCanBeDisabled() {
    const auto restore =
        qScopeGuard([] { QSettings().remove(settings::InstancesDisabled); });
    QSettings().setValue(settings::InstancesDisabled, true);
    InstanceServer server;
    QVERIFY(!server.start());
    QVERIFY(!server.listening());
    QVERIFY(!server.errorString().isEmpty());
    QSettings().setValue(settings::InstancesDisabled, false);
    QVERIFY2(server.start(), qPrintable(server.errorString()));
    QVERIFY(server.listening());
  }

  void interactionSamplingWaitsForTheCompletedFunctionCatalog() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("chooser-refresh.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.analysisComplete(), OpenTimeoutMs);
    const auto background = bench.session.background();
    const auto publish = [&](QString state, int count) {
      auto next = background;
      next["state"] = state;
      next["functions"] = count;
      SessionTestAccess::receive(
          bench.session,
          {{"type", "heartbeat"},
           {"project_id", bench.session.queries().projectId()},
           {"background_sequence",
            SessionTestAccess::nextBackgroundSequence(bench.session)},
           {"background", next}});
    };
    publish("building", 600);
    QVERIFY(!bench.session.analysisComplete());
    InteractionMetrics metrics(*bench.window, bench.session,
                               directory.filePath("interactions.json"),
                               NativeOpenTimeoutMs, nullptr);
    emit bench.window->firstContentPainted();
    bool delivered = false;
    QTimer::singleShot(0, &metrics, [&] { delivered = true; });
    QTRY_VERIFY(delivered);
    QVERIFY(!InteractionMetricsTestAccess::started(metrics));
    QCOMPARE(InteractionMetricsTestAccess::samples(metrics), 0);

    // The completed catalog differs from open-time metadata. The worker's
    // existing discovery fixture adds one identity when this marker appears.
    QVERIFY(!writeFixture(directory, "chooser-refresh.bin.discover").isEmpty());
    publish("ready", 601);
    QTRY_VERIFY_WITH_TIMEOUT(InteractionMetricsTestAccess::samples(metrics) > 0,
                             OpenTimeoutMs);
    QCOMPARE(bench.session.metadata().value("function_count").toInt(), 600);
    QCOMPARE(InteractionMetricsTestAccess::functionCount(metrics), 601);
  }

  void pseudocodeMeasurementWaitsForThePendingListingJump() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("source-cache.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.analysisComplete(), OpenTimeoutMs);
    QVERIFY(!bench.codeView("source"));
    auto *listing = bench.window->disassembly()->listing();
    listing->jumpTo(Base + 16);
    QVERIFY(listing->jumpPending());
    InteractionMetrics metrics(*bench.window, bench.session,
                               directory.filePath("interactions.json"),
                               NativeOpenTimeoutMs, nullptr, Base + 16);
    bool done = false;
    connect(bench.window.get(), &MainWindow::codeDocumentOpened, this,
            [](CodeView *opened) { opened->text()->clearFocus(); });
    InteractionMetricsTestAccess::openPseudocode(metrics, Base + 16,
                                                 [&] { done = true; });
    QTRY_VERIFY_WITH_TIMEOUT(done, OpenTimeoutMs);
    const auto result = InteractionMetricsTestAccess::pseudocodeResult(metrics);
    QCOMPARE(result.value("samples").toInt(), 1);
    QCOMPARE(result.value("missed").toInt(), 0);
    QVERIFY(result.value("detail")
                .toArray()
                .first()
                .toObject()
                .value("bytes")
                .toInt() > 0);
    auto *view = bench.codeView("source");
    QVERIFY(view);
    QVERIFY(view->text()->complete());
    QCOMPARE(view->text()->function(), std::optional<Address>(Base + 16));
  }

  void pseudocodeMeasurementRequiresTheRequestedCompleteDocument_data() {
    QTest::addColumn<QString>("fixture");
    QTest::addColumn<bool>("success");
    QTest::newRow("complete-after-cancellation")
        << QStringLiteral("source-export.bin") << true;
    QTest::newRow("error-page-is-not-source")
        << QStringLiteral("source-export-fail.bin") << false;
  }

  void pseudocodeMeasurementRequiresTheRequestedCompleteDocument() {
    QFETCH(QString, fixture);
    QFETCH(bool, success);
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(writeFixture(directory, fixture));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.analysisComplete(), OpenTimeoutMs);
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView("source");
    QVERIFY(view);
    view->showFunction(Base + 16);
    QVERIFY(view->text()->loading());
    InteractionMetrics metrics(*bench.window, bench.session,
                               directory.filePath("interactions.json"),
                               NativeOpenTimeoutMs, nullptr);
    bool done = false;
    InteractionMetricsTestAccess::pseudocode(metrics, view, Base + 16,
                                             [&] { done = true; });
    QTRY_VERIFY_WITH_TIMEOUT(done, OpenTimeoutMs);
    const auto result = InteractionMetricsTestAccess::pseudocodeResult(metrics);
    QCOMPARE(result.value("samples").toInt(), success ? 1 : 0);
    QCOMPARE(result.value("missed").toInt(), success ? 0 : 1);
    QCOMPARE(view->text()->complete(), success);
    QCOMPARE(view->text()->function(), std::optional<Address>(Base + 16));
    const auto detail = result.value("detail").toArray();
    QCOMPARE(detail.size(), 1);
    QCOMPARE(detail[0].toObject().contains("ms"), success);
    QCOMPARE(detail[0].toObject().contains("painted_monotonic_ns"), success);
    if (!success)
      QVERIFY(detail[0].toObject().value("missed").toString().contains(
          "fixture export preparation failed"));
  }

  void analysisCompletionDoesNotRequireAnUnsupportedReferenceIndex() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("source-cache-evm.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(
        bench.session.background().value("state").toString(),
        QStringLiteral("unavailable"), OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.queries().analysisComplete(),
                             OpenTimeoutMs);
    QVERIFY(!bench.session.indexReady());
    QVERIFY(bench.session.analysisComplete());
    const auto replies = InstanceServer::requestMany(
        {bench.window->instanceServer().serverName()},
        {{"cmd", "is_analysis_complete"}});
    QVERIFY(replies[0]);
    QVERIFY(replies[0]->value("analysis_complete").toBool());
  }

  void recentLinksFindRenamedInputsByHash() {
    QTemporaryDir directory;
    const QString renamed = writeFixture(directory, QStringLiteral("new.bin"));
    const auto original = QSettings().value(settings::RecentFiles);
    const auto restore = qScopeGuard([&] {
      if (original.isValid())
        QSettings().setValue(settings::RecentFiles, original);
      else
        QSettings().remove(settings::RecentFiles);
    });
    QSettings().setValue(settings::RecentFiles, QStringList{renamed});
    const QString hash =
        QString::fromLatin1(QCryptographicHash::hash(QByteArray("fixture"),
                                                     QCryptographicHash::Sha256)
                                .toHex());
    const auto parsed = parseDeepLink(
        QStringLiteral("neverd:///old.bin/addresses?rva=0&sha256=") +
        hash.left(16));
    QVERIFY(parsed.link);
    QCOMPARE(recentFileFor(*parsed.link), std::optional<QString>(renamed));
    DeepLink wrong = *parsed.link;
    wrong.input = QStringLiteral("new.bin");
    wrong.sha256 = QString(16, QLatin1Char('0'));
    QVERIFY(!recentFileFor(wrong));
    wrong.sha256.clear();
    QCOMPARE(recentFileFor(wrong), std::optional<QString>(renamed));
    wrong.input = QStringLiteral("old.bin");
    QVERIFY(!recentFileFor(wrong));
  }

  void recentLinksFindTheProgramStoredInADatabase() {
    QTemporaryDir directory;
    const QString binary =
        writeFixture(directory, QStringLiteral("sample.exe"));
    const QString database = directory.filePath(QStringLiteral("renamed.nddb"));
    QCOMPARE(
        ProjectDatabase::save(database, binary,
                              {{QStringLiteral("marker"), QByteArray("kept")}}),
        QString());
    const auto identity = ProjectDatabase::read(
        database, nullptr, ProjectDatabase::ReadScope::InputIdentity);
    QVERIFY(identity);
    QCOMPARE(identity->inputName, QStringLiteral("sample.exe"));
    QVERIFY(identity->state.isEmpty());
    const auto full = ProjectDatabase::read(database);
    QVERIFY(full);
    QCOMPARE(full->state.value(QStringLiteral("marker")), QByteArray("kept"));
    const auto original = QSettings().value(settings::RecentFiles);
    const auto restore = qScopeGuard([&] {
      if (original.isValid())
        QSettings().setValue(settings::RecentFiles, original);
      else
        QSettings().remove(settings::RecentFiles);
    });
    QSettings().setValue(settings::RecentFiles, QStringList{database});
    DeepLink link;
    link.input = QStringLiteral("sample.exe");
    link.rva = 0;
    link.sha256 = identity->inputSha256.left(16);
    QCOMPARE(recentFileFor(link), std::optional<QString>(database));
    link.input = QStringLiteral("older-name.exe");
    QCOMPARE(recentFileFor(link), std::optional<QString>(database));
    link.sha256.clear();
    link.input = QStringLiteral("sample.exe.i64");
    QCOMPARE(recentFileFor(link), std::optional<QString>(database));
    link.sha256 = QString(16, QLatin1Char('0'));
    QVERIFY(!recentFileFor(link));
  }

  void resourceLinksRequireTheNamedItemAndPreserveTheCursor() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("pseudocode-import.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *disassembly = bench.window->disassembly();
    disassembly->navigate(Base + 0x44);
    QTRY_COMPARE(disassembly->currentItem(),
                 std::optional<Address>(Base + 0x44));
    QString result;
    const auto open = [&](const QString &resource, Address address) {
      result = QStringLiteral("pending");
      const auto parsed =
          parseDeepLink(QStringLiteral("ida:///%1?ea=%2&view=disasm")
                            .arg(resource, hexAddress(address)));
      QVERIFY(parsed.link);
      bench.window->openLink(*parsed.link,
                             [&](const QString &error) { result = error; });
    };
    for (const QString &resource :
         {QStringLiteral("strings"), QStringLiteral("imports"),
          QStringLiteral("exports")}) {
      open(resource, Base + 0x44);
      QTRY_VERIFY_WITH_TIMEOUT(result != QLatin1String("pending"),
                               OpenTimeoutMs);
      QVERIFY2(!result.isEmpty(), qPrintable(resource));
      QCOMPARE(disassembly->currentItem(), std::optional<Address>(Base + 0x44));
    }
    open(QStringLiteral("strings"), Base + 0x3100);
    QTRY_COMPARE_WITH_TIMEOUT(result, QString(), OpenTimeoutMs);
    QTRY_COMPARE(disassembly->currentItem(),
                 std::optional<Address>(Base + 0x3100));
    open(QStringLiteral("imports"), Base + 0x160);
    QTRY_COMPARE_WITH_TIMEOUT(result, QString(), OpenTimeoutMs);
    QTRY_COMPARE(disassembly->currentItem(),
                 std::optional<Address>(Base + 0x160));
    open(QStringLiteral("exports"), Base);
    QTRY_COMPARE_WITH_TIMEOUT(result, QString(), OpenTimeoutMs);
    QTRY_COMPARE(disassembly->currentItem(), std::optional<Address>(Base));
    open(QStringLiteral("segments"), Base + 0x44);
    QTRY_COMPARE_WITH_TIMEOUT(result, QString(), OpenTimeoutMs);
    QTRY_COMPARE(disassembly->currentItem(),
                 std::optional<Address>(Base + 0x44));
    const auto segment = parseDeepLink(QStringLiteral("ida:///segments?ea=") +
                                       hexAddress(Base + 0x44));
    QVERIFY(segment.link);
    result = QStringLiteral("pending");
    bench.window->openLink(*segment.link,
                           [&](const QString &error) { result = error; });
    QTRY_COMPARE_WITH_TIMEOUT(result, QString(), OpenTimeoutMs);
    ChooserView *segments = nullptr;
    for (auto *chooser : bench.window->findChildren<ChooserView *>())
      if (chooser->model().kind() == ChooserKind::Segments)
        segments = chooser;
    QVERIFY(segments);
    QTRY_COMPARE_WITH_TIMEOUT(segments->currentAddress(),
                              std::optional<Address>(Base), OpenTimeoutMs);
  }

  void disassemblyLinksLeaveTheGraphAtTheirOwnTarget_data() {
    QTest::addColumn<QString>("resource");
    QTest::addColumn<quint64>("expectedRva");
    QTest::newRow("address") << QStringLiteral("addresses") << quint64(0x44);
    QTest::newRow("function") << QStringLiteral("functions") << quint64(0x40);
  }

  void disassemblyLinksLeaveTheGraphAtTheirOwnTarget() {
    QFETCH(QString, resource);
    QFETCH(quint64, expectedRva);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("fixture.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    const Address origin = Base + 0x50;
    assembly->navigate(origin);
    QTRY_COMPARE(assembly->currentItem(), std::optional<Address>(origin));
    assembly->setGraphMode(true);
    QTRY_VERIFY_WITH_TIMEOUT(
        assembly->graphMode() && assembly->graph()->loaded(), OpenTimeoutMs);
    QCOMPARE(assembly->currentFunction(), std::optional<Address>(Base + 0x50));
    QCOMPARE(assembly->currentAddress(), std::optional<Address>(origin));
    const auto link = parseDeepLink(
        QStringLiteral("ida:///%1?rva=0x44&view=disasm").arg(resource));
    QVERIFY(link.link);
    QString result = QStringLiteral("pending");
    bench.window->openLink(*link.link,
                           [&](const QString &error) { result = error; });
    QTRY_COMPARE_WITH_TIMEOUT(result, QString(), OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(!assembly->graphMode() &&
                                 !assembly->listing()->jumpPending(),
                             OpenTimeoutMs);
    QCOMPARE(assembly->currentItem(),
             std::optional<Address>(Base + expectedRva));
    assembly->goBack();
    QTRY_COMPARE(assembly->currentItem(), std::optional<Address>(origin));
  }

  void historyStopsFollowTheCursor() {
    // IDA's history keeps a stop per jump that follows the cursor: a move
    // since the jump, such as a click in the code it opened, adds no stop,
    // so Back returns to where each jump began and Forward to where the user
    // left.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("fixture.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *disassembly = bench.window->disassembly();
    const auto at = [&](Address address) {
      QTRY_VERIFY_WITH_TIMEOUT(!disassembly->listing()->jumpPending(),
                               OpenTimeoutMs);
      QTRY_COMPARE(disassembly->currentAddress(),
                   std::optional<Address>(address));
    };
    const Address start = Base + 0x50, called = Base + 0x140, read = called + 2,
                  reread = called + 4, next = Base + 0x180;
    disassembly->navigate(start);
    at(start);
    disassembly->navigate(called);
    at(called);
    disassembly->navigate(read, false);
    at(read);
    disassembly->navigate(next);
    at(next);
    disassembly->goBack();
    at(read);
    disassembly->goBack();
    at(start);
    disassembly->goForward();
    at(read);
    disassembly->goForward();
    at(next);
    disassembly->goBack();
    at(read);
    disassembly->navigate(reread, false);
    at(reread);
    disassembly->goBack();
    at(start);
    disassembly->goForward();
    at(reread);
  }

  void backAndForwardButtonsListTheirStops() {
    // As in IDA, the Back and Forward buttons list the stops they reach,
    // nearest first, each as the listing names its place and what is there,
    // and a pick goes that many steps at once, keeping the stops on both
    // sides. The Jump menu keeps its plain commands.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("fixture.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *disassembly = bench.window->disassembly();
    const auto at = [&](Address address) {
      QTRY_VERIFY_WITH_TIMEOUT(!disassembly->listing()->jumpPending(),
                               OpenTimeoutMs);
      QTRY_COMPARE(disassembly->currentAddress(),
                   std::optional<Address>(address));
    };
    const Address start = Base + 0x50, called = Base + 0x140,
                  next = Base + 0x180;
    disassembly->navigate(start);
    at(start);
    disassembly->navigate(called);
    at(called);
    disassembly->navigate(next);
    at(next);
    const auto list = [&](ActionId id) -> QMenu * {
      for (auto *toolbar : bench.window->findChildren<QToolBar *>())
        if (auto *button = qobject_cast<QToolButton *>(
                toolbar->widgetForAction(bench.action(id))))
          return button->popupMode() == QToolButton::MenuButtonPopup
                     ? button->menu()
                     : nullptr;
      return nullptr;
    };
    QMenu *back = list(ActionId::JumpBack);
    QMenu *forward = list(ActionId::JumpForward);
    QVERIFY(back && forward);
    QVERIFY(!bench.action(ActionId::JumpBack)->menu());
    QVERIFY(!bench.action(ActionId::JumpForward)->menu());
    emit back->aboutToShow();
    const auto backStops = disassembly->stops(false);
    QVERIFY(backStops.size() >= 2 && backStops[0] == called &&
            backStops[1] == start);
    QCOMPARE(back->actions().size(), qsizetype(backStops.size()));
    // A function's stop reads `name (address)` before the instruction there.
    const QString calledPlace =
        QStringLiteral("(%1)\t").arg(displayAddress(called));
    QTRY_VERIFY_WITH_TIMEOUT(
        back->actions().first()->text().contains(calledPlace), OpenTimeoutMs);
    const QString first = back->actions().first()->text();
    QVERIFY2(!first.section(QLatin1Char('\t'), 1).isEmpty(), qPrintable(first));
    back->actions()[1]->trigger();
    at(start);
    emit forward->aboutToShow();
    QVERIFY(disassembly->stops(true) == (std::vector<Address>{called, next}));
    QCOMPARE(forward->actions().size(), 2);
    forward->actions()[1]->trigger();
    at(next);
    QCOMPARE(disassembly->stops(false).front(), called);
  }

  void historyListsNameTheCodeLineBackReturnsTo() {
    // As Hex-Rays' history does, a stop the code in focus left reads as the
    // line Back returns the code to, numbered as its margin numbers it; with
    // the code shown another way, or the disassembly in focus, it reads as
    // the listing names its place.
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("pseudocode-navigation.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *disassembly = bench.window->disassembly();
    const Address caller = Base + 0x140, callee = Base + 0x160;
    disassembly->navigate(caller);
    QTRY_COMPARE(disassembly->currentFunction(),
                 std::optional<Address>(caller));
    bench.action(ActionId::ViewPseudocode)->trigger();
    auto *view = bench.codeView(QStringLiteral("source"));
    QVERIFY(view);
    view->setRepresentation(QStringLiteral("source"));
    auto *code = view->text();
    QTRY_VERIFY_WITH_TIMEOUT(settled(code) && code->lineCount() > 1,
                             OpenTimeoutMs);
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    // The call is the C's second line, which maps to the caller's entry.
    const QFontMetricsF metrics(Theme::instance().codeFont());
    const QPoint point(
        qRound(6 + 17 * metrics.horizontalAdvance(QLatin1Char('M'))),
        qRound(1.5 * std::ceil(metrics.lineSpacing())));
    QTest::mouseClick(code->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    QCOMPARE(code->currentToken(), QStringLiteral("function_22"));
    QTest::mouseDClick(code->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    QTRY_COMPARE_WITH_TIMEOUT(code->function(), std::optional<Address>(callee),
                              OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(settled(code), OpenTimeoutMs);
    QTRY_VERIFY(code->hasFocus());
    QCOMPARE(disassembly->stops(false).front(), caller);
    QMenu *back = nullptr;
    for (auto *toolbar : bench.window->findChildren<QToolBar *>())
      if (auto *button = qobject_cast<QToolButton *>(
              toolbar->widgetForAction(bench.action(ActionId::JumpBack))))
        back = button->menu();
    QVERIFY(back);
    // The first entry's place, once the listing names it.
    QString place;
    const auto first = [&] {
      emit back->aboutToShow();
      const QString provisional = back->actions().first()->text();
      QTRY_VERIFY_WITH_TIMEOUT(back->actions().first()->text() != provisional,
                               OpenTimeoutMs);
      place = back->actions().first()->text().section(QLatin1Char('\t'), 0, 0);
    };
    const QString address = QStringLiteral(" (%1)").arg(displayAddress(caller));
    first();
    QCOMPARE(place, QStringLiteral("function_20:2") + address);
    // Shown as LLVM C, the code would not return to that line.
    view->setRepresentation(QStringLiteral("llvmc"));
    QTRY_VERIFY_WITH_TIMEOUT(settled(code) && code->lineCount() > 1,
                             OpenTimeoutMs);
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    first();
    QCOMPARE(place, QStringLiteral("function_20") + address);
    // Shown as C again, it would; with the disassembly in focus, the code
    // does not go back along.
    view->setRepresentation(QStringLiteral("source"));
    QTRY_VERIFY_WITH_TIMEOUT(settled(code) && code->lineCount() > 1,
                             OpenTimeoutMs);
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    first();
    QCOMPARE(place, QStringLiteral("function_20:2") + address);
    disassembly->listing()->setFocus();
    QTRY_VERIFY(disassembly->listing()->hasFocus());
    first();
    QCOMPARE(place, QStringLiteral("function_20") + address);
  }

  void laterLinksSupersedeAQueuedGraphView() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("fixture.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    assembly->navigate(Base + 0x50);
    QTRY_COMPARE(assembly->currentItem(), std::optional<Address>(Base + 0x50));
    // A loaded session may still be waiting for its address space. Complete
    // one link before testing the graph switch queued by an accepted link.
    const auto ready =
        parseDeepLink(QStringLiteral("ida:///addresses?rva=0x50&view=disasm"));
    QVERIFY(ready.link);
    QString readyResult = QStringLiteral("pending");
    bench.window->openLink(*ready.link,
                           [&](const QString &error) { readyResult = error; });
    QTRY_COMPARE_WITH_TIMEOUT(readyResult, QString(), OpenTimeoutMs);
    QStringList results;
    for (const auto &text :
         {QStringLiteral("ida:///addresses?rva=0x50&view=graph"),
          QStringLiteral("ida:///addresses?rva=0x44&view=disasm")}) {
      const auto link = parseDeepLink(text);
      QVERIFY(link.link);
      bench.window->openLink(*link.link,
                             [&](const QString &error) { results << error; });
    }
    bool queued = false;
    QTimer::singleShot(0, this, [&] { queued = true; });
    QTRY_VERIFY_WITH_TIMEOUT(queued && results.size() == 2 &&
                                 !assembly->listing()->jumpPending(),
                             OpenTimeoutMs);
    QCOMPARE(results, (QStringList{QString(), QString()}));
    QVERIFY(!assembly->graphMode());
    QCOMPARE(assembly->currentItem(), std::optional<Address>(Base + 0x44));
  }

  void queryNotificationsDoNotToggleUnavailableActions() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("fixture.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.session.indexReady() && !bench.session.busy(), OpenTimeoutMs);
    auto *undo = bench.window->findChild<QAction *>("EditUndo");
    QVERIFY(undo);
    QVERIFY(!undo->isEnabled());
    QSignalSpy changes(undo, &QAction::enabledChanged);
    emit bench.session.stateChanged();
    emit bench.session.stateChanged();
    QCoreApplication::processEvents();
    QCOMPARE(changes.count(), 0);
    QVERIFY(!undo->isEnabled());
  }

  void queryNotificationsLeaveExternalCommandsAlone() {
    Workbench bench;
    // An external command owns its availability. Open has no rule of its
    // own, so the refresh that enables Exit must leave it as it was set.
    auto *open = bench.action(ActionId::FileOpen);
    auto *exit = bench.action(ActionId::FileExit);
    open->setProperty("externalCommand", true);
    open->setEnabled(false);
    exit->setEnabled(false);
    QSignalSpy changes(open, &QAction::enabledChanged);
    emit bench.session.stateChanged();
    QTRY_VERIFY(exit->isEnabled());
    QCOMPARE(changes.count(), 0);
    QVERIFY(!open->isEnabled());
  }

  void initialNavigationOverviewDoesNotWaitForRefreshDebounce() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(writeFixture(directory, QStringLiteral("fixture.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.indexReady() && !session.busy(),
                             OpenTimeoutMs);
    AddressSpace space;
    NavigationBand band(session, space);
    QSignalSpy changed(&band, &NavigationBand::spaceChanged);
    QVERIFY(space.empty());
    QVERIFY(!session.queries().hasPending());

    // Opening must admit the address-map request in the same event turn:
    // the first listing cannot navigate until that map arrives.
    emit session.opened();
    QVERIFY(session.queries().hasPending());
    QTRY_VERIFY_WITH_TIMEOUT(!space.empty(), OpenTimeoutMs);
    QCOMPARE(changed.size(), 1);
  }

  void listingSupersedesQueuedJumpsAndShowsTheDestination() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    LoadOptions options;
    options.analysis = false;
    session.open(writeFixture(directory, QStringLiteral("fixture.bin")),
                 options);
    QTRY_VERIFY_WITH_TIMEOUT(
        session.loaded() && !session.queries().hasPending(), OpenTimeoutMs);
    AddressSpace space;
    ListingView listing(session, space);
    listing.resize(640, 480);
    listing.show();
    auto *loading = listing.findChild<QLabel *>("listingLoading");
    QVERIFY(loading);
    // No event-loop turn between destinations: earlier queued views should
    // be removed, not consume one dispatcher job per intermediate address.
    for (int i = 0; i < 80; ++i)
      listing.jumpTo(Base + 0x40 + i * 16);
    QVERIFY(listing.jumpPending());
    QVERIFY(loading->isVisible());
    QVERIFY(loading->text().contains(hexAddress(Base + 0x40 + 79 * 16)));
    QCOMPARE(session.queries().pendingReadCount(), qsizetype(1));
    QTRY_VERIFY_WITH_TIMEOUT(listing.searchReady(), OpenTimeoutMs);
    QCOMPARE(listing.currentItem(),
             std::optional<Address>(Base + 0x40 + 79 * 16));
    QVERIFY(!loading->isVisible());
    listing.clear();
    QVERIFY(!loading->isVisible());
  }

  void chooserShowsWaitingResultsCancellationAndErrors() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    LoadOptions options;
    options.analysis = false;
    session.open(writeFixture(directory, "chooser-refresh.bin"), options);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    AddressSpace space;
    ChooserView view(session, space, ChooserKind::Functions);
    view.resize(560, 360);
    view.show();
    auto *status = view.findChild<QLabel *>("chooserStatus");
    auto *progress = view.findChild<QWidget *>("chooserProgress");
    auto *cancel = view.findChild<QPushButton *>("chooserCancel");
    QVERIFY(status && progress && cancel);
    view.model().reload();
    QVERIFY(progress->isVisible());
    QVERIFY(status->text().contains("Loading"));
    QTRY_COMPARE(view.model().total(), 600);
    QTRY_VERIFY(!view.model().loading());
    QVERIFY(!progress->isVisible());
    view.setFilterText("function_599");
    QVERIFY(status->text().contains("Waiting"));
    QVERIFY(cancel->isVisible());
    QTRY_COMPARE(view.model().total(), 1);
    QTRY_VERIFY(!view.model().loading());
    QCOMPARE(status->text(), QString("1 item"));
    view.setFilterText("no-such-name");
    QTRY_COMPARE(status->text(), QString("No results"));
    view.setFilterText("function_");
    cancel->click();
    QCOMPARE(status->text(), QString("Search cancelled"));
    QVERIFY(!progress->isVisible());
    view.setFilterText(QString(5000, 'x'));
    QTRY_VERIFY(!cancel->isVisible());
    QVERIFY(status->text() != QString("No results"));
    QVERIFY(!status->toolTip().isEmpty());
    view.setFilterText("function_599");
    QTRY_COMPARE(view.model().total(), 1);
    QTRY_VERIFY(!view.model().loading());
    QCOMPARE(status->text(), QString("1 item"));
  }

  void chooserSelectionTextDoesNotFetchUnloadedRows() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    LoadOptions options;
    options.analysis = false;
    session.open(writeFixture(directory, "chooser-refresh.bin"), options);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    AddressSpace space;
    ChooserView view(session, space, ChooserKind::Functions);
    auto &model = view.model();
    model.reload();
    QTRY_COMPARE(model.total(), 600);
    QTRY_VERIFY(!model.loading());
    QTRY_VERIFY(!session.queries().hasPending());
    auto *selection = view.table()->selectionModel();
    selection->setCurrentIndex(model.index(5, 0),
                               QItemSelectionModel::ClearAndSelect |
                                   QItemSelectionModel::Rows);
    QStringList cells;
    for (int column = 0; column < model.columnCount(); ++column)
      cells.append(model.index(5, column).data().toString());
    QCOMPARE(view.selectedText(), cells.join(QLatin1Char('\t')));

    // Scrolling can evict the selected row's page. A plugin context refresh
    // observes that selection while a new viewport page is being subscribed.
    // Reading its text must not submit another page request synchronously.
    selection->setCurrentIndex(model.index(599, 0),
                               QItemSelectionModel::ClearAndSelect |
                                   QItemSelectionModel::Rows);
    QVERIFY(model.rowObject(599).isEmpty());
    QCOMPARE(session.queries().pendingReadCount(), qsizetype(0));
    QVERIFY(view.selectedText().startsWith(QStringLiteral("…")));
    QCOMPARE(session.queries().pendingReadCount(), qsizetype(0));

    int depth = 0, peakDepth = 0;
    auto observe = connect(&session, &Session::stateChanged, &view, [&] {
      ++depth;
      peakDepth = std::max(peakDepth, depth);
      // Bound the test's observer so a regression reports the recursion
      // instead of hanging the entire test process.
      if (depth == 1)
        view.selectedText();
      --depth;
    });
    model.index(599, 0).data();
    QCOMPARE(session.queries().pendingReadCount(), qsizetype(1));
    QTRY_VERIFY_WITH_TIMEOUT(!model.rowObject(599).isEmpty(), OpenTimeoutMs);
    QTRY_VERIFY(!model.loading());
    QCOMPARE(peakDepth, 1);
    QVERIFY(view.selectedText().startsWith(QStringLiteral("function_599")));
    disconnect(observe);
  }

  void functionScrollingWithMissingSelectionKeepsTheEventLoopRunning() {
    QTemporaryDir directory;
    Workbench bench;
    LoadOptions options;
    options.analysis = false;
    bench.session.open(writeFixture(directory, "chooser-refresh.bin"), options);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *view = bench.functions();
    auto &model = view->model();
    auto *table = view->table();
    QTRY_COMPARE(model.total(), 600);
    QTRY_VERIFY(!model.loading() && !bench.session.queries().hasPending());
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    table->setFocus();
    QTRY_VERIFY(table->hasFocus());
    QVERIFY(model.rowObject(599).isEmpty());
    // The production plugin selection provider now observes an uncached row.
    table->setCurrentIndex(model.index(599, 0));
    int turns = 0;
    for (int round = 0; round < 12; ++round) {
      const int row = round % 2 == 0 ? 599 : 0;
      QTimer::singleShot(0, &bench.session, [&] { ++turns; });
      auto *bar = table->verticalScrollBar();
      bar->setValue(row ? bar->maximum() : bar->minimum());
      table->viewport()->repaint();
      QTRY_COMPARE(turns, round + 1);
      QTRY_VERIFY_WITH_TIMEOUT(!model.rowObject(row).isEmpty(), OpenTimeoutMs);
      QTRY_VERIFY(!model.loading());
      QCOMPARE(table->currentIndex().row(), 599);
    }
    QVERIFY(view->selectedText().startsWith(QStringLiteral("function_599")));
  }

  void chooserCancelledPagingCanResume_data() {
    QTest::addColumn<QString>("action");
    QTest::newRow("retry-button") << QStringLiteral("retry");
    QTest::newRow("scrollbar") << QStringLiteral("scroll");
    QTest::newRow("keyboard") << QStringLiteral("key");
    QTest::newRow("global-cancel") << QStringLiteral("global");
  }

  void chooserCancelledPagingCanResume() {
    QFETCH(QString, action);
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    LoadOptions options;
    options.analysis = false;
    session.open(writeFixture(directory, "chooser-refresh.bin"), options);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    AddressSpace space;
    ChooserView view(session, space, ChooserKind::Functions);
    view.resize(560, 360);
    view.show();
    auto &model = view.model();
    auto *table = view.table();
    auto *cancel = view.findChild<QPushButton *>("chooserCancel");
    auto *status = view.findChild<QLabel *>("chooserStatus");
    QVERIFY(cancel && status);
    model.reload();
    QTRY_COMPARE(model.total(), 600);
    QTRY_VERIFY(!model.loading());
    QPersistentModelIndex selected(model.index(5, 0));
    const auto address = model.addressAt(selected.row());
    QVERIFY(address);
    table->setCurrentIndex(selected);

    // Cancel a missing page before its queued read is dispatched. Repaints
    // must leave it paused, while subsequent navigation can fetch it again.
    QCOMPARE(model.data(model.index(599, 0), Qt::DisplayRole).toString(),
             QStringLiteral("…"));
    QVERIFY(model.loading());
    if (action == "global")
      session.cancelReads();
    else
      cancel->click();
    QVERIFY(!model.loading());
    QCoreApplication::processEvents();
    // Layout/selection code may move the bar without a new user gesture.
    // That must not undo cancellation or submit a hidden page read.
    table->verticalScrollBar()->triggerAction(QAbstractSlider::SliderToMaximum);
    model.data(model.index(599, 0), Qt::DisplayRole);
    QVERIFY(!model.loading());
    QVERIFY(model.rowObject(599).isEmpty());
    QVERIFY(selected.isValid());
    QCOMPARE(model.addressAt(selected.row()), address);
    // Background catalog notifications must not restart a cancelled search.
    emit session.functionsChanged();
    QVERIFY(!model.loading());

    if (action == "scroll")
      QTest::keyClick(table->verticalScrollBar(), Qt::Key_End);
    else if (action == "key") {
      table->setFocus();
      QTest::keyClick(table, Qt::Key_End);
    } else {
      QVERIFY(cancel->isVisible());
      QCOMPARE(cancel->text(), QString("Retry"));
      cancel->click();
      table->scrollTo(model.index(599, 0));
    }
    QTRY_VERIFY_WITH_TIMEOUT(!model.rowObject(599).isEmpty(), OpenTimeoutMs);
    QTRY_VERIFY(!model.loading());
    QVERIFY(selected.isValid());
    QCOMPARE(model.addressAt(selected.row()), address);
    QVERIFY(!status->text().contains("cancelled"));
    QVERIFY(!cancel->isVisible());
  }

  void chooserRetryAppliesTheCancelledDebouncedFilter() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    LoadOptions options;
    options.analysis = false;
    session.open(writeFixture(directory, "chooser-refresh.bin"), options);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    AddressSpace space;
    ChooserView view(session, space, ChooserKind::Functions);
    view.show();
    view.model().reload();
    QTRY_COMPARE(view.model().total(), 600);
    QTRY_VERIFY(!view.model().loading());
    auto *cancel = view.findChild<QPushButton *>("chooserCancel");
    QVERIFY(cancel);
    view.setFilterText("function_599");
    cancel->click();
    QCoreApplication::processEvents();
    QVERIFY(!view.model().loading());
    QCOMPARE(view.model().total(), 600);
    QVERIFY(cancel->isVisible());
    QCOMPARE(cancel->text(), QString("Retry"));
    cancel->click();
    QTRY_COMPARE(view.model().total(), 1);
    QTRY_VERIFY(!view.model().loading());
    QCOMPARE(view.model().addressAt(0),
             std::optional<Address>(Base + 599 * 16));
  }

  void listingKeepsRowsWhenTheirGenerationIsPublished() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(writeFixture(directory, QStringLiteral("fixture.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.indexReady() && !session.busy(),
                             OpenTimeoutMs);
    AddressSpace space;
    ListingView listing(session, space);
    listing.jumpTo(Base + 0x40);
    QTRY_VERIFY_WITH_TIMEOUT(listing.searchReady(), OpenTimeoutMs);
    const QString text = listing.searchText();
    // Delivery can install this generation before Session publishes it.
    // Publishing that same generation must not invalidate the current rows.
    emit session.generationChanged();
    QVERIFY(listing.searchReady());
    QCOMPARE(listing.searchText(), text);
  }

  void listingFirstContentPaintWaitsForCurrentRows_data() {
    QTest::addColumn<bool>("jump");
    QTest::newRow("refresh") << false;
    QTest::newRow("pending-jump") << true;
  }

  void listingFirstContentPaintWaitsForCurrentRows() {
    QFETCH(bool, jump);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("fixture.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.session.indexReady() && !bench.session.busy(), OpenTimeoutMs);
    AddressSpace space;
    ListingView listing(bench.session, space);
    listing.resize(640, 480);
    listing.jumpTo(Base + 0x40);
    QTRY_VERIFY_WITH_TIMEOUT(listing.searchReady(), OpenTimeoutMs);
    QSignalSpy painted(&listing, &ListingView::contentPainted);
    // Render the real viewport synchronously while a replacement is pending.
    // Its retained rows are visible, but cannot qualify a useful first frame.
    if (jump)
      listing.jumpTo(Base + 0x50);
    else
      listing.refresh();
    QVERIFY(!listing.searchReady());
    QVERIFY(!listing.searchText().isEmpty());
    const auto paint = [&] {
      QImage image(listing.viewport()->size(), QImage::Format_ARGB32);
      listing.viewport()->render(&image);
    };
    paint();
    QCOMPARE(painted.size(), 0);
    QTRY_VERIFY_WITH_TIMEOUT(listing.searchReady(), OpenTimeoutMs);
    paint();
    QCOMPARE(painted.size(), 1);
    paint();
    QCOMPARE(painted.size(), 1);
    listing.clear();
    paint();
    QCOMPARE(painted.size(), 1);
    listing.jumpTo(Base + 0x40);
    QTRY_VERIFY_WITH_TIMEOUT(listing.searchReady(), OpenTimeoutMs);
    paint();
    QCOMPARE(painted.size(), 2);
  }

  void listingRefreshKeepsItsContextAndArrows() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("fixture.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *listing = bench.window->disassembly()->listing();
    const Address address = Base + 0x1400;
    bench.window->disassembly()->navigate(address);
    QTRY_COMPARE(listing->currentItem(), std::optional<Address>(address));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.indexReady() &&
                                 !bench.session.busy() &&
                                 ListingViewTestAccess::settled(*listing),
                             OpenTimeoutMs);
    const auto first = ListingViewTestAccess::first(*listing);
    const auto last = ListingViewTestAccess::last(*listing);
    const auto top = listing->topItem();
    const auto arrows = ListingViewTestAccess::arrows(*listing);
    QCOMPARE(ListingViewTestAccess::edges(*listing),
             ListingViewTestAccess::expectedEdges(*listing));
    QVERIFY(ListingViewTestAccess::rows(*listing) >
            ::neverd::limits::gui::kListingViewPageLines * 2);
    bool keptContext = true, keptArrows = true;
    int paints = 0;
    ListingPaintObserver observer;
    observer.Observe = [&] {
      ++paints;
      keptContext &= ListingViewTestAccess::rows(*listing) > 0 &&
                     ListingViewTestAccess::first(*listing) <= first &&
                     ListingViewTestAccess::last(*listing) >= last;
      keptArrows &= ListingViewTestAccess::arrows(*listing) == arrows;
      keptArrows &= ListingViewTestAccess::edges(*listing) ==
                    ListingViewTestAccess::expectedEdges(*listing);
    };
    listing->viewport()->installEventFilter(&observer);
    for (int pass = 0; pass < 3; ++pass) {
      const int previous = paints;
      listing->refresh();
      QTRY_VERIFY_WITH_TIMEOUT(ListingViewTestAccess::settled(*listing),
                               OpenTimeoutMs);
      // Lines that come again as they were are not painted again: what the
      // window keeps is looked at as a paint of all of it finds the view.
      listing->viewport()->update();
      QTRY_VERIFY_WITH_TIMEOUT(paints > previous, OpenTimeoutMs);
      QCOMPARE(listing->currentItem(), std::optional<Address>(address));
      QCOMPARE(listing->topItem(), top);
      QVERIFY(keptContext);
      QVERIFY(keptArrows);
    }
    listing->viewport()->removeEventFilter(&observer);
    // A real revision still replaces the rows, and navigation supersedes a
    // refresh instead of letting its late completion move the cursor back.
    bench.session.setComment(address,
                             QStringLiteral("updated without a flash"));
    QTRY_VERIFY_WITH_TIMEOUT(listing->currentLineText().contains(
                                 QStringLiteral("updated without a flash")),
                             OpenTimeoutMs);
    listing->refresh();
    bench.window->disassembly()->navigate(Base + 0x1500);
    QTRY_COMPARE_WITH_TIMEOUT(listing->currentItem(),
                              std::optional<Address>(Base + 0x1500),
                              OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(ListingViewTestAccess::settled(*listing),
                             OpenTimeoutMs);
    QCOMPARE(listing->currentItem(), std::optional<Address>(Base + 0x1500));
    QCOMPARE(ListingViewTestAccess::edges(*listing),
             ListingViewTestAccess::expectedEdges(*listing));
  }

  void aChangeToTheListingPaintsTheRowsItReachesAndNoOther() {
    // The listing paints again the rows whose painting a change reaches, and
    // the arrows' gutter where an arrow changed, and leaves the rest as the
    // window keeps it.  After each kind of change, what the window keeps of
    // the view is what painting all of the view gives; and the changes that
    // reach few rows paint few.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    // Narrow enough for the lines to scroll sideways.
    bench.window->resize(1000, 900);
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("fixture.bin")));
    auto *assembly = bench.window->disassembly();
    auto *listing = assembly->listing();
    // Nothing of the workbench is on its way: a list that lands in another
    // dock may have the docks lay themselves out again.
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.session.loaded() && bench.session.indexReady() &&
            !bench.session.busy() && ListingViewTestAccess::settled(*listing) &&
            !bench.session.queries().hasPending(),
        OpenTimeoutMs);
    using Access = ListingViewTestAccess;
    auto *viewport = listing->viewport();
    const int rowHeight = Access::lineHeight(*listing);
    QVERIFY(rowHeight > 0);
    // The steps look at the page's first twenty-six lines.  How many lines a
    // view shows is the font's to say and the screen's scale's, so the window
    // grows until it shows them, with two to spare for a scroll bar that
    // comes with the page.
    const int Looked = 26;
    for (int turn = 0;
         turn < 4 && viewport->height() < (Looked + 2) * rowHeight; ++turn) {
      bench.window->resize(bench.window->width(), bench.window->height() +
                                                      (Looked + 2) * rowHeight -
                                                      viewport->height());
      RowsOfAView::settle();
    }
    QTRY_VERIFY(Access::settled(*listing));
    const int Instructions = 200;
    // Lines of the listing's kinds: a jump down to a line in view, one up to
    // a line in view, and one to a line that is not loaded; names with the
    // places they lead to; text beyond ASCII.
    const auto line = [](Address address, int sub, const char *kind,
                         const QString &text, const QJsonArray &spans = {},
                         const char *flow = "",
                         std::optional<Address> target = {}) {
      QJsonObject value{
          {"item", hexAddress(address)},
          {"sub", sub},
          {"kind", QLatin1String(kind)},
          {"flow", QLatin1String(flow)},
          {"prefix",
           QStringLiteral(".text:%1").arg(address, 16, 16, QLatin1Char('0'))},
          {"cls", 1},
          {"function", QStringLiteral("start")},
          {"function_address", hexAddress(0x1000)},
          {"item_size", "0x4"},
          {"text", text},
          {"spans", spans}};
      if (target)
        value["target"] = hexAddress(*target);
      return value;
    };
    // What the page's rows say.  One page differs from the one before it in
    // one of these.
    struct Said {
      QString callee = QStringLiteral("callee");
      QString function = QStringLiteral("start");
      int calleeRole = 3;
      QString calleePlace = QStringLiteral("0x2000");
      int callClass = 1;
      QString callPrefix;
      const char *jumpFlow = "jump";
    };
    const auto page = [&](const Said &said) {
      QJsonArray rows;
      rows.append(line(0x1000, 0, "header", QStringLiteral("start proc near")));
      for (int at = 0; at < Instructions; ++at) {
        const Address address = 0x1004 + 4 * Address(at);
        QJsonObject row;
        if (at == 3) {
          row = line(
              address, 0, "insn", QStringLiteral("jmp     loc_1028"),
              QJsonArray{QJsonArray{0, 3, 2}, QJsonArray{8, 8, 3, "0x1028"}},
              said.jumpFlow, 0x1028);
        } else if (at == 10) {
          row =
              line(address, 0, "insn", QStringLiteral("call    ") + said.callee,
                   QJsonArray{QJsonArray{0, 4, 2},
                              QJsonArray{8, int(said.callee.toUtf8().size()),
                                         said.calleeRole, said.calleePlace}},
                   "call", 0x2000);
          row["cls"] = said.callClass;
          if (!said.callPrefix.isEmpty())
            row["prefix"] = said.callPrefix;
        } else if (at == 14) {
          row = line(
              address, 0, "insn", QStringLiteral("jnz     loc_1010"),
              QJsonArray{QJsonArray{0, 3, 2}, QJsonArray{8, 8, 3, "0x1010"}},
              "cjump", 0x1010);
        } else if (at == 20) {
          row = line(
              address, 0, "insn", QStringLiteral("jmp     loc_9000"),
              QJsonArray{QJsonArray{0, 3, 2}, QJsonArray{8, 8, 3, "0x9000"}},
              "jump", 0x9000);
        } else if (at == 24) {
          row = line(address, 0, "insn",
                     QStringLiteral("mov     eax, ebx ; 注释 eax"),
                     QJsonArray{QJsonArray{0, 3, 2}, QJsonArray{8, 3, 4},
                                QJsonArray{13, 3, 4}});
        } else {
          row = line(address, 0, "insn",
                     QStringLiteral("mov     eax, %1").arg(at),
                     QJsonArray{QJsonArray{0, 3, 2}, QJsonArray{8, 3, 4}});
        }
        row["function"] = said.function;
        rows.append(row);
      }
      return rows;
    };
    Said said;
    Access::acceptRows(*listing, page(said), Access::Page::Replace);
    listing->setFocus();
    QTRY_VERIFY(listing->hasFocus());
    const int inView = viewport->height() / rowHeight;
    QVERIFY2(inView >= Looked,
             qPrintable(QStringLiteral("%1 lines of %2 in a view of %3, in a "
                                       "window of %4")
                            .arg(inView)
                            .arg(rowHeight)
                            .arg(viewport->height())
                            .arg(bench.window->height())));
    RowsOfAView rows(viewport, rowHeight,
                     [&] { return Access::pixelsAsked(*listing); });
    if (!rows.pictures())
      QSKIP("The window keeps no picture that can be looked at");
    const int Every = RowsOfAView::Every, Some = RowsOfAView::Some;
    const auto keys = [&](Qt::Key key, int count,
                          Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
      for (int at = 0; at < count; ++at)
        QTest::keyClick(listing, key, modifiers);
    };
    // The cursor's line and the one it leaves.  The word under the cursor is
    // marked wherever it stands (`mov`, in most rows), so the cursor goes
    // down a column that holds no word.
    rows.change(QStringLiteral("to an instruction, between its words"), Some,
                [&] {
                  keys(Qt::Key_Home, 1);
                  keys(Qt::Key_Right, 5);
                  keys(Qt::Key_Down, 1);
                });
    QVERIFY(Access::highlight(*listing).isEmpty());
    rows.change(QStringLiteral("a line down"), 2,
                [&] { keys(Qt::Key_Down, 1); });
    rows.change(QStringLiteral("a column on"), 1,
                [&] { keys(Qt::Key_Right, 1); });
    rows.change(QStringLiteral("a column back"), 1,
                [&] { keys(Qt::Key_Left, 1); });
    // A line an arrow leaves: the arrow is drawn as the current one, which
    // the gutter says, and the two rows of the cursor.
    while (Access::cursorRow(*listing) < 3)
      keys(Qt::Key_Down, 1);
    RowsOfAView::settle();
    // What all of the gutter comes to, in rows, at the most.
    const int gutterRows = 8;
    rows.change(QStringLiteral("onto a line with an arrow"), 2 + gutterRows,
                [&] { keys(Qt::Key_Down, 1); });
    rows.change(QStringLiteral("off the line with an arrow"), 2 + gutterRows,
                [&] { keys(Qt::Key_Down, 1); });
    rows.change(QStringLiteral("a selection in a line"), 1,
                [&] { keys(Qt::Key_Right, 1, Qt::ShiftModifier); });
    rows.change(QStringLiteral("a selection over lines"), 3,
                [&] { keys(Qt::Key_Down, 2, Qt::ShiftModifier); });
    rows.change(QStringLiteral("no selection"), 4,
                [&] { keys(Qt::Key_Left, 1); });
    // A locked word keeps its color in the rows that spell it.
    auto &locks = bench.session.highlightLocks();
    rows.change(QStringLiteral("a locked word"), 2,
                [&] { locks.toggle(QStringLiteral("loc_1028")); });
    rows.change(QStringLiteral("no locked word"), 2,
                [&] { locks.toggle(QStringLiteral("loc_1028")); });
    // A search marks its matches in place of the other highlights, in the
    // address prefixes too.
    rows.change(QStringLiteral("a search"), Some, [&] {
      listing->setSearchHighlight({QStringLiteral("10"), Qt::CaseInsensitive});
    });
    rows.change(QStringLiteral("no search"), Some,
                [&] { listing->setSearchHighlight({}); });
    // The text cursor shows with the focus.
    rows.change(QStringLiteral("the focus leaves"), 1, [&] {
      listing->clearFocus();
      QTRY_VERIFY(!listing->hasFocus());
    });
    // Without it, the cursor's line is the one row that says where it is,
    // and a text another view finds is selected with no cursor drawn: from
    // one column to another, to a column further on, from a column before.
    rows.change(QStringLiteral("a line down, out of focus"), 2,
                [&] { QTest::keyClick(listing, Qt::Key_Down); });
    QVERIFY(!listing->hasFocus());
    const int found =
        int(listing->searchText().indexOf(QStringLiteral("eax, 12")));
    QVERIFY(found > 0);
    rows.change(QStringLiteral("a found text"), Some,
                [&] { QVERIFY(listing->selectSearchRange(found, 3)); });
    QCOMPARE(listing->selectedText(), QStringLiteral("eax"));
    rows.change(QStringLiteral("a longer found text"), 1,
                [&] { QVERIFY(listing->selectSearchRange(found, 4)); });
    rows.change(QStringLiteral("a text found a column before"), 1,
                [&] { QVERIFY(listing->selectSearchRange(found - 1, 5)); });
    QCOMPARE(listing->selectedText(), QStringLiteral(" eax,"));
    rows.change(QStringLiteral("the focus comes back"), Some, [&] {
      listing->setFocus();
      QTRY_VERIFY(listing->hasFocus());
      keys(Qt::Key_Left, 1);
      keys(Qt::Key_Home, 1);
      keys(Qt::Key_Right, 5);
    });
    QVERIFY(Access::highlight(*listing).isEmpty());
    // A page read again that brings the lines it brought: nothing is painted,
    // and every line read from it stands.
    const auto again = [&] {
      Access::acceptRowsAtCursor(*listing, page(said));
    };
    auto kept = Access::linesKept(*listing);
    QCOMPARE(rows.change(QStringLiteral("the page again"), 0, again), 0);
    QCOMPARE(Access::linesKept(*listing) - kept, quint64(Instructions + 1));
    // One whose row calls another name is painted in that row: as it lands,
    // within the call that takes it.
    kept = Access::linesKept(*listing);
    said.callee = QStringLiteral("renamed");
    {
      RowsOfAView::settle();
      const auto told = Access::pixelsAsked(*listing);
      PaintedParts atOnce;
      viewport->installEventFilter(&atOnce);
      again();
      viewport->removeEventFilter(&atOnce);
      const qint64 row = qint64(rowHeight) * viewport->width();
      QVERIFY(atOnce.area() > 0);
      QCOMPARE((qint64(Access::pixelsAsked(*listing) - told) + row - 1) / row,
               qint64(1));
    }
    QCOMPARE(Access::linesKept(*listing) - kept, quint64(Instructions));
    QVERIFY(listing->searchText().contains(QStringLiteral("call    renamed")));
    // A name as long, which the same spans color: the text alone differs.
    said.callee = QStringLiteral("renamer");
    QCOMPARE(rows.change(QStringLiteral("a name as long"), 1, again), 1);
    QVERIFY(listing->searchText().contains(QStringLiteral("call    renamer")));
    // The name in another color, and the name leading elsewhere: the spans
    // alone differ, and what the text had laid out is not kept for them.
    said.calleeRole = 5;
    QCOMPARE(rows.change(QStringLiteral("a name in another color"), 1, again),
             1);
    said.calleePlace = QStringLiteral("0x3000");
    rows.change(QStringLiteral("a name that leads elsewhere"), 1, again);
    while (Access::cursorRow(*listing) != 11)
      keys(Access::cursorRow(*listing) < 11 ? Qt::Key_Down : Qt::Key_Up, 1);
    keys(Qt::Key_End, 1);
    QCOMPARE(listing->operandTarget(), std::optional<Address>(0x3000));
    keys(Qt::Key_Home, 1);
    keys(Qt::Key_Right, 5);
    RowsOfAView::settle();
    // Its address in another class's color.
    said.callClass = 2;
    QCOMPARE(
        rows.change(QStringLiteral("an address of another class"), 1, again),
        1);
    // Rows that say another function without showing it: none is painted,
    // and what their text had laid out stands.  The header's row says the
    // function it always said, and is kept whole.
    kept = Access::linesKept(*listing);
    said.function = QStringLiteral("begin");
    QCOMPARE(rows.change(QStringLiteral("another function's name"), 0, again),
             0);
    QCOMPARE(Access::linesKept(*listing) - kept, quint64(1));
    QCOMPARE(listing->currentFunctionName(), QStringLiteral("begin"));
    // A jump that became a conditional one in a row that reads as it did:
    // the gutter draws its arrow anew, and no row is painted.
    said.jumpFlow = "cjump";
    {
      const int painted = rows.change(
          QStringLiteral("a jump that became conditional"), gutterRows, again);
      QVERIFY(painted > 0);
    }
    // A longer address before one line moves where every line begins.
    said.callPrefix = QStringLiteral(".text:000000000000102C:and:more");
    rows.change(QStringLiteral("a longer address"), Every, again);
    said.callPrefix.clear();
    rows.change(QStringLiteral("the addresses as they were"), Every, again);
    // Changes no code of the view's makes, and so none says: the view finds
    // them as it paints anything, and paints what they reach next.
    const QRect corner(viewport->width() - 1, viewport->height() - 1, 1, 1);
    rows.change(QStringLiteral("a highlight no one spoke of"), 3, [&] {
      Access::highlightUnsaid(*listing, QStringLiteral("loc_9000"));
      viewport->update(corner);
    });
    {
      const int painted = rows.change(
          QStringLiteral("an arrow no one spoke of"), gutterRows + 1, [&] {
            Access::arrowUnsaid(*listing, 7, 9);
            viewport->update(corner);
          });
      QVERIFY(painted > 0);
    }
    // Every row shows another line as the listing scrolls, begins elsewhere
    // as it scrolls sideways or drops its prefixes, and is colored anew by
    // another style.
    rows.change(QStringLiteral("three lines scrolled"), Every,
                [&] { Access::scroll(*listing, 3); });
    QCOMPARE(Access::top(*listing), 3);
    auto *across = listing->horizontalScrollBar();
    QVERIFY(across->maximum() > 20);
    rows.change(QStringLiteral("scrolled sideways"), Every,
                [&] { across->setValue(20); });
    rows.change(QStringLiteral("scrolled back"), Every,
                [&] { across->setValue(0); });
    rows.change(QStringLiteral("no prefixes"), Every,
                [&] { listing->setShowPrefixes(false); });
    rows.change(QStringLiteral("prefixes"), Every,
                [&] { listing->setShowPrefixes(true); });
    rows.change(QStringLiteral("another style"), Every,
                [&] { emit Theme::instance().changed(); });
    // One arrow, from a line in view to a line two views below.  Scrolled by
    // a line, where it leaves moves and where it lands, beyond the view,
    // does not; a view further down, where it lands moves and where it left,
    // above the view, does not; and on its line, it is drawn as the cursor's
    // without another arrow changing place with it.
    QJsonArray lone;
    for (int at = 0; at < 4 * inView; ++at)
      lone.append(at == 5 ? line(0x4000 + 4 * Address(at), 0, "insn",
                                 QStringLiteral("jmp     below"),
                                 QJsonArray{QJsonValue(QJsonArray{0, 3, 2})},
                                 "jump", 0x4000 + 4 * Address(5 + 2 * inView))
                          : line(0x4000 + 4 * Address(at), 0, "insn",
                                 QStringLiteral("mov     eax, ebx")));
    Access::acceptRows(*listing, lone, Access::Page::Replace);
    RowsOfAView::settle();
    QCOMPARE(Access::edges(*listing),
             QJsonArray{QJsonValue(QJsonArray{5, 5 + 2 * inView, false})});
    rows.change(QStringLiteral("where the one arrow leaves"), Every,
                [&] { Access::scroll(*listing, 1); });
    Access::scroll(*listing, 4 + inView);
    RowsOfAView::settle();
    QCOMPARE(Access::top(*listing), 5 + inView);
    rows.change(QStringLiteral("where the one arrow lands"), Every,
                [&] { Access::scroll(*listing, 1); });
    Access::scroll(*listing, -(6 + inView));
    listing->setFocus();
    keys(Qt::Key_Home, 1);
    keys(Qt::Key_Right, 5);
    keys(Qt::Key_Down, 4);
    RowsOfAView::settle();
    QCOMPARE(Access::top(*listing), 0);
    QCOMPARE(Access::cursorRow(*listing), 4);
    QVERIFY(Access::highlight(*listing).isEmpty());
    {
      const int painted =
          rows.change(QStringLiteral("onto the one arrow's line"),
                      2 + gutterRows, [&] { keys(Qt::Key_Down, 1); });
      QVERIFY(painted > 2);
    }
    QVERIFY2(rows.wrong.isEmpty(),
             qPrintable(rows.wrong.join(QStringLiteral("; "))));
    // Each of those paints was also compared with the view painted afresh,
    // where the screen's scale is whole (PaintCheck, cleanup).
    if (viewport->devicePixelRatioF() == 1)
      QVERIFY(PaintCheck::checks() > 0);
  }

  void aPatchedItemsRowIsPaintedOnceItsPatchIsKnown() {
    // The listing reads its lines again at a patch's revision, and learns
    // which bytes are patched from a read of the session's that lands after
    // them: the row of the patched item is painted again for that alone, and
    // once more when the patch is taken back.
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("fixture.bin")));
    auto *listing = bench.window->disassembly()->listing();
    const auto quiet = [&] {
      return ListingViewTestAccess::settled(*listing) &&
             !bench.session.queries().hasPending();
    };
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded() &&
                                 bench.session.indexReady() &&
                                 !bench.session.busy() && quiet(),
                             OpenTimeoutMs);
    const auto item = listing->currentItem();
    QVERIFY(item);
    RowsOfAView rows(
        listing->viewport(), ListingViewTestAccess::lineHeight(*listing),
        [&] { return ListingViewTestAccess::pixelsAsked(*listing); });
    if (!rows.pictures())
      QSKIP("The window keeps no picture that can be looked at");
    rows.change(QStringLiteral("a patch"), RowsOfAView::Some, [&] {
      bool done = false;
      bench.session.editBytePatch(
          "patch_apply",
          {{"address", hexAddress(*item)}, {"kind", "bytes"}, {"bytes", "2a"}},
          bench.session.epoch(), [&] { done = true; });
      QTRY_VERIFY_WITH_TIMEOUT(
          done && bench.session.hasBytePatch(*item) && quiet(), OpenTimeoutMs);
    });
    rows.change(QStringLiteral("the patch taken back"), RowsOfAView::Some, [&] {
      bool done = false;
      bench.session.editBytePatch("patch_revert",
                                  {{"address", hexAddress(*item)}},
                                  bench.session.epoch(), [&] { done = true; });
      QTRY_VERIFY_WITH_TIMEOUT(
          done && !bench.session.hasBytePatches() && quiet(), OpenTimeoutMs);
    });
    QVERIFY2(rows.wrong.isEmpty(),
             qPrintable(rows.wrong.join(QStringLiteral("; "))));
  }

  void listingArrowEndpointsFollowLoadedRows() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("fixture.bin")));
    auto *listing = bench.window->disassembly()->listing();
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded() &&
                                 ListingViewTestAccess::settled(*listing),
                             OpenTimeoutMs);
    const auto row = [](Address address, const char *kind, const char *flow,
                        std::optional<Address> target = {}) {
      QJsonObject value{{"item", hexAddress(address)},
                        {"kind", QLatin1String(kind)},
                        {"flow", QLatin1String(flow)},
                        {"text", "instruction"}};
      if (target)
        value["target"] = hexAddress(*target);
      return value;
    };
    using Access = ListingViewTestAccess;
    using Page = Access::Page;
    const QJsonArray rows{row(0x1000, "comment", ""),
                          row(0x1000, "header", ""),
                          row(0x1000, "insn", "jump", 0x1010),
                          row(0x1008, "data", "jump", 0x1008),
                          row(0x1010, "comment", ""),
                          row(0x1010, "label", ""),
                          row(0x1010, "insn", "cjump", 0x1000),
                          row(0x1014, "insn", "call", 0x1000),
                          row(0x1018, "insn", "jump", 0),
                          row(0x1020, "insn", "jump", 0x9999),
                          row(0x1028, "insn", "cjump", 0x1028),
                          row(0x1030, "insn", "cjump"),
                          row(0x1038, "insn", "ret", 0x1000)};
    Access::acceptRows(*listing, rows, Page::Replace);
    const QJsonArray expected{
        QJsonArray{2, 5, false},  QJsonArray{3, 13, false},
        QJsonArray{6, 1, true},   QJsonArray{8, -1, false},
        QJsonArray{9, 13, false}, QJsonArray{10, 10, true}};
    QCOMPARE(Access::edges(*listing), expected);
    const auto firstPaint = Access::arrows(*listing);
    QCOMPARE(Access::arrows(*listing), firstPaint);
    Access::acceptRows(*listing, {row(0, "label", "")}, Page::Before);
    QCOMPARE(Access::edges(*listing), Access::expectedEdges(*listing));
    Access::acceptRows(*listing, {row(0x9999, "insn", "")}, Page::After);
    QCOMPARE(Access::edges(*listing), Access::expectedEdges(*listing));
    QJsonArray tail;
    for (int index = 0;
         index < ::neverd::limits::gui::kListingViewMaxLoadedLines; ++index)
      tail.append(row(0x10000 + index, "insn", "jump", 0));
    Access::acceptRows(*listing, tail, Page::After);
    QCOMPARE(Access::rows(*listing),
             ::neverd::limits::gui::kListingViewMaxLoadedLines);
    QCOMPARE(Access::edges(*listing), Access::expectedEdges(*listing));
    Access::acceptRows(*listing, rows, Page::Replace);
    QCOMPARE(Access::edges(*listing), expected);
    QJsonArray prefix;
    for (int index = 0;
         index < ::neverd::limits::gui::kListingViewMaxLoadedLines; ++index) {
      auto before = row(0, "label", "");
      before["sub"] = index;
      prefix.append(before);
    }
    Access::acceptRows(*listing, prefix, Page::Before);
    QCOMPARE(Access::rows(*listing),
             ::neverd::limits::gui::kListingViewMaxLoadedLines);
    QCOMPARE(Access::edges(*listing), Access::expectedEdges(*listing));
    Access::acceptRows(*listing, {}, Page::Replace);
    QVERIFY(Access::edges(*listing).isEmpty());
    Access::acceptRows(*listing, rows, Page::Replace);
    listing->clear();
    QVERIFY(Access::edges(*listing).isEmpty());
  }

  void laterLinksSupersedeWhileTheProgramOpens() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    QStringList results;
    connect(&bench.session, &Session::opened, this, [&] {
      for (const auto &text :
           {QStringLiteral("ida:///addresses?rva=0x50&view=graph"),
            QStringLiteral("ida:///addresses?rva=0x44&view=disasm")}) {
        const auto link = parseDeepLink(text);
        QVERIFY(link.link);
        bench.window->openLink(*link.link,
                               [&](const QString &error) { results << error; });
      }
    });
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("fixture.bin")));
    QTRY_COMPARE_WITH_TIMEOUT(results.size(), 2, OpenTimeoutMs);
    QCOMPARE(results.front(),
             QStringLiteral("Another link took this one's place."));
    QCOMPARE(results.back(), QString());
    auto *assembly = bench.window->disassembly();
    QTRY_VERIFY_WITH_TIMEOUT(!assembly->listing()->jumpPending(),
                             OpenTimeoutMs);
    QVERIFY(!assembly->graphMode());
    QCOMPARE(assembly->currentItem(), std::optional<Address>(Base + 0x44));
  }

  void repeatedFunctionLinksReuseOnlyTheCurrentListingRevision() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("fixture.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *assembly = bench.window->disassembly();
    auto *listing = assembly->listing();
    const Address address = Base + 0x140;
    assembly->navigate(address);
    QTRY_COMPARE(listing->currentItem(), std::optional<Address>(address));
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.session.indexReady() && !bench.session.busy(), OpenTimeoutMs);
    QCOMPARE(listing->loadedFunctionAt(address),
             std::optional<Address>(address));
    const auto link =
        parseDeepLink(QStringLiteral("ida:///functions?ea=") +
                      hexAddress(address) + QStringLiteral("&view=disasm"));
    QVERIFY(link.link);
    QString result = QStringLiteral("pending");
    bool reloaded = true;
    bench.window->openLink(*link.link, [&](const QString &error) {
      reloaded = listing->jumpPending();
      result = error;
    });
    QTRY_COMPARE_WITH_TIMEOUT(result, QString(), OpenTimeoutMs);
    QVERIFY(!reloaded);
    QCOMPARE(listing->currentItem(), std::optional<Address>(address));
    bool edited = false, refreshed = false, invalidated = false;
    connect(
        &bench.session, &Session::commented, this,
        [&](Address, const QString &) {
          invalidated = !listing->loadedFunctionAt(address);
          assembly->navigate(address);
          refreshed = listing->jumpPending();
          edited = true;
        },
        Qt::SingleShotConnection);
    bench.session.setComment(address, QStringLiteral("fresh listing"));
    QTRY_VERIFY_WITH_TIMEOUT(edited, OpenTimeoutMs);
    QVERIFY(refreshed);
    QVERIFY(invalidated);
    QTRY_VERIFY_WITH_TIMEOUT(!listing->jumpPending(), OpenTimeoutMs);
    QCOMPARE(listing->currentItem(), std::optional<Address>(address));
    QCOMPARE(listing->loadedFunctionAt(address),
             std::optional<Address>(address));
  }

  void functionLinksSelectRowsBeyondTheLoadedPages() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("many-functions.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *functions = bench.functions();
    QTRY_COMPARE_WITH_TIMEOUT(functions->model().total(), 20000, OpenTimeoutMs);
    functions->model().sort(0, Qt::DescendingOrder);
    functions->setFilterText(QStringLiteral("function_1"));
    const Address target = Base + 599 * 16;
    const auto parsed = parseDeepLink(QStringLiteral("ida:///functions?ea=") +
                                      hexAddress(target));
    QVERIFY(parsed.link);
    QString result = QStringLiteral("pending");
    bench.window->openLink(*parsed.link,
                           [&](const QString &error) { result = error; });
    QTRY_COMPARE_WITH_TIMEOUT(result, QString(), OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(functions->currentAddress(),
                              std::optional<Address>(target), OpenTimeoutMs);
    QCOMPARE(functions->model().filter(), QString());
  }

  void nativeUrlEventsReachTheWindowThatOwnsTheirProgram() {
    QTemporaryDir directory;
    Workbench receiver;
    LoadDialogAcceptor loadDialogs;
    receiver.window->openFile(
        writeFixture(directory, QStringLiteral("receiver.bin")));
    QProcess target;
    target.start(QString::fromLocal8Bit(TEST_GUI),
                 {QStringLiteral("--worker"),
                  QString::fromLocal8Bit(TEST_WORKER),
                  QStringLiteral("--smoke-test"), QStringLiteral("--capture"),
                  directory.filePath(QStringLiteral("unused.png")),
                  QStringLiteral("--capture-delay"), QStringLiteral("60000"),
                  writeFixture(directory, QStringLiteral("target.bin"))});
    const auto closeTarget = qScopeGuard([&] {
      target.terminate();
      if (!target.waitForFinished(OpenTimeoutMs)) {
        target.kill();
        target.waitForFinished(OpenTimeoutMs);
      }
    });
    QVERIFY(target.waitForStarted(OpenTimeoutMs));
    QString endpoint;
    const auto targetInfo = [&]() -> QJsonObject {
      if (endpoint.isEmpty())
        for (const auto &instance : InstanceServer::discover())
          if (instance.pid == target.processId())
            endpoint = instance.server;
      return endpoint.isEmpty()
                 ? QJsonObject()
                 : InstanceServer::request(
                       endpoint, {{QStringLiteral("cmd"), "get_info"}})
                       .value_or(QJsonObject());
    };
    QTRY_VERIFY_WITH_TIMEOUT(receiver.session.loaded() &&
                                 targetInfo().value("loaded").toBool(),
                             OpenTimeoutMs);
    receiver.window->disassembly()->navigate(Base + 0x44);
    QTRY_COMPARE(receiver.window->disassembly()->currentItem(),
                 std::optional<Address>(Base + 0x44));
    LinkOpener opener(*receiver.window, receiver.session);
    qApp->installEventFilter(&opener);
    QFileOpenEvent event(
        QUrl(QStringLiteral("ida:///target.bin/addresses?ea=") +
             hexAddress(Base + 0x52)));
    QCoreApplication::sendEvent(qApp, &event);
    QTRY_COMPARE_WITH_TIMEOUT(
        addressValue(
            targetInfo().value("location").toObject().value("address")),
        std::optional<Address>(Base + 0x52), OpenTimeoutMs);
    QCOMPARE(receiver.window->disassembly()->currentItem(),
             std::optional<Address>(Base + 0x44));
    QFileOpenEvent own(
        QUrl(QStringLiteral("neverd:///receiver.bin/addresses?ea=") +
             hexAddress(Base + 0x42)));
    QCoreApplication::sendEvent(qApp, &own);
    QTRY_COMPARE_WITH_TIMEOUT(receiver.window->disassembly()->currentItem(),
                              std::optional<Address>(Base + 0x42),
                              OpenTimeoutMs);
  }

  void instanceProbesStopAtAResponsiveMatchAndShareTheirDeadline() {
    QTemporaryDir directory;
    QLocalServer stalled, untouched;
    stalled.setMaxPendingConnections(
        ::neverd::limits::gui::kInstanceProbeConcurrency + 1);
    stalled.setSocketOptions(QLocalServer::UserAccessOption);
    untouched.setSocketOptions(QLocalServer::UserAccessOption);
#ifdef Q_OS_WIN
    const QString prefix = QFileInfo(directory.path()).fileName();
#else
    const QString prefix = directory.path() + QLatin1Char('/');
#endif
    QVERIFY(stalled.listen(prefix + QStringLiteral("stalled")));
    QVERIFY(untouched.listen(prefix + QStringLiteral("untouched")));
    InstanceServer responder;
    responder.setInfo([] {
      return QJsonObject{{"loaded", true}, {"input_name", "target.bin"}};
    });
    QVERIFY(responder.start());
    QStringList servers{responder.serverName()};
    for (int index = 1;
         index < ::neverd::limits::gui::kInstanceProbeConcurrency; ++index)
      servers << stalled.fullServerName();
    servers << untouched.fullServerName();
    bool matched = false;
    auto replies = InstanceServer::requestMany(
        servers, {{"cmd", "get_info"}},
        ::neverd::limits::gui::kInstanceServerRequestTimeoutMs,
        [&](int index, const QJsonObject &info) {
          matched = index == 0 && info.value("input_name") == "target.bin";
          return matched;
        });
    QVERIFY(matched);
    QVERIFY(replies[0]);
    QVERIFY(!replies.back());
    QVERIFY(!untouched.hasPendingConnections());
    // A stalled earlier endpoint must not consume the later endpoint's
    // opportunity to answer within the same request budget.
    replies = InstanceServer::requestMany(
        {stalled.fullServerName(), responder.serverName()},
        {{"cmd", "get_info"}});
    QVERIFY(!replies[0]);
    QVERIFY(replies[1]);
    QCOMPARE(replies[1]->value("input_name"), QJsonValue("target.bin"));
    servers.clear();
    for (int index = 0;
         index < ::neverd::limits::gui::kInstanceProbeConcurrency; ++index)
      servers << stalled.fullServerName();
    servers << responder.serverName();
    replies = InstanceServer::requestMany(servers, {{"cmd", "get_info"}});
    QVERIFY(replies.back());
    QCOMPARE(replies.back()->value("input_name"), QJsonValue("target.bin"));
    QLocalServer malformed;
    malformed.setSocketOptions(QLocalServer::UserAccessOption);
    QVERIFY(malformed.listen(prefix + QStringLiteral("malformed")));
    connect(&malformed, &QLocalServer::newConnection, this, [&] {
      while (auto *socket = malformed.nextPendingConnection()) {
        connect(socket, &QLocalSocket::disconnected, socket,
                &QObject::deleteLater);
        socket->write("{\"loaded\":true,\"input_name\":\"target.bin\"}\n");
        socket->flush();
      }
    });
    const auto invalid = InstanceServer::requestMany(
        {malformed.fullServerName()}, {{"cmd", "get_info"}});
    QVERIFY(!invalid[0]);
  }

  void instanceRequestsSurviveQuotedFragmentBoundaries() {
    InstanceServer server;
    QVERIFY(server.start());
    const QString text = QStringLiteral("quoted } ") + QLatin1Char('\\') +
                         QLatin1Char('"') + QStringLiteral(" { 中文");
    const QByteArray wire =
        QJsonDocument(QJsonObject{{"cmd", "ping"}, {"padding", text}})
            .toJson(QJsonDocument::Compact);
    const QList<qsizetype> splits{wire.indexOf('}') + 1, wire.indexOf('\\') + 1,
                                  wire.indexOf(QStringLiteral("中").toUtf8()) +
                                      1};
    const auto connected = [&](QLocalSocket &socket) {
      socket.connectToServer(server.serverName());
      return socket.waitForConnected(
          ::neverd::limits::gui::kInstanceServerRequestTimeoutMs);
    };
    const auto reply = [&](QLocalSocket &socket) {
      QByteArray bytes;
      const bool received = QTest::qWaitFor(
          [&] {
            bytes += socket.readAll();
            return bytes.contains('\n');
          },
          OpenTimeoutMs);
      return received ? QJsonDocument::fromJson(bytes).object() : QJsonObject();
    };
    for (const auto split : splits) {
      QVERIFY(split > 0 && split < wire.size());
      QLocalSocket socket, barrier;
      QVERIFY(connected(socket));
      socket.write(wire.left(split));
      QVERIFY(connected(barrier));
      barrier.write("{\"cmd\":\"ping\"}");
      QCOMPARE(reply(barrier).value("status"), QJsonValue("ok"));
      QVERIFY(socket.readAll().isEmpty());
      socket.write(wire.mid(split));
      QCOMPARE(reply(socket).value("status"), QJsonValue("ok"));
    }
    QLocalSocket malformed;
    QVERIFY(connected(malformed));
    malformed.write("{\"cmd\":}");
    const auto refused = reply(malformed);
    QCOMPARE(refused.value("status"), QJsonValue("error"));
    QVERIFY(!refused.value("message").toString().isEmpty());
  }

  void pathfinderChooserLoadsBeforeFiltering_data() {
    QTest::addColumn<bool>("exclusion");
    QTest::addColumn<bool>("chooseImport");
    QTest::newRow("waypoint-function") << false << false;
    QTest::newRow("waypoint-import") << false << true;
    QTest::newRow("exclusion-function") << true << false;
    QTest::newRow("exclusion-import") << true << true;
  }

  void pathfinderChooserLoadsBeforeFiltering() {
    QFETCH(bool, exclusion);
    QFETCH(bool, chooseImport);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("pseudocode-import.bin")));
    // No later discovery or revision signal may load the new dialog for it.
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.session.indexReady() && !bench.session.busy(), OpenTimeoutMs);
    bench.action(ActionId::ViewPathfinder)->trigger();
    auto *view = bench.window->findChild<PathfinderView *>();
    QVERIFY(view);
    auto *add = view->findChild<QToolButton *>(
        exclusion ? QStringLiteral("pathfinderExclude")
                  : QStringLiteral("pathfinderAdd"));
    QVERIFY(add && add->isEnabled());

    bool loaded = false;
    QTimer chooser, timeout;
    connect(&chooser, &QTimer::timeout, this, [&] {
      QPointer<QDialog> dialog = visibleDialog();
      if (!dialog || dialog->objectName() != QLatin1String("pathfinderChooser"))
        return;
      auto *tabs = dialog->findChild<QTabWidget *>();
      if (!tabs || tabs->count() != 2)
        return;
      auto *functions = qobject_cast<ChooserView *>(tabs->widget(0));
      auto *imports = qobject_cast<ChooserView *>(tabs->widget(1));
      if (!functions || !imports || functions->model().addressAt(0) != Base ||
          imports->model().addressAt(0) != Base + 0x160)
        return;
      chooser.stop();
      timeout.stop();
      // Both pages arrived with empty filters, including the hidden tab.
      loaded = functions->model().filter().isEmpty() &&
               imports->model().filter().isEmpty() &&
               functions->model().index(0, 0).data().toString() ==
                   QStringLiteral("function_0") &&
               imports->model().index(0, 2).data().toString() ==
                   QStringLiteral("function_22");
      tabs->setCurrentIndex(chooseImport ? 1 : 0);
      auto *selected = chooseImport ? imports : functions;
      selected->table()->setCurrentIndex(selected->model().index(0, 0));
      if (auto *buttons = dialog->findChild<QDialogButtonBox *>())
        QTest::mouseClick(buttons->button(QDialogButtonBox::Ok),
                          Qt::LeftButton);
      else
        dialog->reject();
    });
    connect(&timeout, &QTimer::timeout, this, [] {
      if (auto *dialog = visibleDialog())
        dialog->reject();
    });
    timeout.setSingleShot(true);
    timeout.start(OpenTimeoutMs);
    chooser.start(10);
    QTest::mouseClick(add, Qt::LeftButton);
    QTRY_VERIFY2(loaded,
                 "The waypoint chooser did not load its unfiltered lists.");
    const QVector<Address> expected{chooseImport ? Base + 0x160 : Base};
    QTRY_COMPARE_WITH_TIMEOUT(exclusion ? view->exclusions()
                                        : view->waypoints(),
                              expected, OpenTimeoutMs);
  }

  void pathfinderListsTheCallPathsBetweenWaypoints() {
    // IDA's Pathfinder: Shift+F9 starts a path at the function under the
    // cursor and Ctrl+Shift+F9 adds the next.  Between the two the list
    // shows the paths, shortest first, each step with the call that reaches
    // it; an exclusion takes away the paths through a function, and the
    // project keeps the path.
    QTemporaryDir directory;
    const QString input =
        writeFixture(directory, QStringLiteral("fixture.bin"));
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(input);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(bench.session.findsCallPaths());
    QCOMPARE(bench.action(ActionId::PathfinderNewPath)->shortcut(),
             QKeySequence(QStringLiteral("Shift+F9")));
    QCOMPARE(bench.action(ActionId::PathfinderAddWaypoint)->shortcut(),
             QKeySequence(QStringLiteral("Ctrl+Shift+F9")));
    auto *disassembly = bench.window->disassembly();
    // An address inside a function stands for the function.
    disassembly->navigate(Base + 4);
    QTRY_COMPARE(disassembly->currentFunction(), std::optional<Address>(Base));
    QTRY_VERIFY(bench.action(ActionId::PathfinderNewPath)->isEnabled());
    bench.action(ActionId::PathfinderNewPath)->trigger();
    auto *view = bench.window->findChild<PathfinderView *>();
    QVERIFY(view);
    QTRY_COMPARE_WITH_TIMEOUT(view->waypoints(), QVector<Address>{Base},
                              OpenTimeoutMs);
    auto *status =
        view->findChild<QLabel *>(QStringLiteral("pathfinderStatus"));
    QVERIFY(status);
    QVERIFY(
        status->text().startsWith(QStringLiteral("Add two waypoints or more")));
    disassembly->navigate(Base + 0x42);
    QTRY_COMPARE(disassembly->currentFunction(),
                 std::optional<Address>(Base + 0x40));
    bench.action(ActionId::PathfinderAddWaypoint)->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(view->waypoints(),
                              (QVector<Address>{Base, Base + 0x40}),
                              OpenTimeoutMs);

    // function_0 reaches function_4 through function_3, and through
    // function_1, function_2 and function_3.
    QTreeWidget *list = view->waypointList();
    QTRY_COMPARE_WITH_TIMEOUT(status->text(),
                              QStringLiteral("Found 5 nodes on the paths."),
                              OpenTimeoutMs);
    QCOMPARE(list->topLevelItemCount(), 3);
    QCOMPARE(list->topLevelItem(0)->text(0), QStringLiteral("function_0"));
    QCOMPARE(list->topLevelItem(2)->text(0), QStringLiteral("function_4"));
    QTreeWidgetItem *segment = list->topLevelItem(1);
    QCOMPARE(segment->text(0), QStringLiteral("↓ 5 nodes (shortest: 2)"));
    QCOMPARE(segment->childCount(), 2);
    QCOMPARE(segment->child(0)->text(0),
             QStringLiteral("Path 1: function_0 → function_3 → "
                            "function_4"));
    QCOMPARE(segment->child(1)->text(0),
             QStringLiteral("Path 2: function_0 → function_1 → "
                            "function_2 → function_3 → function_4"));
    // A step names the instruction that reaches it, where activating it goes.
    QTreeWidgetItem *step = segment->child(0)->child(0);
    QCOMPARE(step->text(0), QStringLiteral("function_3"));
    QCOMPARE(step->text(2),
             QStringLiteral("call at %1").arg(displayAddress(Base + 2)));
    emit list->itemActivated(step, 0);
    QTRY_COMPARE(disassembly->currentAddress(),
                 std::optional<Address>(Base + 2));
    // Waypoints copy as their rows.
    list->clearSelection();
    list->topLevelItem(0)->setSelected(true);
    QCOMPARE(view->selectedText(),
             QStringLiteral("function_0\t%1").arg(displayAddress(Base)));

    // Without function_3 neither waypoint reaches the other.
    view->addExclusion(Base + 0x30);
    QTRY_COMPARE_WITH_TIMEOUT(status->text(), QStringLiteral("No path found."),
                              OpenTimeoutMs);
    QCOMPARE(view->exclusions(), QVector<Address>{Base + 0x30});
    QCOMPARE(list->topLevelItem(1)->text(0), QStringLiteral("↓ No path"));

    // The project keeps the waypoints and the exclusion with the user's
    // place, and shows them when it opens again.
    bench.session.saveDatabaseState();
    bench.action(ActionId::FileClose)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(view->waypoints().isEmpty());
    bench.window->openFile(input);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(view->waypoints(),
                              (QVector<Address>{Base, Base + 0x40}),
                              OpenTimeoutMs);
    QCOMPARE(view->exclusions(), QVector<Address>{Base + 0x30});
    QTRY_COMPARE_WITH_TIMEOUT(status->text(), QStringLiteral("No path found."),
                              OpenTimeoutMs);
  }

  void viewsNarrowPastTheirRows() {
    // A status line or a row of buttons is cut at its view's edge.  Kept
    // whole, the disassembly's status line held its dock over 500 pixels
    // wide, and the separators beside that dock would not move.
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("pseudocode-import.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    bench.window->disassembly()->navigate(Base + 0x140);
    QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewPseudocode)->trigger();
    bench.action(ActionId::ViewExtensions)->trigger();
    bench.action(ActionId::ViewLocalTypes)->trigger();
    bench.action(ActionId::ViewPathfinder)->trigger();
    auto *code = bench.codeView(QStringLiteral("source"));
    auto *extensions = bench.window->findChild<ExtensionsView *>();
    auto *types = bench.window->findChild<LocalTypesView *>();
    auto *pathfinder = bench.window->findChild<PathfinderView *>();
    QVERIFY(code && extensions && types && pathfinder && bench.functions());
    // Every button shows, as the fold button does for library code.
    for (auto *button : code->findChildren<QToolButton *>())
      button->show();
    const QString wide(400, QLatin1Char('x'));
    const QList<QWidget *> views{bench.window->disassembly(),
                                 code,
                                 bench.functions(),
                                 extensions,
                                 types,
                                 pathfinder};
    for (auto *view : views) {
      for (auto *label : view->findChildren<QLabel *>())
        label->setText(wide);
      QVERIFY2(view->minimumSizeHint().width() <= NarrowViewWidth,
               view->metaObject()->className());
    }
  }

  void closingFileClearsDisassemblyAndReopensAtTheSameAddress() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    QVERIFY(!path.isEmpty());
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *disassembly = bench.window->disassembly();
    auto *listing = disassembly->listing();
    disassembly->navigate(Base + 0x140);
    QTRY_COMPARE(listing->currentItem(), std::optional<Address>(Base + 0x140));
    QVERIFY(!listing->currentLineText().isEmpty());
    listing->setFocus();
    QTest::keyClick(listing, Qt::Key_Home);
    QTest::keyClick(listing, Qt::Key_Right, Qt::ShiftModifier);
    QVERIFY(!listing->selectedText().isEmpty());
    listing->horizontalScrollBar()->setValue(
        listing->horizontalScrollBar()->maximum());

    bench.action(ActionId::FileClose)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.loaded(), OpenTimeoutMs);
    // A closed image has no cached address, copyable text or scroll position.
    QVERIFY(!listing->currentAddress());
    QVERIFY(!listing->currentItem());
    QVERIFY(!listing->topItem());
    QVERIFY(!listing->currentFunction());
    QVERIFY(!listing->cursorLine());
    QVERIFY(listing->currentLineText().isEmpty());
    QVERIFY(listing->currentToken().isEmpty());
    QVERIFY(listing->selectedText().isEmpty());
    QVERIFY(!listing->jumpPending());
    QCOMPARE(listing->horizontalScrollBar()->maximum(), 0);
    QCOMPARE(listing->horizontalScrollBar()->value(), 0);
    QCOMPARE(listing->verticalScrollBar()->maximum(), 0);
    QCOMPARE(listing->verticalScrollBar()->value(), 0);
    QVERIFY(!disassembly->currentAddress());
    QVERIFY(!disassembly->canGoBack());
    QVERIFY(!disassembly->canGoForward());

    QSignalSpy locations(listing, &ListingView::locationChanged);
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    disassembly->navigate(Base + 0x140);
    QTRY_COMPARE(listing->currentItem(), std::optional<Address>(Base + 0x140));
    // Reusing an address in the new image still publishes its location.
    QVERIFY(!locations.isEmpty());
  }

  void closingDuringAJumpCancelsTheDeferredGraphSwitch() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    QVERIFY(!path.isEmpty());
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *disassembly = bench.window->disassembly();
    disassembly->navigate(Base + 0x140);
    QVERIFY(disassembly->listing()->jumpPending());
    disassembly->setGraphMode(true);
    QVERIFY(!disassembly->graphMode());
    bench.action(ActionId::FileClose)->trigger();
    QVERIFY(!bench.session.loaded());
    QVERIFY(!disassembly->listing()->jumpPending());

    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    disassembly->navigate(Base + 0x140);
    QTRY_COMPARE(disassembly->currentItem(),
                 std::optional<Address>(Base + 0x140));
    QVERIFY(!disassembly->graphMode());
  }

  void graphStopsWaitingWhenTheFileCloses() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    QVERIFY(!path.isEmpty());
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *disassembly = bench.window->findChild<DisassemblyView *>();
    QVERIFY(disassembly);
    disassembly->navigate(Base + 0x140);
    QTRY_COMPARE(disassembly->currentItem(),
                 std::optional<Address>(Base + 0x140));
    // The graph says it is laying out until its layout arrives...
    bench.action(ActionId::ViewToggleGraph)->trigger();
    QVERIFY(disassembly->graph()->waiting());
    // ...and stops when the file closes first.
    bench.session.closeFile();
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(!disassembly->graph()->waiting());
    QVERIFY(!disassembly->graph()->loaded());
    QVERIFY(!disassembly->graph()->function());
    QVERIFY(!disassembly->graph()->currentAddress());
    QVERIFY(!disassembly->listing()->currentItem());
  }

  void hexBytePatchF2PreviewApplyCancelAndRevert_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("light") << false;
    QTest::newRow("dark") << true;
  }

  void hexBytePatchF2PreviewApplyCancelAndRevert() {
    QFETCH(bool, dark);
    auto &theme = Theme::instance();
    const auto previous = theme.mode();
    const auto restore = qScopeGuard([&] { theme.setMode(previous); });
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("patch.bin"));
    QVERIFY(!path.isEmpty());
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    for (auto *dock :
         bench.window->findChildren<KDDockWidgets::QtWidgets::DockWidget *>())
      if (dock->uniqueName() == QLatin1String("hex-1"))
        dock->raise();
    auto *hex = bench.window->findChild<HexView *>();
    QVERIFY(hex);
    QTRY_VERIFY(hex->byteAt(Base).has_value());
    const auto original = *hex->byteAt(Base);
    hex->setCurrent(Base);
    hex->setFocus();
    QTest::keyClick(hex, Qt::Key_F2);
    QTRY_VERIFY(hex->findChild<PatchEditor *>());
    QPointer<PatchEditor> editor = hex->findChild<PatchEditor *>();
    auto *input = editor->findChild<QLineEdit *>("patchInput");
    auto *apply = editor->findChild<QPushButton *>("patchApply");
    QVERIFY(input && apply);
    input->setText("2a");
    QTRY_VERIFY_WITH_TIMEOUT(apply->isEnabled(), OpenTimeoutMs);
    QCOMPARE(*hex->byteAt(Base), original);
    if (const auto capture = qEnvironmentVariable("NEVERD_PATCH_CAPTURE_DIR");
        !capture.isEmpty()) {
      QDir().mkpath(capture);
      QVERIFY(bench.window->grab().save(
          capture + (dark ? "/hex-byte-preview-dark.png"
                          : "/hex-byte-preview-light.png")));
    }
    QTest::keyClick(input, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(!editor, OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(hex->byteAt(Base), std::optional<quint8>(0x2a),
                              OpenTimeoutMs);
    QTRY_VERIFY(bench.session.hasBytePatch(Base));
    hex->setCurrent(Base);
    hex->setFocus();
    QTest::keyClick(hex, Qt::Key_F2);
    QTRY_VERIFY(hex->findChild<PatchEditor *>());
    editor = hex->findChild<PatchEditor *>();
    input = editor->findChild<QLineEdit *>("patchInput");
    input->setText("55");
    QTest::keyClick(input, Qt::Key_Escape);
    QTRY_VERIFY(!editor);
    QCOMPARE(hex->byteAt(Base), std::optional<quint8>(0x2a));
    bench.session.editBytePatch("patch_revert", {{"address", hexAddress(Base)}},
                                bench.session.epoch());
    QTRY_COMPARE_WITH_TIMEOUT(hex->byteAt(Base),
                              std::optional<quint8>(original), OpenTimeoutMs);
    QTRY_VERIFY(!bench.session.hasBytePatch(Base));
  }

  void assemblyEditorRequiresOverlapConsentAndAppliesPaddedPreview() {
    QTemporaryDir directory;
    const auto path =
        writeFixture(directory, QStringLiteral("assembly-patch.bin"));
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    PatchEditor editor(bench.session, Base, "assemble", "mov eax, 1",
                       bench.window.get());
    editor.show();
    auto *apply = editor.findChild<QPushButton *>("patchApply");
    auto *preview = editor.findChild<QPlainTextEdit *>("patchPreview");
    auto *input = editor.findChild<QLineEdit *>("patchInput");
    QTRY_VERIFY_WITH_TIMEOUT(
        preview->toPlainText().contains("enable replacement"), OpenTimeoutMs);
    QVERIFY(!apply->isEnabled());
    auto *overlap = editor.findChildren<QCheckBox *>().at(1);
    overlap->setChecked(true);
    QTRY_VERIFY_WITH_TIMEOUT(apply->isEnabled(), OpenTimeoutMs);
    QVERIFY(preview->toPlainText().contains("b8010000009090"));
    input->setText("ret");
    overlap->setChecked(false);
    QTRY_VERIFY_WITH_TIMEOUT(apply->isEnabled(), OpenTimeoutMs);
    QVERIFY(preview->toPlainText().contains("c390"));
    QSignalSpy applied(&editor, &PatchEditor::applied);
    QTest::keyClick(input, Qt::Key_Return);
    // The committed request is already fixed. Do not accept edits that would
    // disappear when its asynchronous completion closes the editor.
    QVERIFY(!input->isEnabled());
    QVERIFY(!overlap->isEnabled());
    QTRY_COMPARE_WITH_TIMEOUT(applied.count(), 1, OpenTimeoutMs);
    QTRY_VERIFY(bench.session.hasBytePatch(Base));
  }

  void bytePatchEditorRejectsStalePreview() {
    QTemporaryDir directory;
    const auto path =
        writeFixture(directory, QStringLiteral("stale-patch.bin"));
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    PatchEditor editor(bench.session, Base, "bytes", "2a", bench.window.get());
    editor.show();
    auto *apply = editor.findChild<QPushButton *>("patchApply");
    QTRY_VERIFY_WITH_TIMEOUT(apply->isEnabled(), OpenTimeoutMs);
    bool done = false;
    bench.session.editBytePatch(
        "patch_apply",
        {{"address", hexAddress(Base)}, {"kind", "bytes"}, {"bytes", "55"}},
        bench.session.epoch(), [&] { done = true; });
    QTRY_VERIFY_WITH_TIMEOUT(done, OpenTimeoutMs);
    QSignalSpy applied(&editor, &PatchEditor::applied);
    QTest::mouseClick(apply, Qt::LeftButton);
    QVERIFY(!apply->isEnabled());
    QCOMPARE(applied.count(), 0);
    QVERIFY(editor.findChild<QPlainTextEdit *>("patchPreview")
                ->toPlainText()
                .contains("input changed"));
  }

  void nativePatchValueAndLargePreview_data() {
    QTest::addColumn<QString>("value");
    QTest::addColumn<QString>("expected");
    QTest::addColumn<bool>("dark");
    for (bool dark : {false, true}) {
      const auto suffix = dark ? "-dark" : "-light";
      QTest::newRow(qPrintable(QStringLiteral("leading-zero-decimal") + suffix))
          << QStringLiteral("042") << QStringLiteral("b82a000000") << dark;
      QTest::newRow(qPrintable(QStringLiteral("decimal-eight") + suffix))
          << QStringLiteral("08") << QStringLiteral("b808000000") << dark;
      QTest::newRow(qPrintable(QStringLiteral("hexadecimal") + suffix))
          << QStringLiteral("0x2a") << QStringLiteral("b82a000000") << dark;
      QTest::newRow(qPrintable(QStringLiteral("large-fill") + suffix))
          << QString() << QString() << dark;
    }
  }

  void nativePatchValueAndLargePreview() {
    QFETCH(QString, value);
    QFETCH(QString, expected);
    QFETCH(bool, dark);
    const auto worker = qEnvironmentVariable("NEVERD_PATCH_NATIVE_WORKER");
    if (worker.isEmpty())
      QSKIP("NEVERD_PATCH_NATIVE_WORKER is not configured");
    auto &theme = Theme::instance();
    const auto previous = theme.mode();
    const auto restore = qScopeGuard([&] { theme.setMode(previous); });
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    QTemporaryDir directory;
    const auto path = directory.filePath(QStringLiteral("patch-preview.raw"));
    QFile binary(path);
    QVERIFY(binary.open(QIODevice::WriteOnly));
    const auto bytes =
        QByteArray::fromHex("b807000000c3") + QByteArray(4090, '\xcc');
    QCOMPARE(binary.write(bytes), bytes.size());
    binary.close();
    Workbench bench(worker);
    LoadOptions options;
    options.loader = QStringLiteral("binary");
    options.processor = QStringLiteral("x86_64");
    options.platform = QStringLiteral("sysv");
    options.base = 0x1000;
    options.analysis = false;
    bench.session.open(path, options);
    QTRY_VERIFY2_WITH_TIMEOUT(bench.session.loaded(),
                              qPrintable(bench.session.lastError()),
                              NativeOpenTimeoutMs);
    auto *hex = bench.window->findChild<HexView *>();
    QVERIFY(hex);
    if (auto *dock = bench.dockFor(hex))
      dock->raise();
    hex->setCurrent(options.base, value.isEmpty() ? bytes.size() : 1);
    hex->setFocus();
    QTRY_VERIFY(hex->hasFocus());
    QTRY_VERIFY(hex->byteAt(options.base).has_value());
    QString preview;
    bool confirmed = false;
    QTimer answer;
    connect(&answer, &QTimer::timeout, &answer, [&] {
      auto *active = QApplication::activeModalWidget();
      if (auto *input = qobject_cast<QInputDialog *>(active)) {
        input->setTextValue(value);
        input->accept();
      } else if (auto *dialog = qobject_cast<QMessageBox *>(active);
                 dialog && dialog->objectName() ==
                               QStringLiteral("bytePatchConfirmation")) {
        preview = dialog->text();
        answer.stop();
        if (const auto capture =
                qEnvironmentVariable("NEVERD_PATCH_CAPTURE_DIR");
            !capture.isEmpty()) {
          QDir().mkpath(capture);
          QVERIFY(dialog->grab().save(capture + "/patch-confirmation-" +
                                      QTest::currentDataTag() + ".png"));
        }
        confirmed = true;
        dialog->reject();
      }
    });
    answer.start(5);
    const auto action = value.isEmpty() ? ActionId::EditPatchFillNops
                                        : ActionId::EditPatchConstant;
    QTRY_VERIFY(bench.action(action)->isEnabled());
    if (value.isEmpty()) {
      // Let the initial navigation settle before selecting the complete range.
      hex->setCurrent(options.base, bytes.size());
      QCOMPARE(hex->byteSelection(),
               (std::optional(std::pair{
                   options.base, options.base + Address(bytes.size()) - 1})));
    }
    bench.action(action)->trigger();
    QTRY_VERIFY2_WITH_TIMEOUT(confirmed, qPrintable(bench.session.lastError()),
                              NativeOpenTimeoutMs);
    if (value.isEmpty()) {
      QVERIFY2(
          preview.size() < 4096,
          "A large patch must not expand every byte in the confirmation label");
      QVERIFY2(preview.contains(QString::number(bytes.size())),
               qPrintable(preview));
    } else {
      QVERIFY2(preview.contains(expected), qPrintable(preview));
    }
    QVERIFY(!bench.session.hasBytePatches());
    QCOMPARE(readAll(path), bytes);
  }

  void narrowHexViewScrollsToItsText() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    QVERIFY(!path.isEmpty());
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    for (auto *dock :
         bench.window->findChildren<KDDockWidgets::QtWidgets::DockWidget *>())
      if (dock->uniqueName() == QLatin1String("hex-1"))
        dock->raise();
    auto *hex = bench.window->findChild<HexView *>();
    QVERIFY(hex);
    QTRY_VERIFY(hex->isVisible());
    hex->setCurrent(Base);
    QTRY_VERIFY_WITH_TIMEOUT(hex->byteAt(Base).has_value(), OpenTimeoutMs);
    // A pane narrower than a row scrolls sideways to the text column, which
    // it used to cut off.
    hex->setFixedWidth(360);
    auto *sideways = hex->horizontalScrollBar();
    QTRY_VERIFY(sideways->maximum() > 0);
    QVERIFY(sideways->isVisible());
    // Keys keep the byte they reach in view.
    sideways->setValue(0);
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    hex->setFocus();
    QTRY_VERIFY(hex->hasFocus());
    for (int byte = 0; byte < 15; ++byte)
      QTest::keyClick(hex, Qt::Key_Right);
    QCOMPARE(hex->currentAddress(), std::optional<Address>(Base + 15));
    QVERIFY(sideways->value() > 0);
    // A click on the last character at the end of the row takes its byte.
    sideways->setValue(sideways->maximum());
    const QFontMetricsF metrics(Theme::instance().codeFont());
    const qreal character = metrics.horizontalAdvance(QLatin1Char('0'));
    const QPoint last(int(hex->viewport()->width() -
                          ::neverd::limits::gui_config::kHexViewMargin -
                          character / 2),
                      int(std::ceil(metrics.lineSpacing())) / 2);
    QTest::mouseClick(hex->viewport(), Qt::LeftButton, Qt::NoModifier, last);
    QVERIFY(hex->currentAddress());
    QCOMPARE(*hex->currentAddress() % 16, Address(15));
  }

  void hexViewShownBeforeOpeningLoadsItsBytes() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    QVERIFY(!path.isEmpty());
    Workbench bench;
    // A restored desktop can show the hex view before the regions arrive.
    for (auto *dock :
         bench.window->findChildren<KDDockWidgets::QtWidgets::DockWidget *>())
      if (dock->uniqueName() == QLatin1String("hex-1"))
        dock->raise();
    auto *hex = bench.window->findChild<HexView *>();
    QVERIFY(hex);
    QTRY_VERIFY(hex->isVisible());
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(hex->byteAt(Base).has_value(), OpenTimeoutMs);
    QVERIFY(hex->isVisible());

    // Shift and the arrows select bytes, which copy as hex text.
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    hex->setCurrent(Base);
    hex->setFocus();
    QTRY_VERIFY(hex->hasFocus());
    for (int i = 0; i < 3; ++i)
      QTest::keyClick(hex, Qt::Key_Right, Qt::ShiftModifier);
    QCOMPARE(hex->selection(),
             (std::optional<std::pair<Address, Address>>({Base, Base + 3})));
    QStringList bytes;
    for (Address at = Base; at <= Base + 3; ++at) {
      QTRY_VERIFY(hex->byteAt(at).has_value());
      bytes.append(QStringLiteral("%1")
                       .arg(*hex->byteAt(at), 2, 16, QLatin1Char('0'))
                       .toUpper());
    }
    clearClipboard();
    QTest::keyClick(hex, Qt::Key_C, Qt::ControlModifier);
    QTRY_COMPARE(clipboardText(), bytes.join(' '));
    clearClipboard();
    bench.action(ActionId::EditCopy)->trigger();
    QTRY_COMPARE(clipboardText(), bytes.join(' '));
    // A move without Shift ends the selection.
    QTest::keyClick(hex, Qt::Key_Left);
    QVERIFY(!hex->selection());
  }

  void clickingAHexRowAddressSelectsIt() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    QVERIFY(!path.isEmpty());
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    for (auto *dock :
         bench.window->findChildren<KDDockWidgets::QtWidgets::DockWidget *>())
      if (dock->uniqueName() == QLatin1String("hex-1"))
        dock->raise();
    auto *hex = bench.window->findChild<HexView *>();
    QVERIFY(hex);
    QTRY_VERIFY(hex->isVisible());
    hex->setCurrent(Base);
    QTRY_VERIFY_WITH_TIMEOUT(hex->byteAt(Base + 0x21).has_value(),
                             OpenTimeoutMs);
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    hex->horizontalScrollBar()->setValue(0);
    hex->verticalScrollBar()->setValue(0);
    auto *viewport = hex->viewport();
    const QFontMetricsF metrics(Theme::instance().codeFont());
    const qreal character = metrics.horizontalAdvance(QLatin1Char('0'));
    const int height = int(std::ceil(metrics.lineSpacing()));
    const qreal margin = ::neverd::limits::gui_config::kHexViewMargin;
    // The middle of a row's address, and of its first byte after two spaces.
    const auto address = [&](int row) {
      return QPoint(qRound(margin + 8 * character), row * height + height / 2);
    };
    const auto firstByte = [&](int row) {
      return QPoint(qRound(margin + (16 + 2 + 1) * character),
                    row * height + height / 2);
    };
    const auto byteText = [hex](Address at) {
      return QStringLiteral("%1")
          .arg(*hex->byteAt(at), 2, 16, QLatin1Char('0'))
          .toUpper();
    };
    const auto click = [viewport](Qt::MouseButton button, QPoint at,
                                  Qt::KeyboardModifiers modifiers = {}) {
      QTest::mouseClick(viewport, button, modifiers, at);
    };
    click(Qt::LeftButton, firstByte(0));
    QCOMPARE(hex->currentAddress(), std::optional<Address>(Base));

    // The click goes to the row and copies its address as drawn.
    click(Qt::LeftButton, address(1));
    QCOMPARE(hex->currentAddress(), std::optional<Address>(Base + 0x10));
    QVERIFY(!hex->selection());
    clearClipboard();
    QTest::keyClick(hex, Qt::Key_C, Qt::ControlModifier);
    QTRY_COMPARE(clipboardText(), displayAddress(Base + 0x10, 16));
    clearClipboard();
    bench.action(ActionId::EditCopy)->trigger();
    QTRY_COMPARE(clipboardText(), displayAddress(Base + 0x10, 16));
    // A click on the byte the address went to copies the byte again.
    click(Qt::LeftButton, firstByte(1));
    QCOMPARE(hex->currentAddress(), std::optional<Address>(Base + 0x10));
    clearClipboard();
    QTest::keyClick(hex, Qt::Key_C, Qt::ControlModifier);
    QTRY_COMPARE(clipboardText(), byteText(Base + 0x10));
    // So does a key that moves on from the address.
    click(Qt::LeftButton, address(2));
    QTest::keyClick(hex, Qt::Key_Right);
    QCOMPARE(hex->currentAddress(), std::optional<Address>(Base + 0x21));
    clearClipboard();
    QTest::keyClick(hex, Qt::Key_C, Qt::ControlModifier);
    QTRY_COMPARE(clipboardText(), byteText(Base + 0x21));
    // A right click selects the address as well; Shift extends nothing.
    click(Qt::RightButton, address(1));
    click(Qt::LeftButton, address(2), Qt::ShiftModifier);
    QCOMPARE(hex->currentAddress(), std::optional<Address>(Base + 0x10));
    clearClipboard();
    bench.action(ActionId::EditCopy)->trigger();
    QTRY_COMPARE(clipboardText(), displayAddress(Base + 0x10, 16));
  }

  void hiddenStringReferencesLoadTheLatestFilterWhenShown() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    AddressSpace space;
    ChooserModel model(session, space, ChooserKind::StringReferences);
    model.setPageVisible(false);
    session.open(writeFixture(directory, QStringLiteral("fixture.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    model.setFilter(QStringLiteral("Wide"));
    QVERIFY(!model.loading());
    QCOMPARE(model.total(), 0);
    model.setPageVisible(true);
    QTRY_COMPARE_WITH_TIMEOUT(model.total(), 1, OpenTimeoutMs);
    QCOMPARE(model.rowObject(0).value("text").toString(),
             QStringLiteral("Wide"));
    model.setPageVisible(false);
    model.setFilter({});
    QVERIFY(!model.loading());
    model.cancelLoading();
    model.setPageVisible(true);
    QVERIFY(model.cancelled());
    QVERIFY(!model.loading());
    model.resumeLoading();
    QTRY_COMPARE_WITH_TIMEOUT(model.total(), 2, OpenTimeoutMs);
  }

  void stringReferencesAndHexTextEncodings() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    QVERIFY(!path.isEmpty());
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);

    // The reference search lists instructions with the strings they use and
    // opens ready for a query.
    bench.action(ActionId::SearchStringReferences)->trigger();
    ChooserView *references = nullptr;
    for (auto *view : bench.window->findChildren<ChooserView *>())
      if (view->model().kind() == ChooserKind::StringReferences)
        references = view;
    QVERIFY(references);
    QTRY_VERIFY(references->findChild<QLineEdit *>()->isVisible());
    QTRY_COMPARE_WITH_TIMEOUT(references->model().total(), 2, OpenTimeoutMs);
    QTRY_COMPARE(references->model().rowObject(1).value("text").toString(),
                 QStringLiteral("Wide"));
    QCOMPARE(references->model().addressAt(1),
             std::optional<Address>(Base + 0x73));
    // Its cross references are those of the string, not the instruction.
    QCOMPARE(references->model().referenceAddressAt(1),
             std::optional<Address>(Base + 0x3108));
    references->setFilterText(QString::fromUtf8("\u6587"));
    QTRY_COMPARE(references->model().total(), 1);

    // In the Strings list, Ctrl+X lists the selected string's references.
    bench.action(ActionId::ViewStrings)->trigger();
    ChooserView *strings = nullptr;
    for (auto *view : bench.window->findChildren<ChooserView *>())
      if (view->model().kind() == ChooserKind::Strings)
        strings = view;
    QVERIFY(strings);
    QTRY_COMPARE_WITH_TIMEOUT(strings->model().total(), 2, OpenTimeoutMs);
    QTRY_VERIFY(strings->model().addressAt(1).has_value());
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    strings->table()->setFocus();
    strings->table()->setCurrentIndex(strings->model().index(1, 0));
    QTRY_VERIFY(strings->table()->hasFocus());
    QString title;
    QTimer::singleShot(0, [&title] {
      if (auto *dialog = visibleDialog(QStringLiteral("referencesDialog"))) {
        title = dialog->windowTitle();
        dialog->close();
      }
    });
    QTest::keyClick(strings->table(), Qt::Key_X, Qt::ControlModifier);
    QTRY_VERIFY(!title.isEmpty());
    QVERIFY2(
        title.contains(QStringLiteral("FFFF800012343108"), Qt::CaseInsensitive),
        qPrintable(title));

    // The hex view's text column reads the bytes in a chosen encoding.
    for (auto *dock :
         bench.window->findChildren<KDDockWidgets::QtWidgets::DockWidget *>())
      if (dock->uniqueName() == QLatin1String("hex-1"))
        dock->raise();
    auto *hex = bench.window->findChild<HexView *>();
    QVERIFY(hex);
    QTRY_VERIFY(hex->isVisible());
    hex->setCurrent(Base + 0x3108);
    QTRY_COMPARE_WITH_TIMEOUT(hex->textAt(Base + 0x3109),
                              std::optional<QString>(QStringLiteral(".")),
                              OpenTimeoutMs);
    hex->setTextEncoding(QStringLiteral("utf-16le"));
    QTRY_COMPARE_WITH_TIMEOUT(hex->textAt(Base + 0x3108),
                              std::optional<QString>(QStringLiteral("W")),
                              OpenTimeoutMs);
    QCOMPARE(hex->textAt(Base + 0x3109), std::optional<QString>(QString()));
    QCOMPARE(QSettings().value(QStringLiteral("hex/textEncoding")).toString(),
             QStringLiteral("utf-16le"));
    // An encoding the engine does not know falls back to ASCII.
    hex->setTextEncoding(QStringLiteral("klingon"));
    QTRY_COMPARE_WITH_TIMEOUT(hex->textEncoding(), QString(), OpenTimeoutMs);
    QVERIFY(!QSettings().contains(QStringLiteral("hex/textEncoding")));
  }

  void browseListsLoadWithoutTypingAndReloadWithTheProject_data() {
    QTest::addColumn<int>("kind");
    QTest::addColumn<int>("action");
    struct Case {
      const char *Name;
      ChooserKind Kind;
      ActionId Action;
    };
    for (const auto &row : {
             Case{"functions", ChooserKind::Functions, ActionId::ViewFunctions},
             Case{"names", ChooserKind::Names, ActionId::ViewNames},
             Case{"strings", ChooserKind::Strings, ActionId::ViewStrings},
             Case{"segments", ChooserKind::Segments, ActionId::ViewSegments},
             Case{"imports", ChooserKind::Imports, ActionId::ViewImports},
             Case{"exports", ChooserKind::Exports, ActionId::ViewExports},
             Case{"string-references", ChooserKind::StringReferences,
                  ActionId::SearchStringReferences},
         })
      QTest::newRow(row.Name) << int(row.Kind) << int(row.Action);
  }

  void browseListsLoadWithoutTypingAndReloadWithTheProject() {
    QFETCH(int, kind);
    QFETCH(int, action);
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loadDialogs;
    const QString input =
        writeFixture(directory, QStringLiteral("pseudocode-import.bin"));
    bench.window->openFile(input);
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.session.indexReady() && !bench.session.busy(), OpenTimeoutMs);
    const auto chooser = [&]() -> ChooserView * {
      for (auto *view : bench.window->findChildren<ChooserView *>())
        if (view->model().kind() == ChooserKind(kind))
          return view;
      return nullptr;
    };
    if (ChooserKind(kind) == ChooserKind::Imports ||
        ChooserKind(kind) == ChooserKind::Exports) {
      auto *hidden = chooser();
      QVERIFY(hidden);
      QCOMPARE(hidden->model().total(), 0);
    }
    QVERIFY(bench.action(ActionId(action))->isEnabled());
    bench.action(ActionId(action))->trigger();
    auto *list = chooser();
    QVERIFY(list);
    QTRY_VERIFY_WITH_TIMEOUT(list->model().total() > 0 &&
                                 list->model().addressAt(0).has_value(),
                             OpenTimeoutMs);
    QVERIFY(!list->model().index(0, 0).data().toString().isEmpty());
    // Each of these lists shows each row's icon in its first column, as the
    // Functions list does.
    QVERIFY(!list->model()
                 .index(0, 0)
                 .data(Qt::DecorationRole)
                 .value<QIcon>()
                 .isNull());
    // A first column of addresses starts wide enough for its icon and its
    // whole text.
    if (ChooserKind(kind) == ChooserKind::Strings ||
        ChooserKind(kind) == ChooserKind::Imports) {
      const QAbstractItemView *rows = list->table();
      const int width = list->table()->header()->sectionSize(0);
      QVERIFY2(width >= rows->sizeHintForColumn(0),
               qPrintable(QStringLiteral("%1 < %2").arg(width).arg(
                   rows->sizeHintForColumn(0))));
    }
    QVERIFY(list->model().filter().isEmpty());
    bench.action(ActionId::FileClose)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.loaded(), OpenTimeoutMs);
    QCOMPARE(list->model().total(), 0);
    bench.window->openFile(input);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(list->model().total() > 0 &&
                                 list->model().addressAt(0).has_value(),
                             OpenTimeoutMs);
    QVERIFY(list->model().filter().isEmpty());
  }

  void aColumnOfNumbersHasItsTitleOverThem() {
    // Numbers keep to the right edge of their column, so the title of a
    // column of them stands there too, not a long way left of its numbers.
    Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
    const QVariant right = int(Qt::AlignRight | Qt::AlignVCenter);
    int numbers = 0;
    for (const auto kind :
         {ChooserKind::Functions, ChooserKind::Strings, ChooserKind::Segments,
          ChooserKind::Imports, ChooserKind::Exports}) {
      ChooserModel model(bench.session, bench.window->addressSpace(), kind);
      model.setLocalRows({QJsonObject{{"name", "x"}}});
      for (int column = 0; column < model.columnCount(); ++column) {
        const QVariant cells =
            model.index(0, column).data(Qt::TextAlignmentRole);
        QCOMPARE(
            model.headerData(column, Qt::Horizontal, Qt::TextAlignmentRole),
            cells);
        numbers += cells == right;
      }
    }
    QVERIFY(numbers >= 5);
    // The functions' length is a number; their name and start are not.
    ChooserModel functions(bench.session, bench.window->addressSpace(),
                           ChooserKind::Functions);
    QCOMPARE(functions.headerData(3, Qt::Horizontal, Qt::TextAlignmentRole),
             right);
    QVERIFY(functions.headerData(0, Qt::Horizontal, Qt::TextAlignmentRole)
                .isNull());
    QVERIFY(functions.headerData(2, Qt::Horizontal, Qt::TextAlignmentRole)
                .isNull());
    // The type libraries' counts are numbers too.
    TypeLibrariesView libraries(bench.session);
    auto *list =
        libraries.findChild<QTreeWidget *>(QStringLiteral("typeLibrariesList"));
    QVERIFY(list);
    int counts = 0;
    for (int column = 0; column < list->columnCount(); ++column) {
      const int alignment = list->headerItem()->textAlignment(column);
      if (alignment & Qt::AlignRight)
        ++counts;
    }
    QCOMPARE(counts, 3);
    QVERIFY(!(list->headerItem()->textAlignment(0) & Qt::AlignRight));
  }

  void aListRowShowsTheIconOfWhatItIs() {
    // Each row of every list shows, in its first column, the icon of what
    // the row says it is, or its list's where it has none of its own.
    Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
    const auto shown = [&](ChooserKind kind, const QJsonArray &rows) {
      ChooserModel model(bench.session, bench.window->addressSpace(), kind);
      model.setLocalRows(rows);
      QStringList keys;
      for (int row = 0; row < model.rowCount(); ++row) {
        keys.append(QString::number(model.index(row, 0)
                                        .data(Qt::DecorationRole)
                                        .value<QIcon>()
                                        .cacheKey()));
        // Only the first column shows an icon.
        if (!model.index(row, 1).data(Qt::DecorationRole).isNull())
          keys.append(QStringLiteral("an icon in the second column"));
      }
      return keys;
    };
    const auto keysOf = [](std::initializer_list<QIcon> icons) {
      QStringList keys;
      for (const auto &image : icons)
        keys.append(QString::number(image.cacheKey()));
      return keys;
    };
    const auto named = [](const char *kind) {
      return QJsonObject{{"name", QStringLiteral("x")},
                         {"address", QStringLiteral("0x1000")},
                         {"kind", QLatin1String(kind)}};
    };
    QCOMPARE(shown(ChooserKind::Names,
                   {named("function"), named("library"), named("thunk"),
                    named("import"), named("data"), named("string")}),
             keysOf({rowIcon("functions"), icon("function_library"),
                     icon("function_thunk"), rowIcon("imports"),
                     rowIcon("data_item"), rowIcon("string_item")}));
    QCOMPARE(shown(ChooserKind::Segments, {QJsonObject{{"name", ".text"}}}),
             keysOf({rowIcon("segment")}));
    QCOMPARE(shown(ChooserKind::Strings, {QJsonObject{{"text", "s"}}}),
             keysOf({rowIcon("string_item")}));
    QCOMPARE(shown(ChooserKind::Imports, {QJsonObject{{"name", "puts"}}}),
             keysOf({rowIcon("imports")}));
    QCOMPARE(shown(ChooserKind::Exports, {named("export"), named("entry")}),
             keysOf({rowIcon("exports"), icon("entry")}));
    QCOMPARE(shown(ChooserKind::ComputedStrings, {QJsonObject{{"text", "s"}}}),
             keysOf({rowIcon("string_item")}));
    // A row with no icon of its own shows its list's.
    QCOMPARE(shown(ChooserKind::StringReferences, {QJsonObject{{"text", "s"}}}),
             keysOf({rowIcon("string_references")}));
    QCOMPARE(shown(ChooserKind::CrossReferences, {QJsonObject{{"text", "x"}}}),
             keysOf({rowIcon("xrefs")}));
    QCOMPARE(shown(ChooserKind::SearchResults, {QJsonObject{{"context", "x"}}}),
             keysOf({rowIcon("search_text")}));
    QCOMPARE(shown(ChooserKind::Bookmarks, {QJsonObject{{"text", "b"}}}),
             keysOf({rowIcon("bookmark")}));
    QCOMPARE(shown(ChooserKind::PatchedBytes, {QJsonObject{{"kind", "bytes"}}}),
             keysOf({rowIcon("patched_bytes")}));
  }

  void jumpMatchesRetireWhenTheExpressionChanges() {
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("fixture.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.session.indexReady() && !bench.session.busy(), OpenTimeoutMs);
    const auto oldHistory = QSettings().value(QStringLiteral("jump/history"));
    const auto restore = qScopeGuard([&] {
      if (oldHistory.isValid())
        QSettings().setValue(QStringLiteral("jump/history"), oldHistory);
      else
        QSettings().remove(QStringLiteral("jump/history"));
    });
    const QString recent = hexAddress(Base + 0x40);
    QSettings().setValue(QStringLiteral("jump/history"), QStringList{recent});
    JumpDialog dialog(bench.session, bench.window->addressSpace(), std::nullopt,
                      bench.window.get());
    auto *input = dialog.findChild<QLineEdit *>();
    auto *matches = dialog.findChild<QListWidget *>();
    QVERIFY(input && matches);
    QCOMPARE(matches->count(), 1);
    QCOMPARE(matches->item(0)->text(), recent);
    input->setText(QStringLiteral("function_1"));
    QTRY_VERIFY_WITH_TIMEOUT(matches->count() > 1, OpenTimeoutMs);
    QVERIFY(matches->item(0)->text().startsWith(QStringLiteral("function_1")));
    matches->setCurrentRow(0);
    input->clear();
    QTRY_COMPARE_WITH_TIMEOUT(matches->count(), 1, OpenTimeoutMs);
    QCOMPARE(matches->item(0)->text(), recent);
    input->setText(QStringLiteral("function_2"));
    QVERIFY2(!matches->currentItem(),
             "The previous expression kept its jump target.");
  }

  void jumpDialogPreviewsWhereEnterGoes() {
    // Beside the matches the dialog previews where Enter goes: the chosen
    // match, else the typed expression; text naming nothing shows nothing.
    QTemporaryDir directory;
    Workbench bench;
    bench.window->openFile(
        writeFixture(directory, QStringLiteral("fixture.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.session.indexReady() && !bench.session.busy(), OpenTimeoutMs);
    JumpDialog dialog(bench.session, bench.window->addressSpace(), Base,
                      bench.window.get());
    auto *input = dialog.findChild<QLineEdit *>();
    auto *matches = dialog.findChild<QListWidget *>();
    auto *preview =
        dialog.findChild<ListingView *>(QStringLiteral("jumpPreview"));
    QVERIFY(input && matches && preview);
    QCOMPARE(preview->focusPolicy(), Qt::NoFocus);
    input->setText(displayAddress(Base + 0x140, 16));
    QTRY_COMPARE_WITH_TIMEOUT(preview->currentItem(),
                              std::optional<Address>(Base + 0x140),
                              OpenTimeoutMs);
    input->setText(QStringLiteral("function_5"));
    QTRY_VERIFY_WITH_TIMEOUT(matches->count() > 0, OpenTimeoutMs);
    matches->setCurrentRow(0);
    QCOMPARE(matches->item(0)->text(), QStringLiteral("function_5"));
    QTRY_COMPARE_WITH_TIMEOUT(preview->currentItem(),
                              std::optional<Address>(Base + 0x50),
                              OpenTimeoutMs);
    input->setText(QStringLiteral("no_such_name_anywhere"));
    QTRY_VERIFY_WITH_TIMEOUT(!preview->currentItem(), OpenTimeoutMs);
  }

  void viewsFollowTheSessionAndNavigation() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    QVERIFY(!path.isEmpty());
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *disassembly = bench.window->disassembly();
    QTRY_COMPARE_WITH_TIMEOUT(disassembly->currentItem(),
                              std::optional<Address>(Base), OpenTimeoutMs);

    // The function window pages rows from the worker.
    auto *functions = bench.functions();
    QVERIFY(functions);
    QTRY_COMPARE_WITH_TIMEOUT(functions->model().total(), 600, OpenTimeoutMs);
    QTRY_COMPARE(functions->model().rowObject(0).value("name").toString(),
                 QStringLiteral("function_0"));
    QCOMPARE(functions->model().addressAt(0), std::optional<Address>(Base));
    functions->setFilterText(QStringLiteral("function_599"));
    QTRY_COMPARE(functions->model().total(), 1);
    QTRY_COMPARE(functions->model().rowObject(0).value("name").toString(),
                 QStringLiteral("function_599"));
    QCOMPARE(functions->model().addressAt(0),
             std::optional<Address>(Base + 0x2570));
    functions->setFilterText({});
    QTRY_COMPARE(functions->model().total(), 600);
    // Rows that arrive before the regions name their segments once the
    // regions do: only the Segment column repaints.
    QTRY_VERIFY(functions->model().rowCount() > 0);
    QSignalSpy repaint(&functions->model(), &QAbstractItemModel::dataChanged);
    functions->model().addressSpaceChanged();
    QCOMPARE(repaint.size(), 1);
    QCOMPARE(repaint.first().at(0).toModelIndex().column(), 1);
    QCOMPARE(repaint.first().at(1).toModelIndex().column(), 1);

    // Navigation records history and synchronizes the hex view.
    disassembly->navigate(Base + 0x140);
    QTRY_COMPARE(disassembly->currentItem(),
                 std::optional<Address>(Base + 0x140));
    QTRY_COMPARE(disassembly->currentFunction(),
                 std::optional<Address>(Base + 0x140));
    auto *hex = bench.window->findChild<HexView *>();
    QVERIFY(hex);
    QTRY_COMPARE(hex->currentAddress(), std::optional<Address>(Base + 0x140));
    QVERIFY(disassembly->canGoBack());
    disassembly->goBack();
    QTRY_COMPARE(disassembly->currentItem(), std::optional<Address>(Base));
    QVERIFY(disassembly->canGoForward());
    disassembly->goForward();
    QTRY_COMPARE(disassembly->currentItem(),
                 std::optional<Address>(Base + 0x140));

    // Pseudocode pages every line of the function.
    bench.action(ActionId::ViewPseudocode)->trigger();
    CodeView *pseudocode = nullptr;
    QTRY_VERIFY((pseudocode = bench.codeView(QStringLiteral("source"))) !=
                nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(
        pseudocode->text()->allText().contains(QStringLiteral("code line 699")),
        OpenTimeoutMs);
    QCOMPARE(pseudocode->text()->function(),
             std::optional<Address>(Base + 0x140));

    // An IR row the user selects takes the disassembly cursor along; Tab
    // moves the focus there too.
    bench.action(ActionId::ViewLowIR)->trigger();
    CodeView *ir = nullptr;
    QTRY_VERIFY((ir = bench.codeView(QStringLiteral("low"))) != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(ir->text()->lineCount() > 3, OpenTimeoutMs);
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    ir->text()->setFocus();
    QTRY_VERIFY(ir->text()->hasFocus());
    ir->text()->setCursorLine(3);
    QTRY_COMPARE(disassembly->currentItem(),
                 std::optional<Address>(Base + 0x143));
    QVERIFY(ir->text()->hasFocus());
    bench.action(ActionId::JumpPseudocode)->trigger();
    QTRY_VERIFY(disassembly->isAncestorOf(QApplication::focusWidget()));
    QCOMPARE(disassembly->currentItem(), std::optional<Address>(Base + 0x143));

    // Copy takes the lines selected in the window holding the focus, also in
    // an IR window switched to pseudocode, which is not the pseudocode
    // window; it used to copy the disassembly.
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    ir->setRepresentation(QStringLiteral("source"));
    QTRY_VERIFY_WITH_TIMEOUT(
        !ir->text()->loading() && ir->text()->lineCount() > 3, OpenTimeoutMs);
    // Two windows showing pseudocode are lettered apart.
    QCOMPARE(bench.dockTitle(QStringLiteral("pseudocode-a")),
             QStringLiteral("Pseudocode-A"));
    QCOMPARE(bench.dockTitle(QStringLiteral("ir-a")),
             QStringLiteral("Pseudocode-B"));
    ir->text()->setFocus();
    QTRY_VERIFY(ir->text()->hasFocus());
    ir->text()->setCursorLine(1);
    QTest::keyClick(ir->text(), Qt::Key_Down, Qt::ShiftModifier);
    QTest::keyClick(ir->text(), Qt::Key_End, Qt::ShiftModifier);
    const QString lines = QStringLiteral("// code line 1\n// code line 2");
    clearClipboard();
    QTest::keyClick(ir->text(), Qt::Key_C, Qt::ControlModifier);
    QCOMPARE(clipboardText(), lines);
    clearClipboard();
    bench.action(ActionId::EditCopy)->trigger();
    QCOMPARE(clipboardText(), lines);

    // C opens at the definition: the includes and declarations before it fold
    // into one line, which Keypad + expands and Keypad - folds again, and
    // which copies as the lines it stands for.
    pseudocode->setRepresentation(QStringLiteral("llvmc"));
    QCOMPARE(bench.dockTitle(QStringLiteral("pseudocode-a")),
             QStringLiteral("LLVM C-A"));
    QCOMPARE(bench.dockTitle(QStringLiteral("ir-a")),
             QStringLiteral("Pseudocode-A"));
    auto *code = pseudocode->text();
    QTRY_VERIFY_WITH_TIMEOUT(settled(code) && code->lineCount() == 702,
                             OpenTimeoutMs);
    QVERIFY(code->allText().startsWith(QStringLiteral("#include <stdint.h>")));
    QCOMPARE(code->foldableCount(), 0);
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    code->setCursorLine(0);
    clearClipboard();
    QTest::keyClick(code, Qt::Key_C, Qt::ControlModifier);
    const QString declaration =
        QStringLiteral("typedef struct QDomNode QDomNode;");
    const QString linked = QStringLiteral(
        "extern int Bar_ctor() __asm__(\"_ZN3BarC1Ev\"); /* Bar::Bar() */");
    const QString globals =
        QStringLiteral("/* neverd.image: 0x20 */\nint64_t dso_handle = 0x20;\n"
                       "extern uint64_t qword_10; /* 0x10 */\n");
    QCOMPARE(clipboardText(), QStringLiteral("#include <stdint.h>\n") +
                                  declaration + QLatin1Char('\n') + linked +
                                  QLatin1Char('\n') + globals);
    QTest::keyClick(code, Qt::Key_Plus, Qt::KeypadModifier);
    QCOMPARE(code->lineCount(), 708);
    QTest::keyClick(code, Qt::Key_Minus, Qt::KeypadModifier);
    QCOMPARE(code->lineCount(), 702);
    QVERIFY(code->preludeFolded());

    // A type the prelude declares opens at its declaration, expanding the
    // prelude; C's own types are not declarations.
    QCOMPARE(code->declarationLine(QStringLiteral("QDomNode")),
             std::optional<int>(1));
    QVERIFY(!code->declarationLine(QStringLiteral("uint64_t")));
    QVERIFY(code->goToDeclaration(QStringLiteral("QDomNode")));
    QVERIFY(!code->preludeFolded());
    QCOMPARE(code->lineCount(), 708);
    // A global goes to its address, under whatever name C gives it there.
    QCOMPARE(code->objectAddress(QStringLiteral("dso_handle")),
             std::optional<Address>(0x20));
    QCOMPARE(code->objectAddress(QStringLiteral("qword_10")),
             std::optional<Address>(0x10));
    QVERIFY(!code->objectAddress(QStringLiteral("QDomNode")));
    QVERIFY(!code->objectAddress(QStringLiteral("Bar_ctor")));
    // A C++ function links by the mangled symbol its label names, which is
    // what navigation looks up.
    QCOMPARE(code->linkedSymbol(QStringLiteral("Bar_ctor")),
             std::optional<QString>(QStringLiteral("_ZN3BarC1Ev")));
    QVERIFY(!code->linkedSymbol(QStringLiteral("QDomNode")));
    QCOMPARE(code->currentToken(), QStringLiteral("QDomNode"));
    code->setPreludeFolded(true);
    QCOMPARE(code->lineCount(), 702);

    // A list copies its selected rows, by key or from the Edit menu.
    auto &model = functions->model();
    functions->table()->setFocus();
    QTRY_VERIFY(functions->table()->hasFocus());
    functions->table()->selectionModel()->select(
        QItemSelection(model.index(0, 0),
                       model.index(1, model.columnCount() - 1)),
        QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    clearClipboard();
    QTest::keyClick(functions->table(), Qt::Key_C, Qt::ControlModifier);
    const QString rows = clipboardText();
    QCOMPARE(rows.count(QLatin1Char('\n')), 1);
    QVERIFY2(rows.startsWith(QStringLiteral("function_0\t")), qPrintable(rows));
    QVERIFY2(rows.contains(QStringLiteral("\nfunction_1\t")), qPrintable(rows));
    clearClipboard();
    bench.action(ActionId::EditCopy)->trigger();
    QCOMPARE(clipboardText(), rows);

    // The graph of the current function.
    disassembly->navigate(Base + 0x140);
    QTRY_COMPARE(disassembly->currentItem(),
                 std::optional<Address>(Base + 0x140));
    bench.action(ActionId::ViewToggleGraph)->trigger();
    QVERIFY(disassembly->graphMode());
    QTRY_COMPARE_WITH_TIMEOUT(disassembly->graph()->nodes().size(),
                              qsizetype(2), OpenTimeoutMs);
    bench.action(ActionId::ViewToggleGraph)->trigger();
    QVERIFY(!disassembly->graphMode());

    // Unicode comments save atomically beside the binary.
    bench.session.setComment(Base + 0x140, QString::fromUtf8("中文 تعليق"));
    QTRY_VERIFY(bench.session.dirty());
    bench.session.save();
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(path + ".neverd/annotations.json"),
                             OpenTimeoutMs);
    QTRY_VERIFY(!bench.session.dirty());
    QVERIFY(QString::fromUtf8(readAll(path + ".neverd/annotations.json"))
                .contains(QString::fromUtf8("中文 تعليق")));

    // Renames reach the function window.
    bench.session.rename(Base + 0x140, QStringLiteral("renamed"));
    QTRY_COMPARE_WITH_TIMEOUT(
        functions->model().rowObject(20).value("name").toString(),
        QStringLiteral("renamed"), OpenTimeoutMs);
    QTRY_VERIFY(bench.session.canUndo());
    bench.session.undo();
    QTRY_COMPARE_WITH_TIMEOUT(
        functions->model().rowObject(20).value("name").toString(),
        QStringLiteral("function_20"), OpenTimeoutMs);

    // P starts a function inside another; the cursor stays on its
    // instruction under the new function's header.
    const Address loose = Base + 0x148;
    disassembly->navigate(loose);
    QTRY_COMPARE(disassembly->currentItem(), std::optional<Address>(loose));
    QTRY_VERIFY(bench.action(ActionId::EditCreateFunction)->isEnabled());
    bench.action(ActionId::EditCreateFunction)->trigger();
    const QString looseName = QStringLiteral("sub_FFFF800012340148");
    QTRY_COMPARE_WITH_TIMEOUT(
        functions->model().rowObject(21).value("name").toString(), looseName,
        OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(disassembly->currentFunction(),
                              std::optional<Address>(loose), OpenTimeoutMs);
    QCOMPARE(disassembly->currentItem(), std::optional<Address>(loose));
    QTRY_VERIFY(bench.action(ActionId::EditDeleteFunction)->isEnabled());
    QVERIFY(!bench.action(ActionId::EditCreateFunction)->isEnabled());
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(path + ".neverd/functions.json"),
                             OpenTimeoutMs);
    // Deleting it gives the instruction back to the function around it, and
    // undo brings the new function back.
    bench.action(ActionId::EditDeleteFunction)->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(
        functions->model().rowObject(21).value("name").toString(),
        QStringLiteral("function_21"), OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(disassembly->currentFunction(),
                              std::optional<Address>(Base + 0x140),
                              OpenTimeoutMs);
    bench.session.undo();
    QTRY_COMPARE_WITH_TIMEOUT(
        functions->model().rowObject(21).value("name").toString(), looseName,
        OpenTimeoutMs);

    // Alt+P opens IDA's Edit function dialog on the function the cursor is
    // in, with its name and bounds; what the user states there is an edit of
    // the history, kept beside the input.
    disassembly->navigate(Base + 0x140);
    QTRY_COMPARE_WITH_TIMEOUT(disassembly->currentFunction(),
                              std::optional<Address>(Base + 0x140),
                              OpenTimeoutMs);
    QTRY_VERIFY(bench.action(ActionId::EditFunction)->isEnabled());
    const auto statedRows = [&] {
      return QJsonDocument::fromJson(readAll(path + ".neverd/functions.json"))
          .array();
    };
    const auto statesNoReturn = [&] {
      for (const auto &row : statedRows())
        if (addressValue(row.toObject().value("addr")) == Base + 0x140)
          return row.toObject().value("noreturn").toBool(false);
      return false;
    };
    // Answers the dialog once it is active: \p check sees its fields, then
    // \p accept closes it with OK, else Cancel.
    const auto answerEditor =
        [&](std::function<void(FunctionEditDialog *)> check, bool accept) {
          auto *editor = new QTimer(&bench.session);
          connect(editor, &QTimer::timeout, editor, [editor, check, accept] {
            auto *dialog = qobject_cast<FunctionEditDialog *>(
                QApplication::activeModalWidget());
            if (!dialog || !dialog->isActiveWindow())
              return;
            editor->stop();
            editor->deleteLater();
            check(dialog);
            if (accept)
              QTest::mouseClick(
                  dialog->findChild<QPushButton *>(QStringLiteral("ok")),
                  Qt::LeftButton);
            else
              dialog->reject();
          });
          editor->start(10);
        };
    bool sawFunction = false;
    answerEditor(
        [&](FunctionEditDialog *dialog) {
          auto *name = dialog->findChild<QLineEdit *>(QStringLiteral("name"));
          auto *start = dialog->findChild<QLineEdit *>(QStringLiteral("start"));
          auto *noReturn =
              dialog->findChild<QCheckBox *>(QStringLiteral("noreturn"));
          sawFunction =
              name && name->text() == QStringLiteral("function_20") && start &&
              start->text().endsWith(QStringLiteral("FFFF800012340140")) &&
              noReturn && !noReturn->isChecked() && noReturn->isEnabled();
          if (noReturn)
            noReturn->setChecked(true);
        },
        true);
    disassembly->setFocus();
    QTRY_VERIFY(disassembly->hasFocus());
    QTest::keyClick(disassembly, Qt::Key_P, Qt::AltModifier);
    QTRY_VERIFY_WITH_TIMEOUT(sawFunction, OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(statesNoReturn(), OpenTimeoutMs);
    // Ctrl+E edits the function a row of the Functions window lists, as
    // IDA's list windows do, over the window's Ctrl+E (Jump to entry point).
    bool sawStated = false;
    answerEditor(
        [&](FunctionEditDialog *dialog) {
          auto *noReturn =
              dialog->findChild<QCheckBox *>(QStringLiteral("noreturn"));
          sawStated = noReturn && noReturn->isChecked();
        },
        false);
    // The closed dialog leaves no window active.
    bench.window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
    functions->table()->setFocus();
    QTRY_VERIFY(functions->table()->hasFocus());
    // The edit reloads the list; the row must be back before its key.
    QTRY_COMPARE_WITH_TIMEOUT(
        functions->model().rowObject(20).value("name").toString(),
        QStringLiteral("function_20"), OpenTimeoutMs);
    functions->table()->setCurrentIndex(functions->model().index(20, 0));
    QTest::keyClick(functions->table(), Qt::Key_E, Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(sawStated, OpenTimeoutMs);
    QCOMPARE(disassembly->currentFunction(),
             std::optional<Address>(Base + 0x140));
    // Undo takes the statement back.
    QTRY_VERIFY(bench.session.canUndo());
    bench.session.undo();
    QTRY_VERIFY_WITH_TIMEOUT(!statesNoReturn(), OpenTimeoutMs);

    // D makes the data under the cursor a value, the next size each time
    // (stderr's qword gives way to a byte, then a word); U shows its bytes as
    // bytes, and undo takes U back.  Each commits at once.
    const Address object = Base + 0x3200;
    const auto items = [&] {
      return QString::fromUtf8(readAll(path + ".neverd/items.json"));
    };
    disassembly->navigate(object);
    disassembly->focusContent();
    QTRY_COMPARE(disassembly->currentItem(), std::optional<Address>(object));
    QTRY_VERIFY(bench.action(ActionId::EditDefineData)->isEnabled());
    bench.action(ActionId::EditDefineData)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(items().contains(QLatin1String("\"byte\"")),
                             OpenTimeoutMs);
    bench.action(ActionId::EditDefineData)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(items().contains(QLatin1String("\"word\"")),
                             OpenTimeoutMs);
    bench.action(ActionId::EditUndefine)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(items().contains(QLatin1String("\"undefined\"")),
                             OpenTimeoutMs);
    bench.session.undo();
    QTRY_VERIFY_WITH_TIMEOUT(items().contains(QLatin1String("\"word\"")),
                             OpenTimeoutMs);

    // H shows the number of the operand under the cursor, or else the
    // line's last number, in decimal at once; _ changes its sign and # goes
    // back to the listing's number.  Each commits at once.
    const Address instruction = Base + 0x51;
    const auto operandFormat = [&] {
      const auto rows =
          QJsonDocument::fromJson(readAll(path + ".neverd/operands.json"))
              .array();
      for (const auto &row : rows)
        for (const auto &entry : row.toObject().value("operands").toArray())
          return entry.toObject();
      return QJsonObject();
    };
    const auto shown = [&](const char *operands) {
      return disassembly->listing()->currentLineText().contains(
          QLatin1String(operands));
    };
    disassembly->navigate(instruction);
    disassembly->focusContent();
    QTRY_COMPARE(disassembly->currentItem(),
                 std::optional<Address>(instruction));
    QTRY_VERIFY(shown("rsp, 20h"));
    QTRY_VERIFY(bench.action(ActionId::EditOperandDecimal)->isEnabled());
    bench.action(ActionId::EditOperandDecimal)->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(operandFormat().value("base").toString(),
                              QStringLiteral("decimal"), OpenTimeoutMs);
    QCOMPARE(operandFormat().value("operand").toInt(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(shown("rsp, 32"), OpenTimeoutMs);
    bench.action(ActionId::EditOperandNegate)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(operandFormat().value("negate").toBool(),
                             OpenTimeoutMs);
    bench.session.undo();
    QTRY_VERIFY_WITH_TIMEOUT(!operandFormat().value("negate").toBool(),
                             OpenTimeoutMs);
    QCOMPARE(operandFormat().value("base").toString(),
             QStringLiteral("decimal"));
    bench.action(ActionId::EditOperandNumber)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(operandFormat().isEmpty(), OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(shown("rsp, 20h"), OpenTimeoutMs);

    // A restarted worker reopens the file where the user was.  The worker
    // writes the sidecar before it answers, and an edit in flight asks to be
    // saved first.
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.dirty(), OpenTimeoutMs);
    const auto place = disassembly->currentItem();
    QVERIFY(place && *place != bench.session.entryAddress());
    bench.session.restart();
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.loaded(), OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(disassembly->currentItem(), place, OpenTimeoutMs);
    QVERIFY2(bench.session.lastError().isEmpty(),
             qPrintable(bench.session.lastError()));
  }

  void editFunctionRenamesAndStatesInTwoSteps() {
    // IDA's Edit function, offered by the disassembly's and the Functions
    // window's context menus.  The frame sizes and the flags NeverD does not
    // keep are shown disabled; a new name and the flags are two steps of the
    // history, undone and redone in turn, and a name the worker refuses
    // applies neither.
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("fixture.bin"));
    QVERIFY(!path.isEmpty());
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *disassembly = bench.window->disassembly();
    auto *functions = bench.functions();
    QTRY_COMPARE_WITH_TIMEOUT(functions->model().total(), 600, OpenTimeoutMs);
    const Address entry = Base + 0x140;
    const auto listedName = [&] {
      return functions->model().rowObject(20).value("name").toString();
    };
    QTRY_COMPARE_WITH_TIMEOUT(listedName(), QStringLiteral("function_20"),
                              OpenTimeoutMs);
    disassembly->navigate(entry);
    QTRY_COMPARE_WITH_TIMEOUT(disassembly->currentFunction(),
                              std::optional<Address>(entry), OpenTimeoutMs);
    QAction *edit = bench.action(ActionId::EditFunction);
    QTRY_VERIFY(edit->isEnabled());

    // The enabled entries of the context menu \p open shows, then closed.
    const auto offered = [&](const std::function<void()> &open) {
      QStringList texts;
      QTimer probe;
      connect(&probe, &QTimer::timeout, this, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
          return;
        probe.stop();
        for (const QAction *action : menu->actions())
          if (action->isEnabled() && !action->isSeparator())
            texts << action->text();
        menu->close();
      });
      probe.start(5);
      open();
      return texts;
    };
    QVERIFY(offered([&] {
              emit disassembly->contextMenuRequested(
                  disassembly->mapToGlobal(QPoint(40, 40)));
            }).contains(edit->text()));
    const QModelIndex row = functions->model().index(20, 0);
    functions->table()->scrollTo(row);
    QVERIFY(offered([&] {
              emit functions->table()->customContextMenuRequested(
                  functions->table()->visualRect(row).center());
            }).contains(edit->text()));

    const auto stated = [&] {
      for (const auto &row :
           QJsonDocument::fromJson(readAll(path + ".neverd/functions.json"))
               .array())
        if (addressValue(row.toObject().value("addr")) == entry)
          return row.toObject();
      return QJsonObject();
    };
    // Answers the dialog once it is active: \p check reads and sets its
    // fields, then OK closes it.
    const auto answerEditor =
        [&](std::function<void(FunctionEditDialog *)> check) {
          auto *editor = new QTimer(&bench.session);
          connect(editor, &QTimer::timeout, editor, [editor, check] {
            auto *dialog = qobject_cast<FunctionEditDialog *>(
                QApplication::activeModalWidget());
            if (!dialog || !dialog->isActiveWindow())
              return;
            editor->stop();
            editor->deleteLater();
            check(dialog);
            QTest::mouseClick(
                dialog->findChild<QPushButton *>(QStringLiteral("ok")),
                Qt::LeftButton);
          });
          editor->start(10);
        };
    const auto field = [](FunctionEditDialog *dialog, const char *name) {
      return dialog->findChild<QLineEdit *>(QLatin1String(name));
    };
    const auto flag = [](FunctionEditDialog *dialog, const char *name) {
      return dialog->findChild<QCheckBox *>(QLatin1String(name));
    };

    QStringList unmodeled;
    int shownOnly = 0;
    answerEditor([&](FunctionEditDialog *dialog) {
      for (const QCheckBox *box : dialog->findChildren<QCheckBox *>())
        if (!box->isEnabled())
          unmodeled << box->text();
      for (const QLineEdit *line : dialog->findChildren<QLineEdit *>())
        shownOnly += line->isReadOnly();
      field(dialog, "name")->setText(QStringLiteral("parse_header"));
      flag(dialog, "library")->setChecked(true);
      flag(dialog, "static")->setChecked(true);
    });
    edit->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(listedName(), QStringLiteral("parse_header"),
                              OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(stated().value("library").toBool() &&
                                 stated().value("static").toBool(),
                             OpenTimeoutMs);
    QCOMPARE(unmodeled, (QStringList{QStringLiteral("&Far function"),
                                     QStringLiteral("&BP based frame"),
                                     QStringLiteral("BP e&quals to SP"),
                                     QStringLiteral("Fuzzy SP"),
                                     QStringLiteral("Outlined code")}));
    // The bounds and the four frame sizes.
    QCOMPARE(shownOnly, 6);

    // Undo takes the flags back, then the name; redo makes them again.
    QTRY_VERIFY(bench.session.canUndo());
    bench.session.undo();
    QTRY_VERIFY_WITH_TIMEOUT(stated().isEmpty(), OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(listedName(), QStringLiteral("parse_header"),
                              OpenTimeoutMs);
    QTRY_VERIFY(bench.session.canUndo());
    bench.session.undo();
    QTRY_COMPARE_WITH_TIMEOUT(listedName(), QStringLiteral("function_20"),
                              OpenTimeoutMs);
    QTRY_VERIFY(bench.session.canRedo());
    bench.session.redo();
    QTRY_COMPARE_WITH_TIMEOUT(listedName(), QStringLiteral("parse_header"),
                              OpenTimeoutMs);
    QVERIFY(stated().isEmpty());
    QTRY_VERIFY(bench.session.canRedo());
    bench.session.redo();
    QTRY_VERIFY_WITH_TIMEOUT(stated().value("library").toBool(), OpenTimeoutMs);

    // A name the worker refuses, here one in an automatic form, is refused
    // with the flag.
    QSignalSpy messages(&bench.session, &Session::message);
    answerEditor([&](FunctionEditDialog *dialog) {
      field(dialog, "name")->setText(QStringLiteral("sub_10"));
      flag(dialog, "noreturn")->setChecked(true);
    });
    edit->trigger();
    const auto refused = [&] {
      for (const auto &arguments : messages)
        if (arguments.at(0).toString().contains(
                QLatin1String("is an automatic name")))
          return true;
      return false;
    };
    QTRY_VERIFY_WITH_TIMEOUT(refused(), OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(listedName(), QStringLiteral("parse_header"),
                              OpenTimeoutMs);
    QVERIFY(!stated().contains(QLatin1String("noreturn")));

    // Default takes a stated color away.
    bench.session.editFunction(entry, {{"color", "#20A0FF"}});
    QTRY_COMPARE_WITH_TIMEOUT(stated().value("color").toString(),
                              QStringLiteral("#20A0FF"), OpenTimeoutMs);
    QString shownColor;
    answerEditor([&](FunctionEditDialog *dialog) {
      auto *color = dialog->findChild<QPushButton *>(QStringLiteral("color"));
      shownColor = color->text();
      for (QAction *action : color->menu()->actions())
        if (action->text() == QStringLiteral("&Default"))
          action->trigger();
    });
    edit->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(!stated().contains(QLatin1String("color")),
                             OpenTimeoutMs);
    QCOMPARE(shownColor, QStringLiteral("#20A0FF"));
    QVERIFY(stated().value("library").toBool());
  }

  void sessionChangesAreExplicit() {
    QTemporaryDir directory;
    const auto first = writeFixture(directory, QStringLiteral("first.bin"));
    const auto second = writeFixture(directory, QStringLiteral("second.bin"));
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(first);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    session.setComment(Base, QStringLiteral("first revision"));
    session.setComment(Base, QStringLiteral("second revision"));
    session.save();
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(first + ".neverd/annotations.json"),
                             OpenTimeoutMs);
    QTRY_VERIFY(!session.dirty());
    QVERIFY(readAll(first + ".neverd/annotations.json")
                .contains("second revision"));

    // Opening another file with unsaved edits asks first.
    session.setComment(Base + 0x140, QStringLiteral("comment on A"));
    QTRY_VERIFY(session.dirty());
    QSignalSpy confirmation(&session, &Session::transitionRequested);
    session.open(second);
    QCOMPARE(confirmation.size(), 1);
    QCOMPARE(session.filePath(), first);
    session.resolveTransition(QStringLiteral("cancel"));
    QCOMPARE(session.filePath(), first);
    session.open(second);
    QCOMPARE(confirmation.size(), 2);
    session.resolveTransition(QStringLiteral("save"));
    QTRY_COMPARE_WITH_TIMEOUT(session.filePath(), second, OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QVERIFY(!session.dirty());
    QVERIFY(
        readAll(first + ".neverd/annotations.json").contains("comment on A"));

    // An interrupted external read gets a terminal reply.
    QSignalSpy replies(&session, &Session::externalResponse);
    session.externalQuery(QStringLiteral("external-restart"),
                          QStringLiteral("metadata"), {}, {});
    session.restart();
    QTRY_COMPARE(replies.size(), 1);
    QCOMPARE(replies.first().at(0).toString(),
             QStringLiteral("external-restart"));
    const auto status = replies.first().at(1).toJsonObject();
    QVERIFY2(status.value("status").toString() == QLatin1String("ok") ||
                 status.value("error").toObject().value("code").toString() ==
                     QLatin1String("worker_stopped"),
             QJsonDocument(status).toJson().constData());
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);

    // Quitting with unsaved edits saves first when asked to.
    session.setComment(Base, QStringLiteral("keep before quit"));
    QTRY_VERIFY(session.dirty());
    QVERIFY(!session.requestQuit());
    QSignalSpy approved(&session, &Session::quitApproved);
    session.resolveTransition(QStringLiteral("save"));
    QTRY_COMPARE_WITH_TIMEOUT(approved.size(), 1, OpenTimeoutMs);
    QVERIFY(!session.dirty());
    QVERIFY(readAll(second + ".neverd/annotations.json")
                .contains("keep before quit"));
  }

  void editsForAnOlderSessionAreRefused() {
    QTemporaryDir directory;
    const auto first = writeFixture(directory, QStringLiteral("first.bin"));
    const auto second = writeFixture(directory, QStringLiteral("second.bin"));
    const auto third = writeFixture(directory, QStringLiteral("third.bin"));
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(first);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    const quint64 oldEpoch = session.epoch();
    QSignalSpy confirmation(&session, &Session::transitionRequested);
    session.open(second);
    session.open(third);
    QTRY_COMPARE_WITH_TIMEOUT(session.filePath(), third, OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QCOMPARE(confirmation.size(), 0);
    QVERIFY(session.epoch() != oldEpoch);
    QSignalSpy messages(&session, &Session::message);
    session.setComment(Base, QStringLiteral("must not enter new project"),
                       oldEpoch);
    QVERIFY(!session.dirty());
    QVERIFY(!messages.isEmpty());
    QCOMPARE(messages.last().at(1).toInt(), 1);
  }

  void cancellingViewReadsStillCompletesExternalQueries() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("external.bin"));
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(path);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QObject view;
    bool viewReplied = false;
    session.read(QStringLiteral("decompile"),
                 {{"address", hexAddress(Base)}, {"representation", "low"}},
                 &view, [&](const QJsonObject &) { viewReplied = true; });
    QSignalSpy replies(&session, &Session::externalResponse);
    session.externalQuery(QStringLiteral("external-survives-cancel"),
                          QStringLiteral("metadata"), {}, {});
    session.cancelReads();
    QTRY_COMPARE_WITH_TIMEOUT(replies.size(), 1, OpenTimeoutMs);
    QCOMPARE(replies.first().first().toString(),
             QStringLiteral("external-survives-cancel"));
    QCOMPARE(replies.first().at(1).toJsonObject().value("status").toString(),
             QStringLiteral("ok"));
    QTest::qWait(200);
    QVERIFY(!viewReplied);
    replies.clear();
    session.externalQuery(QStringLiteral("exact-stale"),
                          QStringLiteral("metadata"), {},
                          QStringLiteral("invalid-revision"));
    QTRY_COMPARE(replies.size(), 1);
    QCOMPARE(replies.first()
                 .at(1)
                 .toJsonObject()
                 .value("error")
                 .toObject()
                 .value("code")
                 .toString(),
             QStringLiteral("stale_revision"));
  }

  void cancellingViewReadsPreservesAnExternalAnalysisSnapshot() {
    QTemporaryDir directory;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    QStringList diagnostics;
    connect(&session, &Session::message, this,
            [&](const QString &text, int) { diagnostics.append(text); });
    session.open(
        writeFixture(directory, QStringLiteral("pseudocode-parallel.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QObject view;
    // Hold the project dispatcher busy so what the replica's dispatcher asks
    // the owner (its kept read, the store's state, then the snapshot) remains
    // queued when Cancel is pressed, rather than relying on a timing race.
    session.queries().subscribe(
        {"decompile",
         {{"address", hexAddress(Base)}, {"representation", "source"}}},
        &view, [](const QJsonObject &) {});
    QTRY_VERIFY_WITH_TIMEOUT(
        diagnostics.join('\n').contains("fixture parallel decompile " +
                                        hexAddress(Base) + " started"),
        OpenTimeoutMs);
    QSignalSpy replies(&session, &Session::externalResponse);
    session.externalQuery(
        "external-analysis", "decompile",
        {{"address", hexAddress(Base + 32)}, {"representation", "source"}}, {});
    QTRY_VERIFY_WITH_TIMEOUT(session.queries().pendingReadCount() >= 2, 1000);
    session.cancelReads();
    QTRY_COMPARE_WITH_TIMEOUT(replies.size(), 1, OpenTimeoutMs);
    QCOMPARE(replies.front()[0].toString(),
             QStringLiteral("external-analysis"));
    QCOMPARE(replies.front()[1].toJsonObject().value("status").toString(),
             QStringLiteral("ok"));
  }

  void saveBeforeQuitRejectsALateEdit() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("transition.bin"));
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(path);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    session.setComment(Base, QStringLiteral("accepted before quit"));
    QTRY_VERIFY(session.dirty());
    QVERIFY(!session.requestQuit());
    QSignalSpy approved(&session, &Session::quitApproved);
    session.resolveTransition(QStringLiteral("save"));
    session.setComment(Base + 0x10,
                       QStringLiteral("late edit after save intent"));
    QTRY_COMPARE_WITH_TIMEOUT(approved.size(), 1, OpenTimeoutMs);
    QVERIFY(!session.dirty());
    const auto bytes = readAll(path + ".neverd/annotations.json");
    QVERIFY(bytes.contains("accepted before quit"));
    QVERIFY(!bytes.contains("late edit after save intent"));
  }

  void cDefinesInstructionsAndDatabaseKeepsThem_data() {
    QTest::addColumn<bool>("native");
    QTest::newRow("fixture") << false;
    if (!qEnvironmentVariable("NEVERD_CODE_NAV_WORKER").isEmpty() &&
        !qEnvironmentVariable("NEVERD_MAKE_CODE_FILE").isEmpty())
      QTest::newRow("native") << true;
  }

  void cDefinesInstructionsAndDatabaseKeepsThem() {
    QFETCH(bool, native);
    QTemporaryDir directory;
    const auto path = directory.filePath(QStringLiteral("make-code.bin"));
    const auto worker = native ? qEnvironmentVariable("NEVERD_CODE_NAV_WORKER")
                               : QString::fromLocal8Bit(TEST_WORKER);
    if (native)
      QVERIFY(QFile::copy(qEnvironmentVariable("NEVERD_MAKE_CODE_FILE"), path));
    else
      writeFixture(directory, QStringLiteral("make-code.bin"));
    const auto database = ProjectDatabase::pathFor(path);
    const Address entry = native ? Address(0x400078) : Base;
    const Address start = native ? entry + 6 : Base + 0x2700;
    {
      Workbench bench(worker);
      bench.window->openFile(path);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      bench.window->activateWindow();
      QVERIFY(QTest::qWaitForWindowActive(bench.window.get()));
      auto *view = bench.window->disassembly();
      view->navigate(start);
      view->focusContent();
      QTRY_COMPARE(view->currentItem(), std::optional<Address>(start));
      QTRY_VERIFY(view->listing()->hasFocus());
      QTRY_VERIFY(bench.action(ActionId::EditDefineCode)->isEnabled());
      QCOMPARE(bench.action(ActionId::EditDefineCode)->shortcut(),
               QKeySequence("C"));
      QTest::keyClick(view->listing(), Qt::Key_C);
      const auto rows = [&] {
        return QJsonDocument::fromJson(readAll(path + ".neverd/items.json"))
            .array();
      };
      QTRY_COMPARE_WITH_TIMEOUT(rows().size(), 3, OpenTimeoutMs);
      QTRY_VERIFY(view->listing()->currentLineText().contains("nop"));
      QCOMPARE(view->currentItem(), std::optional<Address>(start));
      QVERIFY(!view->currentFunction());
      QTRY_VERIFY(bench.session.canUndo());
      bench.session.undo();
      QTRY_VERIFY_WITH_TIMEOUT(rows().isEmpty(), OpenTimeoutMs);
      QTRY_VERIFY(view->listing()->currentLineText().contains("db"));
      QTRY_VERIFY(bench.session.canRedo());
      bench.session.redo();
      QTRY_COMPARE_WITH_TIMEOUT(rows().size(), 3, OpenTimeoutMs);
      view->navigate(start + 1);
      QTRY_COMPARE(view->currentItem(), std::optional<Address>(start + 1));
      QTRY_VERIFY(view->listing()->currentLineText().contains("add"));
      if (const auto capture =
              qEnvironmentVariable("NEVERD_CODE_NAV_CAPTURE_DIR");
          !capture.isEmpty()) {
        QDir().mkpath(capture);
        QVERIFY(bench.window->grab().save(
            capture +
            (native ? "/make-code-native.png" : "/make-code-fixture.png")));
      }
      QSignalSpy saved(&bench.session, &Session::databaseSaved);
      bench.session.packDatabase(database);
      QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, OpenTimeoutMs);
      QVERIFY(saved.first().first().toBool());
      // C is not consumed as a data definition in the source window.
      view->navigate(entry);
      QTRY_COMPARE(view->currentItem(), std::optional<Address>(entry));
      QTRY_COMPARE_WITH_TIMEOUT(view->currentFunction(),
                                std::optional<Address>(entry), OpenTimeoutMs);
      QTRY_VERIFY(bench.action(ActionId::ViewPseudocode)->isEnabled());
      bench.action(ActionId::ViewPseudocode)->trigger();
      auto *source = bench.codeView(QStringLiteral("source"));
      QVERIFY(source);
      QTRY_VERIFY(source->isVisible() && !source->text()->loading());
      source->text()->window()->activateWindow();
      QVERIFY(QTest::qWaitForWindowActive(source->text()->window()));
      source->text()->setFocus();
      QTRY_VERIFY(source->text()->hasFocus());
      QTRY_VERIFY(!bench.action(ActionId::EditDefineCode)->isEnabled());
    }
    {
      Workbench bench(worker);
      bench.window->openFile(database);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      auto *view = bench.window->disassembly();
      view->navigate(start + 1);
      QTRY_COMPARE(view->currentItem(), std::optional<Address>(start + 1));
      QTRY_VERIFY(view->listing()->currentLineText().contains("add"));
      QVERIFY(!view->currentFunction());
    }
  }

  /// The rows of the bookmarks window, which Jump to mark opens.
  static QStringList bookmarkTexts(Workbench &bench) {
    bench.action(ActionId::JumpMark)->trigger();
    for (auto *view : bench.window->findChildren<ChooserView *>())
      if (view->model().kind() == ChooserKind::Bookmarks) {
        QStringList texts;
        for (int row = 0; row < view->model().rowCount(); ++row)
          texts << view->model()
                       .data(view->model().index(row, 1), Qt::DisplayRole)
                       .toString();
        return texts;
      }
    return {};
  }

  /// Mark the current position as \p text, as Mark position does.
  bool markPosition(Workbench &bench, const QString &text) {
    QTimer answer;
    bool accepted = false;
    connect(&answer, &QTimer::timeout, &answer, [&] {
      if (auto *dialog = visibleDialog("bookmarkDialog")) {
        auto *field = dialog->findChild<QLineEdit *>("bookmarkDescription");
        if (!field) {
          dialog->reject();
          return;
        }
        field->setText(text);
        accepted = true;
        dialog->accept();
      }
    });
    answer.start(5);
    if (!QTest::qWaitFor(
            [&] { return bench.action(ActionId::EditBookmark)->isEnabled(); },
            OpenTimeoutMs))
      return false;
    bench.action(ActionId::EditBookmark)->trigger();
    return QTest::qWaitFor([&] { return accepted; }, OpenTimeoutMs);
  }

  QString commentAt(Workbench &bench, Address address) {
    QString comment;
    bool read = false;
    bench.session.read(QStringLiteral("resolve"),
                       {{"query", hexAddress(address)}}, &bench.session,
                       [&](const QJsonObject &payload) {
                         comment = payload.value("comment").toString();
                         read = true;
                       });
    if (!QTest::qWaitFor([&] { return read; }, OpenTimeoutMs))
      return QStringLiteral("(no reply)");
    return comment;
  }

  void calculatorKeepsTheExpressionAndCopiesOneValue() {
    Workbench bench;
    const auto evaluate = [&](const QString &text) {
      bench.action(ActionId::ViewCalculator)->trigger();
      auto *input =
          qobject_cast<QInputDialog *>(visibleDialog("calculatorDialog"));
      QVERIFY(input);
      auto *edit = input->findChild<QLineEdit *>("calculatorInput");
      QVERIFY(edit && edit->isClearButtonEnabled());
      edit->setText(text);
      input->accept();
    };
    const auto expression = QStringLiteral("0xFFFFFFFFFFFFFFFF");
    evaluate(expression);
    QTRY_VERIFY(visibleDialog("calculatorResultDialog"));
    auto *dialog = visibleDialog("calculatorResultDialog");
    QVERIFY(!dialog->isModal());
    auto *formula = dialog->findChild<QLabel *>("calculatorExpression");
    QVERIFY(formula);
    QCOMPARE(formula->accessibleName(), expression);
    auto *feedback = dialog->findChild<QLabel *>("calculatorFeedback");
    QVERIFY(feedback && feedback->text().isEmpty());
    const auto maximum = std::numeric_limits<quint64>::max();
    int right = -1;
    const auto check = [&](const QString &id, const QString &value) {
      auto *label = dialog->findChild<QLabel *>("calculatorValue" + id);
      auto *copy = dialog->findChild<QToolButton *>("calculatorCopy" + id);
      QVERIFY(label && copy && !copy->accessibleName().isEmpty());
      QCOMPARE(label->text(), value);
      if (right < 0)
        right = label->geometry().right();
      QCOMPARE(label->geometry().right(), right);
      QVERIFY(!copy->geometry().intersects(label->geometry()));
      QTest::keyClick(copy, Qt::Key_Space);
      QCOMPARE(clipboardText(), value);
      QVERIFY(feedback->accessibleName().contains(value));
      QVERIFY(dialog->isVisible());
    };
    check("Hex", "FFFFFFFFFFFFFFFFh");
    check("Decimal", QString::number(maximum));
    check("Octal", QString::number(maximum, 8));
    check("Signed", "-1");
    auto *output = bench.window->findChild<OutputWindow *>();
    QVERIFY(output);
    QTRY_VERIFY(output->findChild<QPlainTextEdit *>()->toPlainText().contains(
        "Decimal: 18446744073709551615"));
    dialog->reject();

    evaluate("1 / 0");
    QTRY_VERIFY(visibleDialog("calculatorResultDialog"));
    dialog = visibleDialog("calculatorResultDialog");
    auto *error = dialog->findChild<QLabel *>("calculatorError");
    QVERIFY(error && !error->text().isEmpty());
    QCOMPARE(error->textFormat(), Qt::PlainText);
    QVERIFY(!dialog->findChild<QToolButton *>("calculatorCopyHex"));
    dialog->reject();
  }

  void emptyBookmarksOfferTheMarkCommandAndKeepTheName() {
    QTemporaryDir directory;
    Workbench bench;
    LoadDialogAcceptor loads;
    bench.window->openFile(writeFixture(directory, "bookmark.bin"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    auto *view = bench.window->disassembly();
    QTRY_VERIFY(view->currentItem());
    const auto here = displayAddress(*view->currentItem());
    bench.action(ActionId::ViewBookmarks)->trigger();
    QTRY_VERIFY(bench.window->findChild<QToolButton *>("bookmarkFirst"));
    auto *button = bench.window->findChild<QToolButton *>("bookmarkFirst");
    QTRY_VERIFY(button->isVisible() && button->isEnabled());
    auto *mark = bench.action(ActionId::EditBookmark);
    QCOMPARE(button->defaultAction(), mark);
    QVERIFY(!button->accessibleName().isEmpty());
    QVERIFY(button->text().contains(
        mark->shortcut().toString(QKeySequence::NativeText)));
    const QString description = QStringLiteral("Entry & <start>");
    for (const bool rename : {false, true}) {
      bool inspected = false;
      QTimer lifetime;
      QTimer::singleShot(0, &lifetime, [&] {
        auto *dialog = visibleDialog("bookmarkDialog");
        QVERIFY(dialog);
        auto close = qScopeGuard([&] { dialog->reject(); });
        auto *label = dialog->findChild<QLabel *>("bookmarkAddress");
        auto *field = dialog->findChild<QLineEdit *>("bookmarkDescription");
        QVERIFY(label && field);
        QCOMPARE(label->text(), here);
        QCOMPARE(field->selectedText(), rename ? description : here);
        field->setText(rename ? QStringLiteral("Discarded") : description);
        inspected = true;
        if (!rename) {
          close.dismiss();
          dialog->accept();
        }
      });
      if (rename)
        mark->trigger();
      else
        QTest::keyClick(button, Qt::Key_Space);
      QVERIFY(inspected);
      QVERIFY(!button->isVisible());
      QCOMPARE(bookmarkTexts(bench), QStringList{description});
    }
  }

  void projectFilesTravelWithTheBinary() {
    // Saving keeps a binary's project in JSON files beside it and writes no
    // database: a copy of the binary with the shared files, as a git clone
    // has, opens the same analysis.  Where the user was is the user's own,
    // in a file a repository ignores.
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("shared.bin"));
    {
      Workbench bench;
      bench.window->openFile(path);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      auto *view = bench.window->disassembly();
      view->navigate(Base + 0x140);
      QTRY_COMPARE(view->currentItem(), std::optional<Address>(Base + 0x140));
      QVERIFY(markPosition(bench, QString::fromUtf8("共享标记")));
      QCOMPARE(bookmarkTexts(bench),
               QStringList{QString::fromUtf8("共享标记")});
      // The file the command line's bookmarks command keeps too.
      const auto bookmarks = readAll(path + ".neverd/bookmarks.json");
      QVERIFY2(bookmarks.startsWith("[\n  {\n    \"addr\": \"" +
                                    hexAddress(Base + 0x140).toUtf8() +
                                    "\",\n    \"name\": \""),
               bookmarks.constData());
      QVERIFY(bookmarks.contains(QString::fromUtf8("共享标记").toUtf8()));
      QVERIFY(!bench.action(ActionId::FileSave)->isEnabled());
      bench.session.setComment(Base + 0x140, QStringLiteral("shared comment"));
      QTRY_VERIFY(bench.session.dirty());
      // Command availability is refreshed on the next event turn.
      QTRY_VERIFY(bench.action(ActionId::FileSave)->isEnabled());
      bench.session.save();
      QTRY_VERIFY_WITH_TIMEOUT(!bench.session.dirty(), OpenTimeoutMs);
      QTRY_VERIFY(!bench.action(ActionId::FileSave)->isEnabled());
      QVERIFY(readAll(path + ".neverd/annotations.json")
                  .startsWith("[\n  {\n    \"addr\": "));
      QVERIFY(bench.window->close());
    }
    QVERIFY(QDir(directory.path())
                .entryList({QStringLiteral("*.nddb")}, QDir::Files)
                .isEmpty());
    const auto workbench =
        QJsonDocument::fromJson(readAll(path + ".neverd/local/workbench.json"))
            .object();
    QCOMPARE(workbench.value("location").toObject().value("address").toString(),
             hexAddress(Base + 0x140));

    // The project is one folder beside the binary.  It keeps each user's
    // own files in local/, which its own .gitignore leaves out, and asks
    // git to merge the rest row by row.
    const QDir project(path + ".neverd");
    QVERIFY(readAll(project.filePath(QStringLiteral(".gitignore")))
                .contains("/local/"));
    QVERIFY(readAll(project.filePath(QStringLiteral(".gitattributes")))
                .contains("*.json merge=neverd"));
    QVERIFY(QFileInfo(project.filePath(QStringLiteral("local"))).isDir());
    QVERIFY(QDir(directory.path())
                .entryList({QStringLiteral("shared.bin.neverd-*")}, QDir::Files)
                .isEmpty());

    // The clone: the binary and the project folder as git carries it,
    // without local/.
    QTemporaryDir clone;
    const auto copy = clone.filePath(QStringLiteral("shared.bin"));
    QVERIFY(QFile::copy(path, copy));
    QVERIFY(QDir().mkpath(copy + ".neverd"));
    for (const auto &name :
         project.entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot))
      QVERIFY(QFile::copy(project.filePath(name),
                          QDir(copy + ".neverd").filePath(name)));
    {
      Workbench bench;
      bench.window->openFile(copy);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      QCOMPARE(commentAt(bench, Base + 0x140),
               QStringLiteral("shared comment"));
      QCOMPARE(bookmarkTexts(bench),
               QStringList{QString::fromUtf8("共享标记")});
      QVERIFY(!bench.session.dirty());
      QVERIFY(bench.window->close());
    }
    // With the user's own workbench file, the place comes back too.
    QFile::remove(copy + ".neverd/local/workbench.json");
    QVERIFY(QFile::copy(path + ".neverd/local/workbench.json",
                        copy + ".neverd/local/workbench.json"));
    Workbench bench;
    bench.window->openFile(copy);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QTRY_COMPARE_WITH_TIMEOUT(bench.window->disassembly()->currentItem(),
                              std::optional<Address>(Base + 0x140),
                              OpenTimeoutMs);
  }

  void anOpenedDatabaseSavesBackAndAsksBeforeLosingEdits() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("packed.bin"));
    const auto database = directory.filePath(QStringLiteral("team.nddb"));
    {
      Workbench bench;
      bench.window->openFile(path);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      QVERIFY(bench.action(ActionId::FilePackDatabase)->isEnabled());
      QSignalSpy saved(&bench.session, &Session::databaseSaved);
      bench.session.packDatabase(database);
      QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, OpenTimeoutMs);
      QVERIFY(saved.first().first().toBool());
    }
    const auto databaseRenames = [&] {
      QString error;
      const auto contents = ProjectDatabase::read(database, &error);
      return contents ? contents->sidecars.value(
                            QStringLiteral(".neverd-renames.json"))
                      : QByteArray();
    };
    Workbench bench;
    bench.window->openFile(database);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(bench.session.openedFromDatabase());
    // Opening it changes nothing that needs saving.
    QVERIFY(!bench.session.dirty());
    QVERIFY(!bench.action(ActionId::FileSave)->isEnabled());
    // An edit is kept beside the unpacked copy at once, and the database
    // lacks it until Save writes it back.
    bench.session.rename(Base + 0x140, QStringLiteral("first_name"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.databaseOutOfDate(), OpenTimeoutMs);
    QVERIFY(bench.session.dirty());
    QVERIFY(bench.action(ActionId::FileSave)->isEnabled());
    QVERIFY(!databaseRenames().contains("first_name"));
    QSignalSpy saved(&bench.session, &Session::databaseSaved);
    bench.session.save();
    QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, OpenTimeoutMs);
    QVERIFY(saved.first().first().toBool());
    QTRY_VERIFY(!bench.session.dirty());
    QVERIFY(databaseRenames().contains("first_name"));
    QVERIFY(!QFileInfo::exists(ProjectDatabase::pathFor(path)));

    // Quitting asks before such an edit is lost; discarding it leaves the
    // database as it was.
    bench.session.rename(Base + 0x140, QStringLiteral("second_name"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.databaseOutOfDate(), OpenTimeoutMs);
    QString question;
    QTimer answer;
    connect(&answer, &QTimer::timeout, &answer, [&] {
      if (auto *box =
              qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
        question = box->text();
        box->button(QMessageBox::Discard)->click();
      }
    });
    answer.start(5);
    QSignalSpy approved(&bench.session, &Session::quitApproved);
    QVERIFY(!bench.session.requestQuit());
    QTRY_COMPARE_WITH_TIMEOUT(approved.size(), 1, OpenTimeoutMs);
    answer.stop();
    QVERIFY2(question.contains(QStringLiteral("team.nddb")),
             qPrintable(question));
    QVERIFY(databaseRenames().contains("first_name"));
    QVERIFY(!databaseRenames().contains("second_name"));
  }

  void projectIoDoesNotBlockOpeningOrAcceptAnOldSnapshot() {
    QTemporaryDir directory;
    const auto first = writeFixture(directory, QStringLiteral("first.bin"));
    const auto second = writeFixture(directory, QStringLiteral("second.bin"));
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    auto *watcher = SessionTestAccess::projectWatcher(session);
    const auto entered = std::make_shared<QSemaphore>();
    const auto released = std::make_shared<QSemaphore>();
    const auto releaseOnFailure = qScopeGuard([&] { released->release(); });
    QMetaObject::invokeMethod(
        watcher,
        [entered, released] {
          entered->release();
          released->acquire();
        },
        Qt::QueuedConnection);
    QTRY_VERIFY(entered->available() != 0);

    // Native watch registration or a sidecar read can wait for an OS dialog.
    // Both opens and UI events must proceed while that I/O is still blocked.
    session.open(first);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    session.saveBookmarks({QJsonObject{
        {"addr", hexAddress(Base)}, {"name", "old project"}, {"note", ""}}});
    session.syncProject();
    QSignalSpy changed(&session, &Session::projectFileChanged);
    session.open(second);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded() && session.filePath() == second,
                             OpenTimeoutMs);
    QVERIFY(SessionTestAccess::projectFiles(session).isEmpty());
    bool ticked = false;
    QTimer::singleShot(0, &session, [&] { ticked = true; });
    QTRY_VERIFY(ticked);
    released->release();
    QTRY_VERIFY(!SessionTestAccess::projectFiles(session).isEmpty());
    QVERIFY(SessionTestAccess::projectFiles(session)
                .value(QLatin1String(ProjectDatabase::BookmarksSuffix))
                .isEmpty());
    QCOMPARE(changed.size(), 0);
  }

  void closingASessionDoesNotJoinBlockedProjectIo() {
    auto session =
        std::make_unique<Session>(QString::fromLocal8Bit(TEST_WORKER));
    QPointer<ProjectFileWatcher> watcher =
        SessionTestAccess::projectWatcher(*session);
    const auto entered = std::make_shared<QSemaphore>();
    const auto released = std::make_shared<QSemaphore>();
    const auto releaseOnFailure = qScopeGuard([&] { released->release(); });
    QMetaObject::invokeMethod(
        watcher,
        [entered, released] {
          entered->release();
          released->acquire();
        },
        Qt::QueuedConnection);
    QTRY_VERIFY(entered->available() != 0);
    session.reset();
    QVERIFY(watcher);
    released->release();
    QTRY_VERIFY(watcher.isNull());
  }

  void projectFilesChangedOnDiskAreTaken() {
    // git pull, another tool or an AI agent changes the project's files
    // while the project is open: the workbench takes them as they are, and
    // a comment not saved yet stays on top of them.
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("pulled.bin"));
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    // An edit of our own leaves the undo history that a pull overtakes.
    bench.session.rename(Base + 0x140, QStringLiteral("ours"));
    QTRY_VERIFY_WITH_TIMEOUT(
        readAll(path + ".neverd/renames.json").contains("\"ours\""),
        OpenTimeoutMs);
    bench.session.setComment(Base, QStringLiteral("staged here"));
    QTRY_VERIFY(bench.session.dirty());

    // A teammate's rename and comment arrive, and a bookmark.
    const auto replace = [](const QString &file, const QByteArray &text) {
      QSaveFile out(file);
      return out.open(QIODevice::WriteOnly) && out.write(text) == text.size() &&
             out.commit();
    };
    const auto rows = [](const QJsonObject &row) {
      return QJsonDocument(QJsonArray{row}).toJson();
    };
    const QString at = hexAddress(Base + 0x140);
    QVERIFY(replace(path + ".neverd/renames.json",
                    rows({{"addr", at},
                          {"original", "function_20"},
                          {"renamed", "theirs"}})));
    QVERIFY(replace(path + ".neverd/annotations.json",
                    rows({{"addr", at}, {"text", "their note"}})));
    QVERIFY(
        replace(path + ".neverd/bookmarks.json",
                rows({{"addr", at}, {"name", "their mark"}, {"note", ""}})));
    const auto resolved = [&](Address address) {
      QJsonObject result;
      bool read = false;
      bench.session.read(QStringLiteral("resolve"),
                         {{"query", hexAddress(address)}}, &bench.session,
                         [&](const QJsonObject &payload) {
                           result = payload;
                           read = true;
                         });
      QTest::qWaitFor([&] { return read; }, OpenTimeoutMs);
      return result;
    };
    QTRY_COMPARE_WITH_TIMEOUT(
        resolved(Base + 0x140).value("comment").toString(),
        QStringLiteral("their note"), OpenTimeoutMs);
    QCOMPARE(resolved(Base).value("comment").toString(),
             QStringLiteral("staged here"));
    QVERIFY(bench.session.dirty());
    QTRY_COMPARE(bookmarkTexts(bench),
                 QStringList{QStringLiteral("their mark")});
    auto *log = bench.window->findChild<OutputWindow *>()
                    ->findChild<QPlainTextEdit *>();
    QVERIFY(log);
    QTRY_VERIFY(log->toPlainText().contains(
        QStringLiteral("changed on disk and were loaded")));

    // Edits go on from the files as they are now, and saving keeps both.
    bench.session.save();
    QTRY_VERIFY_WITH_TIMEOUT(!bench.session.dirty(), OpenTimeoutMs);
    const auto notes = readAll(path + ".neverd/annotations.json");
    QVERIFY2(notes.contains("their note") && notes.contains("staged here"),
             notes.constData());
    bench.session.rename(Base + 0x140, QStringLiteral("after_pull"));
    QTRY_VERIFY_WITH_TIMEOUT(
        readAll(path + ".neverd/renames.json").contains("after_pull"),
        OpenTimeoutMs);
    QVERIFY2(bench.session.lastError().isEmpty(),
             qPrintable(bench.session.lastError()));
  }

  void filesBesideTheBinaryMoveIntoItsProjectFolder() {
    // An older NeverD kept the project as files beside the binary: opening
    // it moves them into the binary's project folder, and they read as
    // before.
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("older.bin"));
    const auto rows = [](const QJsonObject &row) {
      return QJsonDocument(QJsonArray{row}).toJson();
    };
    const QString at = hexAddress(Base + 0x140);
    const auto write = [](const QString &file, const QByteArray &text) {
      QFile out(file);
      return out.open(QIODevice::WriteOnly) && out.write(text) == text.size();
    };
    QVERIFY(write(path + ".neverd-annotations.json",
                  rows({{"addr", at}, {"text", "older note"}})));
    QVERIFY(write(path + ".neverd-bookmarks.json",
                  rows({{"addr", at}, {"name", "older mark"}, {"note", ""}})));
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QVERIFY(!QFileInfo::exists(path + ".neverd-annotations.json"));
    QVERIFY(!QFileInfo::exists(path + ".neverd-bookmarks.json"));
    QVERIFY(readAll(path + ".neverd/annotations.json").contains("older note"));
    QCOMPARE(commentAt(bench, Base + 0x140), QStringLiteral("older note"));
    QCOMPARE(bookmarkTexts(bench), QStringList{QStringLiteral("older mark")});
  }

  void bookmarksFromBeforeProjectsKeptThemStillShow() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("legacy.bin"));
    // A database from before keeps its bookmarks and debug file choices in
    // its state alone.
    const auto database = directory.filePath(QStringLiteral("legacy.nddb"));
    QCOMPARE(ProjectDatabase::save(
                 database, path,
                 {{QStringLiteral("bookmarks"),
                   QJsonDocument(QJsonArray{QJsonObject{
                                     {"address", hexAddress(Base + 0x140)},
                                     {"text", "from the database"}}})
                       .toJson(QJsonDocument::Compact)},
                  {QStringLiteral("dwarf-input.json"), R"({"mode":"none"})"}}),
             QString());
    {
      Workbench bench;
      bench.window->openFile(database);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      QCOMPARE(bookmarkTexts(bench),
               QStringList{QStringLiteral("from the database")});
      // Its choices now have a file beside the unpacked copy too, which the
      // database lacks without anything to save: opening changed nothing.
      QCOMPARE(QJsonDocument::fromJson(
                   readAll(bench.session.filePath() + ".neverd/debug.json"))
                   .object()
                   .value("dwarf")
                   .toObject()
                   .value("mode")
                   .toString(),
               QStringLiteral("none"));
      QVERIFY(!bench.session.dirty());
    }
    // This machine's settings kept a binary's bookmarks.
    QSettings().setValue(
        QStringLiteral("bookmarks/") +
            QString::fromLatin1(QCryptographicHash::hash(
                                    path.toUtf8(), QCryptographicHash::Sha1)
                                    .toHex()),
        QVariantList{QVariantMap{{"address", hexAddress(Base)},
                                 {"text", "from the settings"}}});
    Workbench bench;
    bench.window->openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
    QCOMPARE(bookmarkTexts(bench),
             QStringList{QStringLiteral("from the settings")});
    QVERIFY(!QFileInfo::exists(path + ".neverd/bookmarks.json"));
    // The next mark keeps them all with the project.
    auto *view = bench.window->disassembly();
    view->navigate(Base + 0x140);
    view->focusContent();
    QTRY_COMPARE(view->currentItem(), std::optional<Address>(Base + 0x140));
    QVERIFY(markPosition(bench, QStringLiteral("made now")));
    const auto rows =
        QJsonDocument::fromJson(readAll(path + ".neverd/bookmarks.json"))
            .array();
    QCOMPARE(rows.size(), 2);
    QCOMPARE(rows.at(0).toObject().value("name").toString(),
             QStringLiteral("from the settings"));
    QCOMPARE(rows.at(1).toObject().value("name").toString(),
             QStringLiteral("made now"));
    // Marking a marked address again renames its bookmark.
    QVERIFY(markPosition(bench, QStringLiteral("renamed mark")));
    QCOMPARE(bookmarkTexts(bench),
             (QStringList{QStringLiteral("from the settings"),
                          QStringLiteral("renamed mark")}));
  }

  void generatedViewsStayClosedAfterReopening_data() {
    QTest::addColumn<QString>("representation");
    QTest::addColumn<int>("action");
    QTest::addColumn<bool>("floating");
    for (const auto &[name, command] :
         {std::pair{"source", ActionId::ViewPseudocode},
          std::pair{"llvmc", ActionId::ViewLLVMC},
          std::pair{"low", ActionId::ViewLowIR},
          std::pair{"med", ActionId::ViewMedIR},
          std::pair{"high", ActionId::ViewHighIR},
          std::pair{"llvm", ActionId::ViewLLVMIR}})
      for (const bool floating : {false, true})
        QTest::newRow((QByteArray(name) + (floating ? "-floating" : "-docked"))
                          .constData())
            << QString::fromLatin1(name) << int(command) << floating;
  }

  void generatedViewsStayClosedAfterReopening() {
    QFETCH(QString, representation);
    QFETCH(int, action);
    QFETCH(bool, floating);
    QTemporaryDir directory;
    LoadDialogAcceptor loads;
    const auto path = writeFixture(directory, "restore-generated.bin");
    const auto database = directory.filePath("generated.nddb");
    const auto layout = directory.filePath("desktop.json");
    const auto command = ActionId(action);
    const Address function = Base + 0x140;
    const auto viewsClosed = [] {
      // Floating docks need not be QObject children of the main window.
      int count = 0;
      for (auto *widget : QApplication::allWidgets())
        if (auto *view = qobject_cast<CodeView *>(widget)) {
          ++count;
          if (view->isVisible() || view->text()->function() ||
              view->text()->loading())
            return false;
        }
      return count == 3;
    };
    {
      Workbench bench;
      bench.window->setLayoutPath(layout);
      bench.window->openFile(path);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      bench.window->disassembly()->navigate(function);
      QTRY_COMPARE(bench.window->disassembly()->currentFunction(),
                   std::optional<Address>(function));
      QTRY_VERIFY(ListingViewTestAccess::settled(
          *bench.window->disassembly()->listing()));
      bench.action(command)->trigger();
      auto *view = bench.codeView(representation);
      QVERIFY(view);
      QTRY_VERIFY(!view->text()->loading() &&
                  !view->text()->allText().isEmpty());
      auto *dock = bench.dockFor(view);
      QVERIFY(dock);
      if (floating)
        dock->setFloating(true);
      QTRY_VERIFY(view->isVisible());
      // Save more than the old fixed pair, including independent documents
      // with the same representation. The factory must restore all their IDs.
      for (int i = 0; i < 2; ++i) {
        auto *assembly = bench.window->disassembly();
        QVERIFY(activateTestWindow(assembly->window()));
        assembly->focusContent();
        bench.action(command)->trigger();
      }
      QSignalSpy saved(&bench.session, &Session::databaseSaved);
      bench.session.packDatabase(database);
      QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, OpenTimeoutMs);
      QVERIFY(saved.first().first().toBool());
      QVERIFY(bench.window->close());
    }
    QVERIFY(QFileInfo::exists(layout));
    {
      // Restart without a file first, then restore the binary's own desktop.
      Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
      bench.window->setLayoutPath(layout);
      bench.window->initializeLayout();
      bench.window->show();
      QTRY_VERIFY(viewsClosed());
      bench.action(ActionId::WindowsLoadDesktop)->trigger();
      QTRY_VERIFY(viewsClosed());
      bench.window->openFile(path);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      QTRY_VERIFY(viewsClosed());
      QTRY_VERIFY(ListingViewTestAccess::settled(
          *bench.window->disassembly()->listing()));
      bench.action(command)->trigger();
      auto *view = bench.codeView(representation);
      QVERIFY(view);
      QTRY_VERIFY(view->isVisible() && !view->text()->loading() &&
                  !view->text()->allText().isEmpty());
      QCOMPARE(view->text()->function(), std::optional<Address>(function));
      const auto generated = view->text()->allText();
      bench.action(ActionId::WindowsLoadDesktop)->trigger();
      QTRY_VERIFY(view->isVisible());
      QCOMPARE(view->text()->allText(), generated);
      // Switching projects also closes the old generated view.
      const auto other = writeFixture(directory, "next-generated.bin");
      bench.window->openFile(other);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded() &&
                                   bench.session.filePath() == other,
                               OpenTimeoutMs);
      QTRY_VERIFY(viewsClosed());
    }
    {
      // A packed database can restore a different desktop after startup.
      Workbench bench;
      bench.window->openFile(database);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      QTRY_VERIFY(viewsClosed());
      QTRY_VERIFY(ListingViewTestAccess::settled(
          *bench.window->disassembly()->listing()));
      bench.action(command)->trigger();
      auto *view = bench.codeView(representation);
      QVERIFY(view);
      QTRY_VERIFY(view->isVisible() && !view->text()->loading() &&
                  !view->text()->allText().isEmpty());
      QCOMPARE(view->text()->function(), std::optional<Address>(function));
      bench.session.closeFile();
      QTRY_VERIFY(!bench.session.loaded());
      QTRY_VERIFY(viewsClosed());
    }
  }

  void searchResultsStayClosedAfterReopening_data() {
    QTest::addColumn<bool>("floating");
    QTest::newRow("docked") << false;
    QTest::newRow("floating") << true;
  }

  void searchResultsStayClosedAfterReopening() {
    QFETCH(bool, floating);
    QTemporaryDir directory;
    LoadDialogAcceptor loads;
    const auto path = writeFixture(directory, "restore-search.bin");
    const auto layout = directory.filePath("desktop.json");
    const auto results = []() -> ChooserView * {
      for (auto *widget : QApplication::allWidgets())
        if (auto *view = qobject_cast<ChooserView *>(widget);
            view && view->model().kind() == ChooserKind::SearchResults)
          return view;
      return nullptr;
    };
    const auto search = [&](Workbench &bench) {
      QTimer input;
      connect(&input, &QTimer::timeout, &input, [] {
        if (auto *dialog = qobject_cast<QInputDialog *>(
                QApplication::activeModalWidget())) {
          dialog->setTextValue(QStringLiteral("string 7"));
          dialog->accept();
        }
      });
      input.start(10);
      bench.action(ActionId::SearchText)->trigger();
      QTRY_VERIFY(results() && results()->model().total() > 0);
      QTRY_VERIFY(results()->isVisible());
    };
    {
      Workbench bench;
      bench.window->setLayoutPath(layout);
      bench.window->openFile(path);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      search(bench);
      QVERIFY(results());
      auto *dock = bench.dockFor(results());
      QVERIFY(dock);
      if (floating)
        dock->setFloating(true);
      bench.action(ActionId::WindowsSaveDesktop)->trigger();
      const int count = results()->model().total();
      bench.action(ActionId::WindowsLoadDesktop)->trigger();
      QTRY_VERIFY(results()->isVisible());
      QCOMPARE(results()->model().total(), count);
      QVERIFY(bench.window->close());
    }
    {
      Workbench bench(QString::fromLocal8Bit(TEST_WORKER), false);
      bench.window->setLayoutPath(layout);
      bench.window->initializeLayout();
      bench.window->show();
      QVERIFY(results());
      QTRY_VERIFY(!results()->isVisible());
      bench.action(ActionId::WindowsLoadDesktop)->trigger();
      QTRY_VERIFY(!results()->isVisible());
      bench.window->openFile(path);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      QTRY_VERIFY(!results()->isVisible());
      QCOMPARE(results()->model().total(), 0);
      search(bench);
      bench.session.closeFile();
      QTRY_VERIFY(!bench.session.loaded());
      QTRY_VERIFY(!results()->isVisible());
      QCOMPARE(results()->model().total(), 0);
    }
  }

  void databaseCarriesTheProject() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("project.bin"));
    const auto database = ProjectDatabase::pathFor(path);
    {
      Workbench bench;
      bench.window->openFile(path);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      bench.window->disassembly()->navigate(Base + 0x140);
      QTRY_COMPARE(bench.window->disassembly()->currentItem(),
                   std::optional<Address>(Base + 0x140));
      bench.action(ActionId::ViewPseudocode)->trigger();
      auto *view = bench.codeView(QStringLiteral("source"));
      QVERIFY(view);
      QTRY_VERIFY(view->isVisible() && !view->text()->loading());
      bench.session.setComment(Base + 0x140, QStringLiteral("packed comment"));
      QTRY_VERIFY(bench.session.dirty());
      // Packing commits the staged comment first.
      QSignalSpy saved(&bench.session, &Session::databaseSaved);
      bench.session.packDatabase(database);
      QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, OpenTimeoutMs);
      QVERIFY(saved.first().first().toBool());
      QVERIFY(QFileInfo::exists(database));
      QTRY_VERIFY(!bench.session.dirty());
    }
    // The database alone reopens the project: input, comment and location.
    // Its header identifies it, so a copy without the suffix opens too.
    for (const auto &name :
         {QStringLiteral("moved.nddb"), QStringLiteral("moved.db")}) {
      QTemporaryDir moved;
      const auto copy = moved.filePath(name);
      QVERIFY(QFile::copy(database, copy));
      Workbench bench;
      QVERIFY(dropFile(bench.window.get(), copy));
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), OpenTimeoutMs);
      QCOMPARE(bench.session.projectPath(), copy);
      QCOMPARE(bench.session.databasePath(), copy);
      QVERIFY(bench.session.filePath() != path);
      QTRY_COMPARE_WITH_TIMEOUT(bench.window->disassembly()->currentItem(),
                                std::optional<Address>(Base + 0x140),
                                OpenTimeoutMs);
      QTest::qWait(250);
      if (auto *view = bench.codeView(QStringLiteral("source"))) {
        QVERIFY(!view->isVisible());
        QVERIFY(!view->text()->function());
      }
      QString comment;
      bench.session.read(QStringLiteral("resolve"),
                         {{"query", hexAddress(Base + 0x140)}}, &bench.session,
                         [&](const QJsonObject &payload) {
                           comment = payload.value("comment").toString();
                         });
      QTRY_COMPARE(comment, QStringLiteral("packed comment"));
    }
  }

  void contributionsRegisterRunAndUnload() {
    QTemporaryDir directory;
    const auto path = writeFixture(directory, QStringLiteral("contrib.bin"));
    const auto manifest = directory.filePath(QStringLiteral("manifest.json"));
    {
      QFile file(manifest);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write(
          R"({"schema_version": 1, "namespace": "sample", "version": "1.0",
        "contributions": [{"id": "sample:selected-code", "title": "Selected instructions",
        "kind": "panel", "query": {"operation": "disasm",
        "payload": {"address": "${address}", "limit": 3}}}]})");
    }
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    session.open(path);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(!session.contributions().isEmpty(), OpenTimeoutMs);
    const auto builtIn = session.contributions().size();
    session.registerContributions(manifest);
    QTRY_COMPARE(session.contributions().size(), builtIn + 1);
    QSignalSpy results(&session, &Session::contributionResult);
    session.executeContribution(QStringLiteral("sample:selected-code"), Base);
    QTRY_COMPARE_WITH_TIMEOUT(results.size(), 1, OpenTimeoutMs);
    const auto result = results.first().first().toJsonObject();
    QCOMPARE(result.value("contribution_id").toString(),
             QStringLiteral("sample:selected-code"));
    QCOMPARE(result.value("result").toObject().value("items").toArray().size(),
             3);
    session.unregisterContributions(QStringLiteral("sample"));
    QTRY_COMPARE(session.contributions().size(), builtIn);
  }
};

QTEST_MAIN(WorkbenchTests)
#include "WorkbenchTests.moc"
