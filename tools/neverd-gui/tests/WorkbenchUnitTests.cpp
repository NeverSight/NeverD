//===- WorkbenchUnitTests.cpp - Workbench component contracts ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Workbench building blocks that need no worker.
//===----------------------------------------------------------------------===//

#include "../Config.h"
#include "../ResourceLimits.h"
#include "ActionRegistry.h"
#include "Address.h"
#include "AddressSpace.h"
#include "AnalysisProgress.h"
#include "AnalysisService.h"
#include "ChooserView.h"
#include "CodeTextTestAccess.h"
#include "CodeView.h"
#include "ComparisonFlowDialog.h"
#include "ComparisonImpactDialog.h"
#include "ComparisonRegionsDialog.h"
#include "ComparisonSession.h"
#include "ComparisonSourceView.h"
#include "DeepLink.h"
#include "DialogReturnKey.h"
#include "Docking.h"
#include "Expression.h"
#include "FlowLayout.h"
#include "FunctionEditDialog.h"
#include "HighlightLocks.h"
#include "Icons.h"
#include "ItemViewActivation.h"
#include "LinkDispatch.h"
#include "LoadFileDialog.h"
#include "MapPromptDialog.h"
#include "ModelessDialog.h"
#include "NativeWindowStates.h"
#include "PaintCheck.h"
#include "PatchMenu.h"
#include "ProjectDatabase.h"
#include "RenamedPages.h"
#include "ScreenRoom.h"
#include "Session.h"
#include "StyledText.h"
#include "SymbolTablePromptDialog.h"
#include "Theme.h"
#include "TitleBar.h"
#include "TypeSourceHighlighter.h"
#include "WindowFrame.h"

#include "neverd/support/Limits.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFrame>
#include <QHash>
#include <QHoverEvent>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMetaEnum>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScreen>
#include <QScrollBar>
#include <QSet>
#include <QSignalSpy>
#include <QSplitter>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QStatusBar>
#include <QStyleOptionButton>
#include <QStyleOptionComboBox>
#include <QStyleOptionSlider>
#include <QSvgRenderer>
#include <QTabBar>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTextLayout>
#include <QThreadPool>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeView>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWindow>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <functional>
#include <kddockwidgets/KDDockWidgets.h>
#include <kddockwidgets/qtwidgets/views/DockWidget.h>
#include <kddockwidgets/qtwidgets/views/MainWindow.h>
#include <kddockwidgets/qtwidgets/views/Separator.h>
#include <limits>
#include <memory>
#include <qpa/qwindowsysteminterface.h>
#include <utility>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

using namespace neverd::gui;

namespace {
class ReparentedDialogSource final : public QWidget {
public:
  using QWidget::QWidget;
  QPointer<QDialog> Dialog;
  bool SawParentChange = false;
  bool DetachedBeforeChange = false;
  bool NativeDetachedBeforeChange = false;

protected:
  bool event(QEvent *event) override {
    if (event->type() == QEvent::ParentAboutToChange && Dialog &&
        Dialog->windowHandle()) {
      SawParentChange = true;
      DetachedBeforeChange = !Dialog->windowHandle()->transientParent();
#ifdef Q_OS_WIN
      if (QGuiApplication::platformName() == QStringLiteral("windows"))
        NativeDetachedBeforeChange =
            !GetWindow(reinterpret_cast<HWND>(Dialog->winId()), GW_OWNER);
#endif
    }
    return QWidget::event(event);
  }
};

/// Two docks side by side in a main window, each filled with a plain color.
struct DockPair {
  static constexpr QColor LeftColor{0x10, 0x20, 0x30};
  static constexpr QColor RightColor{0x30, 0x20, 0x10};

  KDDockWidgets::QtWidgets::MainWindow window{QStringLiteral("DockPair")};
  KDDockWidgets::QtWidgets::DockWidget *left = dock("left", LeftColor);
  KDDockWidgets::QtWidgets::DockWidget *right = dock("right", RightColor);

  DockPair() {
    window.setCenterWidgetMargins(dockAreaMargins());
    window.addDockWidget(left, KDDockWidgets::Location_OnLeft);
    window.addDockWidget(right, KDDockWidgets::Location_OnRight);
    window.resize(640, 480);
    window.show();
  }
  static KDDockWidgets::QtWidgets::DockWidget *dock(const char *name,
                                                    QColor color) {
    auto *dock =
        new KDDockWidgets::QtWidgets::DockWidget(QString::fromLatin1(name));
    auto *content = new QWidget;
    content->setAutoFillBackground(true);
    QPalette palette = content->palette();
    palette.setColor(QPalette::Window, color);
    content->setPalette(palette);
    dock->setWidget(content);
    return dock;
  }
  QRect contentRect(KDDockWidgets::QtWidgets::DockWidget *dock) {
    auto *content = dock->widget();
    return {content->mapTo(&window, QPoint()), content->size()};
  }
  KDDockWidgets::QtWidgets::Separator *separator() {
    return window.findChild<KDDockWidgets::QtWidgets::Separator *>();
  }
  /// Column \p x of the window's middle row.
  QColor pixel(int x) {
    const auto image = window.grab().toImage();
    const qreal scale = image.devicePixelRatio();
    return image.pixelColor(qRound(x * scale),
                            qRound(contentRect(left).center().y() * scale));
  }
};

/// The keys IDA's configuration means by \p spelling: "Ctrl-Shift-Down",
/// "Enter", or a platform key such as "sys(ZoomOut)".
QList<QKeySequence> idaKeys(QLatin1StringView spelling) {
  QString rest = spelling.toString();
  if (rest.isEmpty())
    return {};
  if (rest.startsWith(u"sys(") && rest.endsWith(u')')) {
    bool known = false;
    const int standard =
        QMetaEnum::fromType<QKeySequence::StandardKey>().keyToValue(
            rest.mid(4, rest.size() - 5).toLatin1().constData(), &known);
    return known ? QKeySequence::keyBindings(
                       static_cast<QKeySequence::StandardKey>(standard))
                 : QList<QKeySequence>{};
  }
  // IDA joins the modifiers with '-' and calls Return "Enter".
  QStringList parts;
  for (bool modifier = true; modifier;) {
    modifier = false;
    for (const auto name :
         {QLatin1StringView("Ctrl-"), QLatin1StringView("Shift-"),
          QLatin1StringView("Alt-"), QLatin1StringView("Meta-")})
      if (rest.size() > name.size() &&
          rest.startsWith(name, Qt::CaseInsensitive)) {
        parts << name.chopped(1).toString();
        rest.remove(0, name.size());
        modifier = true;
      }
  }
  parts << (rest == u"Enter" ? QStringLiteral("Return") : rest);
  const auto key =
      QKeySequence::fromString(parts.join(u'+'), QKeySequence::PortableText);
  if (key.isEmpty() || key[0].key() == Qt::Key_unknown)
    return {};
  return {key};
}

/// Whether an icon recorded with \p source in IconSet.def draws in
/// `currentColor`, which the icon engine paints in the color of the icon's
/// group: a Codicon, outlined text or a NeverD command.
bool drawsInCurrentColor(const QString &source) {
  return source.startsWith(QLatin1String("Codicons: ")) ||
         source.startsWith(QLatin1String("JetBrains Mono NL: ")) ||
         source.startsWith(QLatin1String("NeverD: command: "));
}

/// The colors of the pixels of \p pixmap that its drawing covers whole.
QSet<QRgb> solidColors(const QPixmap &pixmap) {
  QSet<QRgb> colors;
  const QImage image = pixmap.toImage().convertToFormat(QImage::Format_ARGB32);
  for (int y = 0; y < image.height(); ++y)
    for (int x = 0; x < image.width(); ++x)
      if (qAlpha(image.pixel(x, y)) == 255)
        colors.insert(image.pixel(x, y));
  return colors;
}

/// \p colors as sorted #rrggbb names, to compare and to read in a failure.
QString describe(const QSet<QRgb> &colors) {
  QStringList names;
  for (const QRgb color : colors)
    names.append(QColor::fromRgba(color).name());
  names.sort();
  return names.join(u',');
}
} // namespace

class WorkbenchUnitTests : public QObject {
  Q_OBJECT
public:
  static void initMain() { WindowFrame::prepareNativeWindows(); }
private slots:
  void paintCheckFollowsOpaqueChildExposure() {
    class PaintedWidget final : public QWidget {
    public:
      QColor color = Qt::red;
      PaintCheck::Picture picture;
      QWidget *hideDuringPaint = nullptr;

    protected:
      void paintEvent(QPaintEvent *event) override {
        if (auto *child = std::exchange(hideDuringPaint, nullptr))
          child->hide();
        QPainter painter(this);
        const auto paint = [this](QPainter &target, const QRegion &, bool) {
          target.fillRect(rect(), color);
        };
        paint(painter, event->region(), false);
        PaintCheck::painted(*this, painter, event->region(), true, picture,
                            paint);
      }
    } widget;
    PaintCheck::setEnabled(true);
    const auto restore = qScopeGuard([] { PaintCheck::setEnabled(false); });
    widget.resize(80, 80);
    widget.show();
    QTRY_VERIFY(PaintCheck::checks() > 0);
    QCOMPARE(PaintCheck::stalePaints(), 0u);
    QWidget overlay(&widget);
    overlay.setGeometry(40, 0, 40, 80);
    overlay.setAutoFillBackground(true);
    overlay.show();
    QTRY_VERIFY(!widget.visibleRegion().contains(QPoint(60, 40)));
    auto checks = PaintCheck::checks();
    widget.color = Qt::green;
    widget.update();
    QTRY_VERIFY(PaintCheck::checks() > checks);
    QCOMPARE(PaintCheck::stalePaints(), 0u);
    checks = PaintCheck::checks();
    // Exposure can be queued behind an unrelated partial parent paint.
    widget.hideDuringPaint = &overlay;
    widget.update(0, 0, 10, 10);
    QTRY_VERIFY(PaintCheck::checks() > checks);
    QTRY_VERIFY(widget.visibleRegion().contains(QPoint(60, 40)));
    QCoreApplication::processEvents();
    QCOMPARE(PaintCheck::stalePaints(), 0u);

    // A visible half left unchanged still exposes a real missing repaint.
    QTest::ignoreMessage(QtCriticalMsg,
                         QRegularExpression("PaintCheck: .*stale row.*"));
    widget.color = Qt::blue;
    widget.update(0, 0, 40, 80);
    QTRY_COMPARE(PaintCheck::stalePaints(), 1u);
  }

  void computedStringDetailsRetainConditionsAndNavigate() {
    Session session(QString{});
    AddressSpace space;
    ChooserView view(session, space, ChooserKind::ComputedStrings);
    const QString completeText =
        QStringLiteral("Mix<牌>&") + QString(9000, QLatin1Char('x'));
    view.model().setLocalRows({QJsonObject{
        {"address", "0xffff800012340008"},
        {"instruction", "0xffff800012340008"},
        {"block", "0xffff800012340000"},
        {"string_address", "0xffff800012343000"},
        {"status", "conditional"},
        {"encoding", "utf-8"},
        {"text", completeText},
        {"bytes", "012300"},
        {"inputs", QJsonArray{QJsonObject{{"address", "0xffff800012343010"},
                                          {"initializer", "0xffff800012340004"},
                                          {"value", 127}}}},
        {"entry_registers",
         QJsonArray{QJsonObject{{"offset", "0xa0"},
                                {"bytes", 8},
                                {"value", "0xffff800012343000"}}}}}});
    view.table()->setCurrentIndex(view.model().index(0, 0));
    QCOMPARE(view.currentAddress(),
             std::optional<Address>(0xffff800012340008ULL));
    QCOMPARE(view.referenceTarget(),
             std::optional<Address>(0xffff800012343000ULL));
    auto *details = view.findChild<QPushButton *>("computedStringsDetails");
    QVERIFY(details);
    details->click();
    auto *dialog = view.findChild<QDialog *>("computedStringDetails");
    QVERIFY(dialog);
    auto *text = dialog->findChild<QTextBrowser *>();
    QVERIFY(text);
    const auto plain = text->toPlainText();
    QVERIFY(plain.contains(completeText));
    QVERIFY(plain.contains("0xffff800012343010 = 0x7f"));
    QVERIFY(plain.contains("0xffff800012340004"));
    QVERIFY(plain.contains("0xa0, 8 bytes = 0xffff800012343000"));
    QSignalSpy navigation(&view, &ChooserView::activated);
    QVERIFY(QMetaObject::invokeMethod(text, "anchorClicked",
                                      Qt::DirectConnection,
                                      Q_ARG(QUrl, QUrl("0xffff800012340004"))));
    QCOMPARE(navigation.count(), 1);
    QCOMPARE(navigation.takeFirst().front().toULongLong(),
             0xffff800012340004ULL);
    dialog->close();
  }

  void computedStringsRowStandsApartAndActsWhereItCan() {
    Session session(QString{});
    AddressSpace space;
    ChooserView view(session, space, ChooserKind::ComputedStrings);
    view.resize(900, 360);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    auto *scan = view.findChild<QPushButton *>("computedStringsScan");
    auto *status = view.findChild<QLabel *>("computedStringsStatus");
    auto *details = view.findChild<QPushButton *>("computedStringsDetails");
    QVERIFY(scan && status && details);
    // The scan is what the view is for and wears the accent; what it reports
    // is a status line, quieter than the commands.
    QVERIFY(scan->property("mainAction").toBool());
    QVERIFY(status->property("statusLine").toBool());
    // No face touches the tabs above, the headings below, another face or
    // the text beside it; Conditions… closes the row.
    const auto margins =
        ::neverd::limits::gui_config::kChooserViewCommandRowMargins;
    const int gap =
        ::neverd::limits::gui_config::kChooserViewCommandGroupSpacing;
    const auto inView = [&view](const QWidget *widget) {
      return QRect(widget->mapTo(&view, QPoint()), widget->size());
    };
    const QRect scanRect = inView(scan), statusRect = inView(status),
                detailsRect = inView(details);
    QCOMPARE(scanRect.left(), margins.left());
    QVERIFY(scanRect.top() >= margins.top());
    QCOMPARE(statusRect.left() - scanRect.right() - 1, gap);
    QCOMPARE(detailsRect.left() - statusRect.right() - 1, gap);
    QCOMPARE(view.width() - detailsRect.right() - 1, margins.right());
    QVERIFY(inView(view.table()).top() - scanRect.bottom() - 1 >=
            margins.bottom());
    // Conditions… describes the chosen row: faint until one is chosen, and
    // again once new rows replace it.
    QVERIFY(!details->isEnabled());
    view.model().setLocalRows({QJsonObject{{"address", "0x401000"},
                                           {"instruction", "0x401000"},
                                           {"status", "conditional"},
                                           {"text", "foo"}}});
    QVERIFY(!details->isEnabled());
    view.table()->setCurrentIndex(view.model().index(0, 0));
    QVERIFY(details->isEnabled());
    view.model().setLocalRows({});
    QVERIFY(!details->isEnabled());
  }

  void listStatusActionStandsClearAndKeepsTheLine_data() {
    QTest::addColumn<bool>("rightToLeft");
    QTest::newRow("left-to-right") << false;
    QTest::newRow("right-to-left") << true;
  }

  void listStatusActionStandsClearAndKeepsTheLine() {
    QFETCH(bool, rightToLeft);
    Session session(QString{});
    AddressSpace space;
    ChooserView view(session, space, ChooserKind::Strings);
    if (rightToLeft)
      view.setLayoutDirection(Qt::RightToLeft);
    QJsonArray rows;
    for (int i = 0; i < 4; ++i)
      rows.append(QJsonObject{
          {"address", QStringLiteral("0x%1").arg(0x401000 + i * 16, 0, 16)},
          {"text", QStringLiteral("string %1").arg(i)}});
    view.model().setLocalRows(rows);
    view.resize(640, 320);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    auto *filter = view.findChild<QLineEdit *>("chooserFilter");
    auto *status = view.findChild<QLabel *>("chooserStatus");
    auto *cancel = view.findChild<QPushButton *>("chooserCancel");
    QVERIFY(filter && status && cancel);
    // The face of every other command, text only: a flat button with a
    // colored glyph stood out of the quiet line.
    QVERIFY(!cancel->isFlat());
    QVERIFY(cancel->icon().isNull());
    view.focusFilter();
    view.layout()->activate();
    QVERIFY(!cancel->isVisible());
    const int restHeight = status->height();
    // Typing waits to search: Cancel shows without making the line taller,
    // the views' inset from the line's end on either side.
    filter->setText(QStringLiteral("string 1"));
    view.layout()->activate();
    QVERIFY(cancel->isVisible());
    QCOMPARE(status->height(), restHeight);
    QVERIFY(cancel->height() <= status->height());
    const QRect at(cancel->mapTo(&view, QPoint()), cancel->size());
    QCOMPARE(rightToLeft ? at.left() : view.width() - at.right() - 1,
             ::neverd::limits::gui_config::kChooserViewStatusActionInset);
    QCOMPARE(cancel->text(), QStringLiteral("Cancel"));
  }

  void theDependencyEvidenceWindowKeepsToASmallScreen() {
    // A window larger than its screen puts its title bar or its buttons out
    // of reach, which the comparison window already avoids. Only the window's
    // own least size may exceed the room, which leaves a margin.
    ComparisonSession session(QString{});
    ComparisonFlowDialog dialog(session, nullptr);
    const QSize room = dialog.screen()->availableGeometry().size() -
                       ::neverd::limits::gui_config::kScreenRoomMargin;
    QVERIFY2(dialog.width() <= std::max(room.width(), dialog.minimumWidth()),
             qPrintable(QStringLiteral("%1 wide on %2")
                            .arg(dialog.width())
                            .arg(room.width())));
    QVERIFY2(dialog.height() <= std::max(room.height(), dialog.minimumHeight()),
             qPrintable(QStringLiteral("%1 high on %2")
                            .arg(dialog.height())
                            .arg(room.height())));
  }

  void aLargeWindowLeavesRoomAroundItOnASmallScreen() {
    // A window as large as a 1366x768 display put its title bar and its
    // buttons against the top and the bottom of the screen.
    const QSize margin = ::neverd::limits::gui_config::kScreenRoomMargin;
    QVERIFY(margin.width() > 0 && margin.height() > 0);
    QCOMPARE(fitToScreen(QSize(1280, 800), QSize(1366, 768)),
             QSize(1280, 768 - margin.height()));
    QCOMPARE(fitToScreen(QSize(1280, 800), QSize(1000, 700)),
             QSize(1000 - margin.width(), 700 - margin.height()));
    // A screen with room to spare changes nothing.
    QCOMPARE(fitToScreen(QSize(1280, 800), QSize(2560, 1440)),
             QSize(1280, 800));
  }

  void paneBrowsersStayOnTheirDisplay() {
    const QRect display(-1680, 26, 1680, 990);
    const QRect workbench(-1530, 130, 1300, 760);
    const QSize browser(720, 480);
    const QPoint center(-715, 460);
    const auto top = paneDialogPosition(center, browser, workbench, display);
    // Compare in display coordinates. With an even width, QRect::center()
    // rounds half pixels toward zero on both sides of the primary screen.
    QCOMPARE(QRect(top - display.topLeft(), browser).center(),
             center - display.topLeft());
    // A thin pane cannot contain the browser; constrain it to the owner.
    QCOMPARE(paneDialogPosition(workbench.bottomRight(), browser, workbench,
                                display),
             QPoint(-950, 410));
    // Overflow a small owner, not the available work area. Width and
    // height are independent, including on the monitor left of primary.
    const QRect narrow(-240, 100, 400, 860);
    QCOMPARE(paneDialogPosition(QPoint(-10, 120), browser, narrow, display),
             QPoint(-720, 100));
    QCOMPARE(paneDialogPosition(center, QSize(1800, 1100), narrow, display),
             display.topLeft());
  }

  void comparisonPanesOfControlsStandAGutterApart() {
    // The windows' layouts alone; no comparison runs.
    ComparisonSession session(QString{});
    const int gutter = ::neverd::limits::gui::kPaneGutter;
    const auto at = [](const QWidget *root, const QWidget *widget) {
      return QRect(widget->mapTo(root, QPoint()), widget->size());
    };
    {
      // Call paths: the functions end in Inspect original function and the
      // call sites start with their kind; the faces met on a hairline.
      ComparisonImpactDialog dialog(session, nullptr);
      dialog.show();
      QVERIFY(QTest::qWaitForWindowExposed(&dialog));
      auto *inspect = dialog.findChild<QPushButton *>("impactInspect");
      auto *kind = dialog.findChild<QComboBox *>("impactSiteKind");
      QVERIFY(inspect && kind);
      QCOMPARE(at(&dialog, kind).top() - at(&dialog, inspect).bottom() - 1,
               gutter);
    }
    {
      // Regions: the spans end in their commands and the instructions start
      // with their headings; the buttons stood on the headings.
      ComparisonRegionsDialog dialog(session, nullptr);
      dialog.setAttribute(Qt::WA_DeleteOnClose, false);
      dialog.show();
      QVERIFY(QTest::qWaitForWindowExposed(&dialog));
      auto *inspect = dialog.findChild<QPushButton *>("regionInspectPrimary");
      auto *instructions = dialog.findChild<QTableView *>("regionInstructions");
      QVERIFY(inspect && instructions);
      QCOMPARE(at(&dialog, instructions).top() - at(&dialog, inspect).bottom() -
                   1,
               gutter);
    }
    {
      // The sources: each ends in its own controls, and the row above them
      // starts the views' inset below the page's tabs.
      ComparisonSourceView view(session);
      view.resize(1000, 600);
      view.show();
      QVERIFY(QTest::qWaitForWindowExposed(&view));
      auto *primary =
          view.findChild<QPushButton *>("comparisonPrimarySourceInstruction");
      auto *secondary =
          view.findChild<QPlainTextEdit *>("comparisonSecondarySource");
      auto *first = view.findChild<QPlainTextEdit *>("comparisonPrimarySource");
      auto *representation =
          view.findChild<QComboBox *>("comparisonSourceRepresentation");
      QVERIFY(primary && secondary && first && representation);
      auto *reload = view.findChild<QPushButton *>("comparisonSourceReload");
      QVERIFY(reload && reload->isFlat() && !reload->icon().isNull());
      QVERIFY(primary->isFlat() && !primary->icon().isNull());
      QCOMPARE(at(&view, secondary).left() - at(&view, first).right() - 1,
               gutter);
      QVERIFY(at(&view, secondary).left() - at(&view, primary).right() - 1 >=
              gutter);
      QCOMPARE(at(&view, representation).top(),
               ::neverd::limits::gui::kTabPageControlsTop);
    }
  }

  void modelessBrowsersDetachBeforeTheirNativeOwnerChanges_data() {
    QTest::addColumn<bool>("ancestor");
    QTest::newRow("source") << false;
    QTest::newRow("ancestor") << true;
  }

  void modelessBrowsersDetachBeforeTheirNativeOwnerChanges() {
    QFETCH(bool, ancestor);
    auto origin = std::make_unique<QWidget>();
    QWidget destination;
    origin->show();
    destination.show();
    auto *moving = new ReparentedDialogSource(origin.get());
    auto *source = ancestor ? new QWidget(moving) : moving;
    moving->show();
    source->show();
    const QPointer<QDialog> dialog = new QDialog(source);
    showModelessDialog(dialog, source);
    QVERIFY(dialog->windowHandle());
    QCOMPARE(dialog->windowHandle()->transientParent(), origin->windowHandle());
    moving->Dialog = dialog;

    // A native owner can disappear before the queued ParentChange callback.
    // Inspect this boundary synchronously, while the old owner still exists.
    moving->setParent(&destination);
    QVERIFY(moving->SawParentChange);
    QVERIFY(moving->DetachedBeforeChange);
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == QStringLiteral("windows"))
      QVERIFY(moving->NativeDetachedBeforeChange);
#endif
    origin.reset();
    moving->show();
    source->show();
    QTRY_VERIFY(dialog && dialog->isVisible());
    QTRY_COMPARE(dialog->windowHandle()->transientParent(),
                 destination.windowHandle());
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == QStringLiteral("windows")) {
      QVERIFY(IsWindow(reinterpret_cast<HWND>(dialog->winId())));
      // Qt can publish its logical parent before the queued native update.
      QTRY_COMPARE(GetWindow(reinterpret_cast<HWND>(dialog->winId()), GW_OWNER),
                   reinterpret_cast<HWND>(destination.winId()));
    }
#endif
    dialog->close();
    QTRY_VERIFY(!dialog);
  }

  void initTestCase() {
    // As the workbench starts.
    WindowFrame::prepareNativeWindows();
    Theme::instance().apply();
    // Docking chrome is fixed before the first dock exists.
    configureDocking();
  }

  void functionFactsKeepTheirValuesAheadOfTheirCaptions() {
    FunctionEditDialog dialog({{"name", "sample"}, {"purged_bytes", 0}},
                              QStringLiteral(".text:0000000000401000"),
                              QStringLiteral(".text:0000000000401040"));
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    int facts = 0;
    const auto &theme = Theme::instance();
    for (const auto *label : dialog.findChildren<QLabel *>()) {
      const auto *field = qobject_cast<QLineEdit *>(label->buddy());
      if (!field)
        continue;
      QCOMPARE(
          label->palette().color(QPalette::WindowText),
          theme.chrome(field->isReadOnly() ? "SecondaryText" : "WindowText"));
      if (field->isReadOnly()) {
        ++facts;
        if (field->isEnabled())
          QCOMPARE(field->palette().color(QPalette::Text),
                   theme.chrome("Text"));
      }
    }
    QCOMPARE(facts, 6);
    for (const auto *box : dialog.findChildren<QCheckBox *>())
      if (!box->isEnabled() || box->objectName() == "noreturn") {
        QVERIFY(!box->toolTip().isEmpty());
        QCOMPARE(box->accessibleDescription(), box->toolTip());
      }
  }

  void functionColorSwatchFollowsTheDesktopWithoutChangingTheNote() {
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice::System);
    using Scheme = Qt::ColorScheme;
    using Contrast = platform::DesktopContrast;
    theme.followDesktop(Scheme::Dark, Contrast::Normal);
    // A color identical to the button surface must still have a visible edge.
    const auto picked = theme.chrome("Window");
    FunctionEditDialog dialog({{"color", picked.name()}}, {}, {});
    auto *color = dialog.findChild<QPushButton *>("color");
    QVERIFY(color);
    QSet<QRgb> previousInk;
    for (const auto &[scheme, contrast] :
         {std::pair{Scheme::Dark, Contrast::Normal},
          std::pair{Scheme::Light, Contrast::HighLight},
          std::pair{Scheme::Dark, Contrast::HighDark},
          std::pair{Scheme::Light, Contrast::Normal}}) {
      theme.followDesktop(scheme, contrast);
      const auto ink = solidColors(color->icon().pixmap(QSize(16, 16), 2.0));
      QVERIFY(ink.contains(picked.rgb()));
      QVERIFY(ink.size() > 1);
      QVERIFY(ink != previousInk);
      previousInk = ink;
      QCOMPARE(color->text(), picked.name().toUpper());
      QVERIFY(dialog.changedAttributes().isEmpty());
    }
  }

  void functionColorResetOnlyAppliesToAChosenColor() {
    for (bool stated : {false, true}) {
      QJsonObject attributes;
      if (stated)
        attributes.insert("color", "#20A0FF");
      FunctionEditDialog dialog(attributes, {}, {});
      auto *color = dialog.findChild<QPushButton *>("color");
      QVERIFY(color && color->menu());
      QVERIFY(!color->menu()->actions().isEmpty());
      auto *reset = color->menu()->actions().constLast();
      QCOMPARE(reset->text(), QStringLiteral("&Default"));
      QCOMPARE(reset->isEnabled(), stated);
      if (stated) {
        reset->trigger();
        QVERIFY(dialog.changedAttributes().value("color").isNull());
      } else {
        QVERIFY(dialog.changedAttributes().isEmpty());
      }
      QVERIFY(!reset->isEnabled());
      QCOMPARE(color->text(), QStringLiteral("Default"));
    }
  }

  void typeSourceColorsJavaScriptsComments() {
    // JSDoc spans lines and sits before code; a private field is no
    // directive; the offsets a comment gives stand out from its words.
    QTextDocument document;
    document.setPlainText(QStringLiteral(
        "/**\n"
        " * 0x18 int32_t Tail\n"
        " */\n"
        "export class _X {\n"
        "  #view;\n"
        "  /** @returns {number} */ get Tail() { return 0x18; } // 0x18\n"));
    TypeSourceHighlighter highlighter(&document);
    highlighter.setLanguage(QStringLiteral("javascript"));
    const Theme &theme = Theme::instance();
    // The color the highlighter gives the character at \p column of line
    // \p line, or none.
    const auto colorAt = [&](int line, int column) {
      const QTextBlock block = document.findBlockByNumber(line);
      for (const QTextLayout::FormatRange &range : block.layout()->formats())
        if (column >= range.start && column < range.start + range.length)
          return range.format.foreground().color();
      return QColor();
    };
    const QColor comment = theme.color(ColorRole::ListingComment);
    const QColor number = theme.color(ColorRole::ListingNumber);
    const QColor keyword = theme.color(ColorRole::ListingKeyword);
    QCOMPARE(colorAt(0, 0), comment);
    QCOMPARE(colorAt(1, 1), comment);
    QCOMPARE(colorAt(1, 3), number);
    QCOMPARE(colorAt(2, 1), comment);
    QCOMPARE(colorAt(3, 0), keyword);
    QVERIFY(colorAt(4, 2) != theme.color(ColorRole::ListingDirective));
    const QString last = document.findBlockByNumber(5).text();
    QCOMPARE(colorAt(5, int(last.indexOf(QLatin1String("@returns")))), comment);
    QCOMPARE(colorAt(5, int(last.indexOf(QLatin1String("get")))), keyword);
    QCOMPARE(colorAt(5, int(last.indexOf(QLatin1String("return 0x18")) + 7)),
             number);
    QCOMPARE(colorAt(5, int(last.lastIndexOf(QLatin1String("//")))), comment);
  }

  void typeSourceColorsLuasComments() {
    // Lua comments with --, after code too.
    QTextDocument document;
    document.setPlainText(
        QStringLiteral("-- 0x08 uint32_t Flags: integer\n"
                       "local T = record(\"_X\", 0x10) -- 0x10\n"));
    TypeSourceHighlighter highlighter(&document);
    highlighter.setLanguage(QStringLiteral("lua"));
    const Theme &theme = Theme::instance();
    const auto colorAt = [&](int line, int column) {
      const QTextBlock block = document.findBlockByNumber(line);
      for (const QTextLayout::FormatRange &range : block.layout()->formats())
        if (column >= range.start && column < range.start + range.length)
          return range.format.foreground().color();
      return QColor();
    };
    QCOMPARE(colorAt(0, 0), theme.color(ColorRole::ListingComment));
    QCOMPARE(colorAt(0, 4), theme.color(ColorRole::ListingNumber));
    QCOMPARE(colorAt(1, 0), theme.color(ColorRole::ListingKeyword));
    const QString code = document.findBlockByNumber(1).text();
    QCOMPARE(colorAt(1, int(code.indexOf(QLatin1String("--")))),
             theme.color(ColorRole::ListingComment));
  }

  void flowLayoutWrapsRatherThanOverlaps_data() {
    QTest::addColumn<bool>("RightToLeft");
    QTest::newRow("left-to-right") << false;
    QTest::newRow("right-to-left") << true;
  }

  void flowLayoutWrapsRatherThanOverlaps() {
    QFETCH(bool, RightToLeft);
    // A combo box that keeps its width and the checkboxes after it, as the
    // Local Types options are: narrow, they wrap to rows of their own, each
    // at its own size and none over another; wide, they share one row.
    QWidget row;
    row.setLayoutDirection(RightToLeft ? Qt::RightToLeft : Qt::LeftToRight);
    auto *flow = new FlowLayout(&row);
    auto *combo = new QComboBox(&row);
    combo->addItem(QStringLiteral("C keywords (unsigned long)"));
    combo->setMinimumWidth(combo->sizeHint().width());
    flow->addWidget(combo);
    QList<QWidget *> widgets{combo};
    for (const char *text :
         {"Hex offsets", "With dependencies", "Layout checks"})
      widgets.append(new QCheckBox(QString::fromLatin1(text), &row));
    for (QWidget *widget : widgets.mid(1))
      flow->addWidget(widget);
    const auto layOut = [&](int width) {
      row.resize(width, flow->heightForWidth(width));
      flow->setGeometry(QRect(0, 0, width, flow->heightForWidth(width)));
    };
    const int narrow = combo->sizeHint().width() + 20;
    layOut(narrow);
    for (int first = 0; first < widgets.size(); ++first) {
      const QRect at = widgets[first]->geometry();
      QCOMPARE(at.size(), widgets[first]->sizeHint());
      QVERIFY(row.rect().contains(at));
      for (int second = first + 1; second < widgets.size(); ++second)
        QVERIFY2(!at.intersects(widgets[second]->geometry()),
                 qPrintable(widgets[first]->objectName()));
    }
    QVERIFY(widgets[1]->geometry().top() > combo->geometry().top());
    const int wrapped = flow->heightForWidth(narrow);
    int wide = 0;
    for (QWidget *widget : widgets)
      wide += widget->sizeHint().width() + 20;
    layOut(wide);
    for (QWidget *widget : widgets)
      QCOMPARE(widget->geometry().center().y(), combo->geometry().center().y());
    for (int i = 1; i < widgets.size(); ++i)
      QVERIFY(RightToLeft ? widgets[i]->geometry().right() <
                                widgets[i - 1]->geometry().left()
                          : widgets[i]->geometry().left() >
                                widgets[i - 1]->geometry().right());
    QVERIFY(flow->heightForWidth(wide) < wrapped);
    // An explicitly trailing command holds its edge also on a row of its
    // own. The other items still start at the leading edge.
    QVERIFY(flow->setAlignment(widgets.back(), Qt::AlignTrailing));
    for (int width : {narrow, wide}) {
      layOut(width);
      QCOMPARE(RightToLeft ? widgets.back()->geometry().left()
                           : width - 1 - widgets.back()->geometry().right(),
               0);
      QCOMPARE(RightToLeft ? width - 1 - combo->geometry().right()
                           : combo->geometry().left(),
               0);
    }
    QVERIFY(flow->setAlignment(widgets.back(), {}));
    layOut(wide);
    // A hidden widget takes no place: the one after it moves over by its
    // width.
    const int leading = RightToLeft ? widgets[2]->geometry().right()
                                    : widgets[2]->geometry().left();
    widgets[2]->hide();
    layOut(wide);
    QCOMPARE(RightToLeft ? widgets[3]->geometry().right()
                         : widgets[3]->geometry().left(),
             leading);
    for (auto *widget : widgets)
      widget->hide();
    QCOMPARE(flow->minimumSize(), QSize(0, 0));
    QCOMPARE(flow->heightForWidth(narrow), 0);
  }

  void flowLayoutCentersOddAndEvenHeights_data() {
    QTest::addColumn<int>("firstHeight");
    QTest::addColumn<int>("secondHeight");
    QTest::newRow("odd row, even item") << 21 << 20;
    QTest::newRow("even item, odd row") << 20 << 21;
    QTest::newRow("even row, odd item") << 22 << 19;
    QTest::newRow("odd item, even row") << 19 << 22;
  }

  void flowLayoutCentersOddAndEvenHeights() {
    QFETCH(int, firstHeight);
    QFETCH(int, secondHeight);
    class SizedWidget : public QWidget {
    public:
      SizedWidget(int height, QWidget *parent) : QWidget(parent) {
        setFixedSize(20, height);
      }
      QSize sizeHint() const override { return size(); }
    };
    QWidget row;
    auto *flow = new FlowLayout(&row);
    flow->setContentsMargins(3, 5, 7, 9);
    flow->setSpacing(4);
    auto *first = new SizedWidget(firstHeight, &row);
    auto *second = new SizedWidget(secondHeight, &row);
    flow->addWidget(first);
    flow->addWidget(second);
    const QRect bounds(11, 13, 90, flow->heightForWidth(90));
    flow->setGeometry(bounds);
    const int rowHeight = qMax(firstHeight, secondHeight);
    const int rowTop = bounds.top() + 5;
    for (QWidget *widget : {first, second}) {
      QCOMPARE(widget->geometry().size(), widget->sizeHint());
      QCOMPARE(widget->geometry().center().y(), rowTop + (rowHeight - 1) / 2);
      QVERIFY(widget->geometry().top() >= rowTop);
      QVERIFY(widget->geometry().bottom() < rowTop + rowHeight);
    }
    QVERIFY(!first->geometry().intersects(second->geometry()));
  }

  void addressSpellings() {
    QCOMPARE(hexAddress(0xffff800012340000ULL),
             QStringLiteral("0xffff800012340000"));
    QCOMPARE(displayAddress(0x401000, 16), QStringLiteral("0000000000401000"));
    QCOMPARE(parseAddress(QStringLiteral("0x401000")),
             std::optional<Address>(0x401000));
    QCOMPARE(parseAddress(QStringLiteral("401000h")),
             std::optional<Address>(0x401000));
    QCOMPARE(parseAddress(QStringLiteral("FFFFFFFFFFFFFFFF")),
             std::optional<Address>(~Address(0)));
    QVERIFY(!parseAddress(QStringLiteral("10000000000000000")));
    QVERIFY(!parseAddress(QStringLiteral("main")));
    QVERIFY(!addressValue(QJsonValue(4096)));
    QCOMPARE(addressValue(QJsonValue(QStringLiteral("0x10"))),
             std::optional<Address>(16));
  }

  void expressions_data() {
    QTest::addColumn<QString>("text");
    QTest::addColumn<qulonglong>("value");
    QTest::newRow("bare hex") << "401000" << 0x401000ULL;
    QTest::newRow("0x") << "0x10" << 0x10ULL;
    QTest::newRow("h suffix") << "10h" << 0x10ULL;
    QTest::newRow("decimal #") << "#10" << 10ULL;
    QTest::newRow("decimal dot") << "10." << 10ULL;
    QTest::newRow("precedence") << "1+2*3" << 7ULL;
    QTest::newRow("parentheses") << "(1+2)*3" << 9ULL;
    QTest::newRow("shift") << "1<<4" << 0x10ULL;
    QTest::newRow("bitwise") << "0xf0 & 0x3c | 1" << 0x31ULL;
    QTest::newRow("unary") << "-1" << ~0ULL;
    QTest::newRow("complement") << "~0" << ~0ULL;
    QTest::newRow("wrapping") << "0xffffffffffffffff+2" << 1ULL;
  }
  void expressions() {
    QFETCH(QString, text);
    QFETCH(qulonglong, value);
    Expression expression(text);
    QVERIFY(expression.identifiers().isEmpty());
    const auto result = expression.evaluate();
    QVERIFY2(result, qPrintable(expression.error()));
    QCOMPARE(qulonglong(*result), value);
  }

  void expressionNamesAndErrors() {
    Expression named(QStringLiteral("main+0x10"));
    QCOMPARE(named.identifiers(), QStringList{QStringLiteral("main")});
    QVERIFY(!named.evaluate());
    QVERIFY(!named.error().isEmpty());
    named.bind(QStringLiteral("main"), 0x401000);
    QCOMPARE(named.evaluate(), std::optional<Address>(0x401010));
    for (const auto &bad : {QStringLiteral("1/0"), QStringLiteral("(1"),
                            QStringLiteral("1+"), QStringLiteral("")}) {
      Expression expression(bad);
      QVERIFY2(!expression.evaluate(), qPrintable(bad));
      QVERIFY(!expression.error().isEmpty());
    }
  }

  void addressSpaceMapsAcrossGaps() {
    AddressSpace space;
    space.reset(QJsonArray{
        QJsonObject{{"name", ".text"}, {"start", "0x1000"}, {"end", "0x2000"}},
        QJsonObject{{"name", ".data"},
                    {"start", "0x8000"},
                    {"end", "0x8100"},
                    {"file_offset", "0x2000"}}});
    QCOMPARE(space.total(), Address(0x1100));
    QCOMPARE(space.first(), Address(0x1000));
    QCOMPARE(space.last(), Address(0x80ff));
    QCOMPARE(space.linearOf(0x1000), Address(0));
    QCOMPARE(space.linearOf(0x8010), Address(0x1010));
    // Unmapped addresses take the next mapped position.
    QCOMPARE(space.linearOf(0x3000), Address(0x1000));
    QCOMPARE(space.addressAt(0x1010), Address(0x8010));
    QCOMPARE(space.regionOf(0x8050)->name, QStringLiteral(".data"));
    QVERIFY(!space.regionOf(0x3000));
    QCOMPARE(space.fileOffsetOf(0x8010), std::optional<Address>(0x2010));
    QVERIFY(!space.fileOffsetOf(0x1000));
  }

  void workerSpansUseUtf8Offsets() {
    StyledLine line;
    const QString text = QString::fromUtf8("call 中文_😀 ; x");
    // Bytes: "call " 5, "中文" 6, "_" 1, "😀" 4 -> the name spans 11 bytes.
    line.setFromWorker(text, QJsonArray{QJsonArray{5, 11, 3, "0x401000"},
                                        QJsonArray{17, 3, 4}});
    QCOMPARE(line.spans.size(), 2);
    QCOMPARE(line.spans[0].start, 5);
    QCOMPARE(text.mid(line.spans[0].start, line.spans[0].length),
             QString::fromUtf8("中文_😀"));
    QCOMPARE(line.spans[0].address, std::optional<Address>(0x401000));
    QCOMPARE(text.mid(line.spans[1].start, line.spans[1].length),
             QStringLiteral("; x"));
    QCOMPARE(line.tokenAt(1), QStringLiteral("call"));
    QCOMPARE(tokenOccurrences(QStringLiteral("rax, [rax+8] ; raxx"),
                              QStringLiteral("rax")),
             (QVector<int>{0, 6}));
    // Copies share text and spans but not the cached layout.
    StyledLine copy = line;
    QCOMPARE(copy.text, line.text);
    QCOMPARE(copy.spans.size(), line.spans.size());
  }

  void aLineThatReadsTheSameTakesTheLayoutBuiltForIt() {
    // A view that reads its page again builds its lines again; one that reads
    // as the line before it did takes that line's layout, and no other.
    const QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    const auto color = [](int role) {
      return role ? QColor(Qt::red) : QColor(Qt::black);
    };
    const auto line = [](const QString &text, QVector<StyledSpan> spans) {
      StyledLine made;
      made.text = text;
      made.spans = std::move(spans);
      return made;
    };
    const QString text = QString::fromUtf8("call 中文_😀(x); // n");
    const QVector<StyledSpan> spans{{5, 5, 3, Address(0x401000)}, {14, 4, 4}};
    StyledLine before = line(text, spans);
    QTextLayout *built = &before.layout(font, 7, color);
    // Another text, other spans, a span's other place or address: not taken.
    for (auto other :
         {line(text + QLatin1Char(' '), spans), line(text, {}),
          line(text, {{5, 5, 3, Address(0x401000)}}),
          line(text, {{5, 5, 3, Address(0x401000)}, {14, 4, 5}}),
          line(text, {{5, 5, 3, Address(0x401008)}, {14, 4, 4}}),
          line(text, {{5, 4, 3, Address(0x401000)}, {14, 4, 4}})}) {
      QVERIFY(!other.adoptLayout(before));
      QCOMPARE(&before.layout(font, 7, color), built);
    }
    StyledLine after = line(text, spans);
    QVERIFY(after.adoptLayout(before));
    // The very layout, under the stamp it was built at.
    QCOMPARE(&after.layout(font, 7, color), built);
    // It was lent once: the line it came from builds its own again, and has
    // none to lend meanwhile.
    StyledLine third = line(text, spans);
    QVERIFY(!third.adoptLayout(before));
    QVERIFY(&before.layout(font, 7, color) != built);
    // A line with none built has none to give.
    StyledLine fresh = line(text, spans);
    QVERIFY(!third.adoptLayout(fresh));
    // Another stamp builds it anew, as for any line.
    QVERIFY(&after.layout(font, 8, color) != built);
    // What it draws is what a line built by itself draws.
    const auto render = [&](StyledLine &styled) {
      QImage image(600, 40, QImage::Format_ARGB32_Premultiplied);
      image.fill(Qt::white);
      QPainter painter(&image);
      styled.layout(font, 9, color).draw(&painter, QPointF(4, 4));
      return image;
    };
    StyledLine lender = line(text, spans), taker = line(text, spans),
               alone = line(text, spans);
    lender.layout(font, 9, color);
    QVERIFY(taker.adoptLayout(lender));
    QCOMPARE(render(taker), render(alone));
  }

  void aSourceTextsPagesTakeANewName() {
    // pagesRenamed reads the pages of a source text as a worker writes a
    // function's new name into the text: the name in each place the text
    // links the address, the spans after each moved by what the name's length
    // differs, on every page.  It reads nothing where the pages do not say
    // what the worker would write.
    // Two pages of one text.  The first holds characters beyond ASCII ahead
    // of a name it links twice; the second links the name once more, after a
    // local and ahead of a library operation's span.
    const QByteArray first =
        QByteArray("int f(void) {\n  /* \xE5\x90\x8D */ g(); h(); g();\n");
    const QByteArray second =
        QByteArray("  v0 = g() + data;\n  return v0;\n}\n");
    const auto at = [](const QByteArray &text, const char *word, int nth = 0) {
      qsizetype found = -1;
      for (int i = 0; i <= nth; ++i)
        found = text.indexOf(word, found + 1);
      return found;
    };
    const auto linked = [](qint64 begin, qint64 length, const char *kind,
                           const char *address) {
      QJsonObject name{{"begin_byte", begin},
                       {"end_byte", begin + length},
                       {"kind", kind},
                       {"original", "x"}};
      if (*address)
        name.insert("address", address);
      return name;
    };
    const qint64 base = 100, next = base + first.size();
    const QJsonArray regions{
        QJsonObject{{"id", "plain"}},
        QJsonObject{{"id", "operation"},
                    {"spans", QJsonArray{QJsonObject{
                                  {"begin_byte", next + at(second, "return")},
                                  {"end_byte", next + second.size()}}}}}};
    const QJsonObject prelude{{"lines", 1}, {"end_byte", base + 14}};
    QJsonObject one{
        {"text", QString::fromUtf8(first)},
        {"byte_offset", base},
        {"offset", 0},
        {"next_offset", 2},
        {"prelude", prelude},
        {"library_regions", regions},
        {"source_names",
         QJsonArray{QJsonObject{{"begin_byte", base + at(first, "h()")},
                                {"end_byte", base + at(first, "h()") + 1},
                                {"identifier", "h"}}}},
        {"code_names",
         QJsonArray{
             linked(base + 4, 1, "address", "0x1000"),
             linked(base + at(first, "g()"), 1, "address", "0x2000"),
             linked(base + at(first, "h()"), 1, "address", "0x3000"),
             linked(base + at(first, "g()", 1), 1, "address", "0x2000")}}};
    QJsonObject two{
        {"text", QString::fromUtf8(second)},
        {"byte_offset", next},
        {"offset", 2},
        {"next_offset", QJsonValue::Null},
        {"prelude", prelude},
        {"library_regions", regions},
        {"source_names", QJsonArray{}},
        {"code_names",
         QJsonArray{linked(next + at(second, "v0"), 2, "local", ""),
                    linked(next + at(second, "g()"), 1, "address", "0x2000"),
                    linked(next + at(second, "v0", 1), 2, "local", "")}}};
    const QVector<QJsonObject> pages{one, two};
    const auto spans = [](const QJsonObject &page, const char *field) {
      QVector<std::pair<qint64, qint64>> read;
      for (const auto &value : page.value(QLatin1String(field)).toArray())
        read.append({value.toObject().value("begin_byte").toInteger(),
                     value.toObject().value("end_byte").toInteger()});
      return read;
    };
    for (const QString &name :
         {QStringLiteral("gg"), QStringLiteral("a_longer_name"),
          QString::fromUtf8("\xE5\x90\x8D_n"), QStringLiteral("q::r")}) {
      const auto renamed = pagesRenamed(pages, 0x2000, name);
      QVERIFY2(renamed.has_value(), qPrintable(name));
      QCOMPARE(renamed->places, 3);
      QVERIFY(!renamed->data);
      QCOMPARE(renamed->pages.size(), 2);
      const QByteArray spelled = name.toUtf8();
      const qint64 grown = spelled.size() - 1;
      // The texts, as writing the name into their bytes gives them.
      QByteArray firstNow = first, secondNow = second;
      firstNow.replace(at(first, "g()", 1), 1, spelled);
      firstNow.replace(at(first, "g()"), 1, spelled);
      secondNow.replace(at(second, "g()"), 1, spelled);
      QCOMPARE(renamed->pages[0].value("text").toString(),
               QString::fromUtf8(firstNow));
      QCOMPARE(renamed->pages[1].value("text").toString(),
               QString::fromUtf8(secondNow));
      // The first page begins where it did, the second after two names.
      QCOMPARE(renamed->pages[0].value("byte_offset").toInteger(), base);
      QCOMPARE(renamed->pages[1].value("byte_offset").toInteger(),
               next + 2 * grown);
      // Each name covers its spelling, and those after one moved with it.
      const auto places = [&](const QJsonObject &page, const QByteArray &text) {
        QStringList read;
        const qint64 offset = page.value("byte_offset").toInteger();
        for (const auto &[begin, end] : spans(page, "code_names"))
          read.append(QString::fromUtf8(text.mid(begin - offset, end - begin)));
        return read;
      };
      QCOMPARE(
          places(renamed->pages[0], firstNow),
          QStringList({QStringLiteral("f"), name, QStringLiteral("h"), name}));
      QCOMPARE(places(renamed->pages[1], secondNow),
               QStringList({QStringLiteral("v0"), name, QStringLiteral("v0")}));
      QCOMPARE(spans(renamed->pages[0], "source_names"),
               (QVector<std::pair<qint64, qint64>>{
                   {base + at(first, "h()") + grown,
                    base + at(first, "h()") + grown + 1}}));
      // What a page says of the whole text is said on each of its pages:
      // the prelude ends ahead of every name, the operation after them all.
      for (const QJsonObject &page : renamed->pages) {
        QCOMPARE(page.value("prelude").toObject(), prelude);
        const auto region = page.value("library_regions").toArray();
        QCOMPARE(region.at(0), regions.at(0));
        const auto span =
            region.at(1).toObject().value("spans").toArray().at(0).toObject();
        QCOMPARE(span.value("begin_byte").toInteger(),
                 next + at(second, "return") + 3 * grown);
        QCOMPARE(span.value("end_byte").toInteger(),
                 next + second.size() + 3 * grown);
      }
      // What the name does not reach stands as it was.
      for (const char *field : {"offset", "next_offset"})
        for (int i = 0; i < 2; ++i)
          QCOMPARE(renamed->pages[i].value(QLatin1String(field)),
                   pages[i].value(QLatin1String(field)));
    }
    // A name of the function the text defines moves the prelude's end too,
    // where the prelude ends after it.
    {
      QVector<QJsonObject> defined = pages;
      for (QJsonObject &page : defined)
        page.insert("prelude",
                    QJsonObject{{"lines", 1}, {"end_byte", base + 5}});
      const auto renamed =
          pagesRenamed(defined, 0x1000, QStringLiteral("main"));
      QVERIFY(renamed.has_value());
      QCOMPARE(renamed->places, 1);
      for (const QJsonObject &page : renamed->pages)
        QCOMPARE(page.value("prelude").toObject().value("end_byte").toInteger(),
                 base + 5 + 3);
    }
    // What a page states of the function it is of, and of one a library
    // operation of it calls, is the user's name where that one is renamed.
    {
      QVector<QJsonObject> stating = pages;
      const QJsonObject engine{
          {"addr", "0x2000"},           {"name", "g"},
          {"display_name", "g"},        {"name_origin", "engine"},
          {"display_origin", "engine"}, {"else", 7}};
      const QJsonObject other{{"addr", "0x3000"}, {"name", "h"}};
      for (QJsonObject &page : stating) {
        page.insert("function_identity", engine);
        QJsonArray held = page.value("library_regions").toArray();
        QJsonObject plain = held.at(0).toObject();
        plain.insert("callee_identity", engine);
        held.replace(0, plain);
        QJsonObject operation = held.at(1).toObject();
        operation.insert("callee_identity", other);
        held.replace(1, operation);
        page.insert("library_regions", held);
      }
      const auto renamed = pagesRenamed(stating, 0x2000, QStringLiteral("gg"));
      QVERIFY(renamed.has_value());
      const QJsonObject user{
          {"addr", "0x2000"},         {"name", "gg"},
          {"display_name", "gg"},     {"name_origin", "user"},
          {"display_origin", "user"}, {"else", 7}};
      for (const QJsonObject &page : renamed->pages) {
        QCOMPARE(page.value("function_identity").toObject(), user);
        const auto held = page.value("library_regions").toArray();
        QCOMPARE(held.at(0).toObject().value("callee_identity").toObject(),
                 user);
        QCOMPARE(held.at(1).toObject().value("callee_identity").toObject(),
                 other);
      }
      // Another function's name leaves what the pages state of this one.
      const auto elsewhere =
          pagesRenamed(stating, 0x1000, QStringLiteral("main"));
      QVERIFY(elsewhere.has_value());
      for (const QJsonObject &page : elsewhere->pages)
        QCOMPARE(page.value("function_identity").toObject(), engine);
    }
    // Data's name is told apart: the worker reads the text again for it.
    {
      QVector<QJsonObject> named = pages;
      QJsonArray names = named[1].value("code_names").toArray();
      QJsonObject object = names.at(1).toObject();
      object.insert("object", true);
      names.replace(1, object);
      named[1].insert("code_names", names);
      const auto renamed = pagesRenamed(named, 0x2000, QStringLiteral("gg"));
      QVERIFY(renamed.has_value() && renamed->data);
    }
    // No worker takes a name that is empty or holds a space or a control
    // character.
    for (const QString &name :
         {QString(), QStringLiteral("a b"), QStringLiteral("a\tb"),
          QStringLiteral("a\nb"), QString(QChar(0x7f))})
      QVERIFY2(!pagesRenamed(pages, 0x2000, name), qPrintable(name));
    // Nor one of the engine's own, a prefix and an address in hexadecimal;
    // what only looks like one is a name as any other.
    for (const QString &name :
         {QStringLiteral("sub_1234"), QStringLiteral("qword_3FB8"),
          QStringLiteral("loc_0"), QStringLiteral("off_abc"),
          QStringLiteral("j_1"), QStringLiteral("unk_FFFFFFFFFFFFFFFF")})
      QVERIFY2(!pagesRenamed(pages, 0x2000, name), qPrintable(name));
    for (const QString &name :
         {QStringLiteral("sub_"), QStringLiteral("sub_12G4"),
          QStringLiteral("Sub_1234"), QStringLiteral("mysub_1234"),
          QStringLiteral("sub_12345678901234567")})
      QVERIFY2(pagesRenamed(pages, 0x2000, name).has_value(), qPrintable(name));
    // A word the text spells already may link the address once it is its
    // name: `data`, `v0`, `return` and, of one character, any that occurs.
    for (const QString &name :
         {QStringLiteral("data"), QStringLiteral("v0"),
          QStringLiteral("return"), QStringLiteral("h"), QStringLiteral("t")})
      QVERIFY2(!pagesRenamed(pages, 0x2000, name), qPrintable(name));
    // Part of a word is no word, and neither is a name the text spells after
    // a letter: `dat`, `ata`, `eturn`; nor one that is no identifier.
    for (const QString &name : {QStringLiteral("dat"), QStringLiteral("ata"),
                                QStringLiteral("eturn"), QStringLiteral("v0;")})
      QVERIFY2(pagesRenamed(pages, 0x2000, name).has_value(), qPrintable(name));
    // Nothing links the address, or what links it reads so already.
    QVERIFY(!pagesRenamed(pages, 0x4000, QStringLiteral("gg")));
    QVERIFY(!pagesRenamed(pages, 0x2000, QStringLiteral("g")));
    QVERIFY(!pagesRenamed({}, 0x2000, QStringLiteral("gg")));
    // Pages that are not one text, name no bytes, or link a place outside
    // themselves or over another.
    const auto with = [&](int page, const char *field,
                          const QJsonValue &value) {
      QVector<QJsonObject> changed = pages;
      if (value.isUndefined())
        changed[page].remove(QLatin1String(field));
      else
        changed[page].insert(QLatin1String(field), value);
      return changed;
    };
    QVERIFY(!pagesRenamed(with(1, "byte_offset", next + 1), 0x2000,
                          QStringLiteral("gg")));
    QVERIFY(!pagesRenamed(with(0, "byte_offset", QJsonValue()), 0x2000,
                          QStringLiteral("gg")));
    QVERIFY(!pagesRenamed(with(0, "byte_offset", -1), 0x2000,
                          QStringLiteral("gg")));
    QVERIFY(!pagesRenamed(with(1, "code_names", QJsonValue()), 0x2000,
                          QStringLiteral("gg")));
    QVERIFY(!pagesRenamed(with(1, "text", 7), 0x2000, QStringLiteral("gg")));
    const QVector<std::pair<qint64, qint64>> misplaced{
        {next + second.size(), 1},
        {next - 1, 1},
        {next + 4, -1},
        {next + at(second, "g()") - 1, 2}};
    for (const auto &[begin, length] : misplaced) {
      QJsonArray names = two.value("code_names").toArray();
      names.append(linked(begin, length, "address", "0x2000"));
      QVERIFY(!pagesRenamed(with(1, "code_names", names), 0x2000,
                            QStringLiteral("gg")));
    }
    // One page alone is a text too.
    const auto alone = pagesRenamed({two}, 0x2000, QStringLiteral("gg"));
    QVERIFY(alone.has_value());
    QCOMPARE(alone->places, 1);
    QCOMPARE(alone->pages[0].value("byte_offset").toInteger(), next);
  }

  void registerFamiliesShareTheirParts() {
    const auto family = [](const char *word) {
      QStringList members = registerFamily(QString::fromLatin1(word));
      members.sort();
      return members;
    };
    const QStringList rax{"ah", "al", "ax", "eax", "rax"};
    QCOMPARE(family("rax"), rax);
    QCOMPARE(family("al"), rax);
    QCOMPARE(family("r8d"), (QStringList{"r8", "r8b", "r8d", "r8w"}));
    QCOMPARE(family("w5"), (QStringList{"w5", "x5"}));
    QCOMPARE(family("d3"), (QStringList{"b3", "d3", "h3", "q3", "s3", "v3"}));
    // x86's sp and AArch64's join; a listing spells only its own.
    QVERIFY(family("sp").contains(QStringLiteral("rsp")));
    QVERIFY(family("sp").contains(QStringLiteral("wsp")));
    QVERIFY(family("main").isEmpty());
  }

  void highlightsCoverRegistersSharingTheWord() {
    // "mov eax, [rax+8] ; rax": registers in spans, the last in a comment.
    StyledLine line;
    line.text = QStringLiteral("mov eax, [rax+8] ; rax");
    constexpr int Register = 2, Comment = 13;
    line.spans = {{4, 3, Register, std::nullopt},
                  {10, 3, Register, std::nullopt},
                  {17, 5, Comment, std::nullopt}};
    auto ranges = highlightRanges(line, QStringLiteral("rax"), Register);
    std::sort(ranges.begin(), ranges.end());
    QCOMPARE(ranges,
             (QVector<std::pair<int, int>>{{4, 7}, {10, 13}, {19, 22}}));
    // Outside register spans only the word itself matches.
    QCOMPARE(highlightRanges(line, QStringLiteral("rax"), std::nullopt),
             (QVector<std::pair<int, int>>{{10, 13}, {19, 22}}));
    QCOMPARE(highlightRanges(line, QStringLiteral("ax"), Register),
             (QVector<std::pair<int, int>>{{4, 7}, {10, 13}}));
  }

  void highlightLocksToggleAsIdaDoes() {
    HighlightLocks locks;
    QSignalSpy changed(&locks, &HighlightLocks::changed);
    // Ctrl+Alt+0 locks in the first free color and unlocks a locked word,
    // a register by any of its names.
    locks.toggle(QStringLiteral("rbp"));
    QCOMPARE(locks.word(0), QStringLiteral("rbp"));
    locks.toggle(QStringLiteral("rax"));
    QCOMPARE(locks.word(1), QStringLiteral("rax"));
    QCOMPARE(locks.slotOf(QStringLiteral("eax")), std::optional<int>(1));
    locks.toggle(QStringLiteral("eax"));
    QVERIFY(locks.word(1).isEmpty());
    // Ctrl+Alt+N unlocks a taken color whatever the word, or locks the word
    // in a free one, moving it from another color.
    locks.toggleColor(0, QStringLiteral("rbx"));
    QVERIFY(locks.word(0).isEmpty());
    locks.toggleColor(2, QStringLiteral("rbx"));
    QCOMPARE(locks.word(2), QStringLiteral("rbx"));
    locks.toggleColor(4, QStringLiteral("rbx"));
    QVERIFY(locks.word(2).isEmpty());
    QCOMPARE(locks.word(4), QStringLiteral("rbx"));
    locks.toggleColor(5, QString());
    QVERIFY(locks.word(5).isEmpty());
    // With every color taken another word stays unlocked.
    for (int slot = 0; slot < HighlightLocks::Colors; ++slot)
      if (locks.word(slot).isEmpty())
        locks.toggleColor(slot, QStringLiteral("w%1").arg(slot));
    const int before = int(changed.count());
    locks.toggle(QStringLiteral("rcx"));
    QCOMPARE(int(changed.count()), before);
    QVERIFY(!locks.slotOf(QStringLiteral("rcx")));
    locks.clear();
    for (int slot = 0; slot < HighlightLocks::Colors; ++slot)
      QVERIFY(locks.word(slot).isEmpty());
    QCOMPARE(highlightLockRole(0), ColorRole::HighlightLock1);
    QCOMPARE(highlightLockRole(HighlightLocks::Colors - 1),
             ColorRole::HighlightLock8);
  }

  void pseudocodeDoubleClickRevealsInlineHelpers() {
    Session session(QString{});
    CodeText code(session);
    code.resize(460, 120);
    code.show();
    const QString prelude = QStringLiteral(
        "#include <stdint.h>\n"
        "extern void neverd_external(void);\n"
        "static inline void neverd_x86_write_mxcsr(uint32_t state) {\n"
        "    __asm__ volatile(\"ldmxcsr %0\" :: \"m\"(state) : \"memory\");\n"
        "}\n"
        "static inline __attribute__((target(\"avx\"))) unsigned _BitInt(160) "
        "neverd_x86_vcvtps2pd_source64(uint64_t bits, uint32_t state) {\n"
        "    return bits;\n"
        "}\n");
    const QString body =
        QStringLiteral("void caller(void) {\n"
                       "    neverd_x86_write_mxcsr(0);\n"
                       "    neverd_x86_write_mxcsr(1);\n"
                       "    neverd_x86_vcvtps2pd_source64(0, 0);\n"
                       "    neverd_external();\n"
                       "}\n");
    CodeTextTestAccess::showSourcePage(
        code,
        {{"text", prelude + body},
         {"byte_offset", 0},
         {"library_regions", QJsonArray{}},
         {"prelude", QJsonObject{{"lines", prelude.count(u'\n')},
                                 {"end_byte", prelude.toUtf8().size()}}}});
    QSignalSpy names(&code, &CodeText::nameActivated);
    const auto doubleClick = [&](const QString &name, int definition) {
      code.setCursorLine(0);
      QVERIFY(code.findText(QStringLiteral("void caller"), true));
      QVERIFY(code.findText(name, true));
      if (name == QStringLiteral("neverd_x86_write_mxcsr"))
        QVERIFY(code.findText(name, true)); // Return to the second call.
      code.horizontalScrollBar()->setValue(0);
      const QPoint point = code.cursorViewportRect().center() + QPoint(22, 0);
      QTest::mouseClick(code.viewport(), Qt::LeftButton, Qt::NoModifier, point);
      QCOMPARE(code.currentToken(), name);
      const bool folded = code.preludeFolded();
      const int row = code.cursorLine(), column = code.cursorColumn();
      const int top = code.verticalScrollBar()->value();
      QTest::mouseDClick(code.viewport(), Qt::LeftButton, Qt::NoModifier,
                         point);
      if (definition < 0) {
        QVERIFY(!code.canNavigateHelper(false));
        return;
      }
      QVERIFY(!code.preludeFolded());
      QCOMPARE(code.cursorLine(), definition);
      QCOMPARE(code.currentToken(), name);
      // The target attribute and return type may be wider than the pane.
      QVERIFY(
          code.viewport()->rect().contains(code.cursorViewportRect().center()));
      const int defColumn = code.cursorColumn();
      const int defTop = code.verticalScrollBar()->value();
      const int defLeft = code.horizontalScrollBar()->value();
      QVERIFY(code.canNavigateHelper(false));
      QVERIFY(!code.canNavigateHelper(true)); // A new jump replaces Forward.
      QVERIFY(code.navigateHelper(false));
      QCOMPARE(code.preludeFolded(), folded);
      QCOMPARE(code.cursorLine(), row);
      QCOMPARE(code.cursorColumn(), column);
      QCOMPARE(code.verticalScrollBar()->value(), top);
      QCOMPARE(code.horizontalScrollBar()->value(), 0);
      QCOMPARE(code.currentToken(), name);
      QVERIFY(!code.navigateHelper(false));
      QVERIFY(code.canNavigateHelper(true));
      QVERIFY(code.navigateHelper(true));
      QVERIFY(!code.preludeFolded());
      QCOMPARE(code.cursorLine(), definition);
      QCOMPARE(code.cursorColumn(), defColumn);
      QCOMPARE(code.verticalScrollBar()->value(), defTop);
      QCOMPARE(code.horizontalScrollBar()->value(), defLeft);
      QCOMPARE(code.currentToken(), name);
      QVERIFY(!code.navigateHelper(true));
      QVERIFY(code.navigateHelper(false));
      QCOMPARE(code.cursorLine(), row);
      QCOMPARE(code.cursorColumn(), column);
      QCOMPARE(code.preludeFolded(), folded);
    };
    QVERIFY(code.preludeFolded());
    doubleClick(QStringLiteral("neverd_x86_write_mxcsr"), 2);
    doubleClick(QStringLiteral("neverd_x86_vcvtps2pd_source64"), 5);
    code.setPreludeFolded(false);
    doubleClick(QStringLiteral("neverd_x86_write_mxcsr"), 2);
    QVERIFY(names.isEmpty());
    QVERIFY(code.canNavigateHelper(true));
    code.keepPlace(0x1000);
    QVERIFY(!code.canNavigateHelper(true));
    code.setPreludeFolded(true);
    doubleClick(QStringLiteral("neverd_external"), -1);
    QVERIFY(code.preludeFolded());
    QCOMPARE(names.size(), 1);
    QCOMPARE(names.first().first().toString(),
             QStringLiteral("neverd_external"));
  }

  void pseudocodeWordsSplitMemberAccessesAtTheirDot() {
    const QString access = QStringLiteral("stack_storage.var_m8 = 1.5;");
    // A listing's or IR's names keep their dots.
    QCOMPARE(tokenRange(access, 3), (std::pair{0, 20}));
    QVERIFY(tokenOccurrences(access, QStringLiteral("var_m8")).isEmpty());
    // Pseudocode splits a member access and keeps a decimal number whole.
    QCOMPARE(tokenRange(access, 3, TokenDots::Split), (std::pair{0, 13}));
    QCOMPARE(tokenRange(access, 16, TokenDots::Split), (std::pair{14, 20}));
    QCOMPARE(tokenRange(access, 24, TokenDots::Split), (std::pair{23, 26}));
    QCOMPARE(tokenOccurrences(access, QStringLiteral("stack_storage"),
                              TokenDots::Split),
             (QVector<int>{0}));
    QCOMPARE(
        tokenOccurrences(access, QStringLiteral("var_m8"), TokenDots::Split),
        (QVector<int>{14}));
    StyledLine line;
    line.text = access;
    QCOMPARE(line.tokenAt(16), QStringLiteral("stack_storage.var_m8"));
    QCOMPARE(line.tokenAt(16, TokenDots::Split), QStringLiteral("var_m8"));
  }

  void unicodeCommentsKeepTheCodePrefixOnItsGrid() {
    // Use the same bundled fixed-width font as code views.
    QFont font = Theme::defaultCodeFont();
    font.setPointSize(10);
    const auto color = [](int role) {
      return QColor::fromHsv((role * 30) % 360, 160, 230);
    };
    const QString prefix =
        QStringLiteral("    return (uint32_t)input_value * 3 + 7; ");
    StyledLine plain;
    plain.text = prefix;
    StyledLine annotated;
    annotated.text =
        prefix + QString::fromUtf8("/* 本行注释 second * / line */");
    plain.spans = {{4, 6, 2, {}},   {11, 1, 10, {}}, {12, 8, 3, {}},
                   {20, 1, 10, {}}, {21, 11, 8, {}}, {33, 1, 10, {}},
                   {35, 1, 4, {}},  {37, 1, 10, {}}, {39, 1, 4, {}},
                   {40, 1, 10, {}}};
    annotated.spans = plain.spans;
    annotated.spans.append({int(prefix.size()),
                            int(annotated.text.size() - prefix.size()),
                            6,
                            {}});
    const auto baseline = plain.layout(font, 1, color).lineAt(0);
    const auto decorated = annotated.layout(font, 1, color).lineAt(0);
    QCOMPARE(baseline.position().y() + baseline.ascent(),
             decorated.position().y() + decorated.ascent());
    for (int at = 0; at <= prefix.size(); ++at)
      QVERIFY2(std::abs(baseline.cursorToX(at) - decorated.cursorToX(at)) < 0.1,
               qPrintable(QStringLiteral("Code column %1 moved: %2 -> %3")
                              .arg(at)
                              .arg(baseline.cursorToX(at))
                              .arg(decorated.cursorToX(at))));
    const auto render = [&](StyledLine &line) {
      QImage image(800, 40, QImage::Format_ARGB32_Premultiplied);
      image.fill(Qt::transparent);
      QPainter painter(&image);
      line.layout(font, 1, color).draw(&painter, QPointF());
      return image;
    };
    const int width = int(baseline.cursorToX(int(prefix.size())));
    QCOMPARE(render(annotated).copy(0, 0, width, 40),
             render(plain).copy(0, 0, width, 40));
  }

  void commandsHaveUniqueIdsAndUnambiguousShortcuts() {
    QMainWindow window;
    ActionRegistry registry;
    registry.buildMenus(window.menuBar(), [](QMenu *, const QString &) {});
    registry.buildToolbars(&window);
    QSet<QString> ids;
    QHash<QString, QString> keys;
    for (auto *action : registry.allActions()) {
      QVERIFY2(!ids.contains(action->objectName()),
               qPrintable(action->objectName()));
      ids.insert(action->objectName());
      QVERIFY2(!action->text().isEmpty(), qPrintable(action->objectName()));
      QVERIFY2(!action->icon().isNull(), qPrintable(action->objectName()));
      // Check aliases too: a view shortcut and a window shortcut can both
      // be active while an analysis view has focus.
      for (const auto &shortcut : action->shortcuts()) {
        const auto key = shortcut.toString(QKeySequence::PortableText);
        QVERIFY2(!key.isEmpty(), qPrintable(action->objectName()));
        QVERIFY2(!keys.contains(key),
                 qPrintable(key + QStringLiteral(": ") + keys.value(key) +
                            QStringLiteral(" and ") + action->objectName()));
        keys.insert(key, action->objectName());
      }
    }
    QCOMPARE(ids.size(), int(ActionId::Count));
    // Ordinary commands must be reachable from a menu.
    QSet<QAction *> reachable;
    std::function<void(QMenu *)> walk = [&](QMenu *menu) {
      for (auto *action : menu->actions()) {
        reachable.insert(action);
        if (action->menu())
          walk(action->menu());
      }
    };
    for (auto *action : window.menuBar()->actions())
      if (action->menu())
        walk(action->menu());
    // Patch is populated from the engine when opened. Its popup action and
    // dynamic inventory share the production table; fixed keys/filtering are
    // exercised by patchMenuUsesEngineChoicesAndFixedKeys below.
    reachable.insert(registry.action(ActionId::EditPatchMenu));
#define NEVERD_PATCH_ITEM(Id, Key, Kind)                                       \
  reachable.insert(registry.action(ActionId::Id));
#include "PatchMenu.def"
    // The menu opens Object Inspector once. Standalone file and folder
    // commands and manual recovery profiles remain in the palette only.
    const QSet<QAction *> outsideMenus{
        registry.action(ActionId::FileObjectInspector),
        registry.action(ActionId::FileObjectInspectorDirectory),
        registry.action(ActionId::FileLuaRecovery),
        registry.action(ActionId::FileJVMRecovery),
        registry.action(ActionId::FilePythonRecovery)};
    for (auto *action : registry.allActions())
      QVERIFY2(reachable.contains(action) != outsideMenus.contains(action),
               qPrintable(action->objectName()));
  }

  void toolbarButtonsKeepKeysInTooltips() {
    QMainWindow window;
    ActionRegistry registry;
    const auto toolbars = registry.buildToolbars(&window);
    int hinted = 0;
    for (auto *toolbar : toolbars)
      for (auto *action : toolbar->actions()) {
        auto *button =
            qobject_cast<QToolButton *>(toolbar->widgetForAction(action));
        if (!button)
          continue;
        QCOMPARE(button->toolButtonStyle(), Qt::ToolButtonIconOnly);
        if (action->shortcut().isEmpty())
          continue;
        ++hinted;
        QVERIFY(button->toolTip().contains(
            action->shortcut().toString(QKeySequence::NativeText)));
        QVERIFY(action->isShortcutVisibleInContextMenu());
      }
    QVERIFY(hinted > 10);
    auto *action = registry.action(ActionId::JumpEntry);
    QToolButton *entry = nullptr;
    for (auto *toolbar : toolbars)
      if (auto *button =
              qobject_cast<QToolButton *>(toolbar->widgetForAction(action)))
        entry = button;
    QVERIFY(entry);
    QVERIFY(entry->toolTip().contains(
        action->shortcut().toString(QKeySequence::NativeText)));
    // Translation and action updates preserve the compact toolbar.
    action->setShortcut(QKeySequence(Qt::Key_F12));
    registry.retranslate();
    action->setEnabled(false);
    QVERIFY(entry->toolTip().contains(QStringLiteral("F12")));
    QCOMPARE(entry->toolButtonStyle(), Qt::ToolButtonIconOnly);
    action->setShortcut({});
    QCOMPARE(entry->toolButtonStyle(), Qt::ToolButtonIconOnly);
  }

  void toolbarCommandsKeepTheirVisualHierarchy() {
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard([&theme, choice = theme.choice()] {
      theme.setChoice(choice);
      theme.apply();
    });
    QMainWindow window;
    ActionRegistry registry;
    const auto bars = registry.buildToolbars(&window);
    auto *focus = registry.buildFocusToolbar(&window);
    focus->hide();
    const auto tool = [&](ActionId id) -> QToolButton * {
      for (auto *bar : bars)
        if (auto *widget = bar->widgetForAction(registry.action(id)))
          return qobject_cast<QToolButton *>(widget);
      return nullptr;
    };
    const auto alpha = [](const QPixmap &pixmap) {
      return pixmap.toImage().convertToFormat(QImage::Format_Alpha8);
    };
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!captures.isEmpty()) {
      QVERIFY(QDir().mkpath(captures));
      window.resize(1120, 48);
      window.show();
      // An exposed but inactive window silently misses the keyboard ring.
      window.activateWindow();
      QVERIFY(QTest::qWaitForWindowActive(&window));
    }
    for (auto choice :
         {Theme::Choice::Dark, Theme::Choice::Light,
          Theme::Choice::HighContrastDark, Theme::Choice::HighContrastLight,
          Theme::Choice::System}) {
      theme.setChoice(choice);
      theme.apply();
      for (auto id :
           {ActionId::FileOpen, ActionId::JumpBack, ActionId::JumpForward,
            ActionId::JumpAnywhere, ActionId::SearchText,
            ActionId::ViewPseudocode, ActionId::ViewFunctions,
            ActionId::OptionsAnalyze, ActionId::OptionsCancel}) {
        auto *button = tool(id);
        QVERIFY(button);
        QCOMPARE(button->icon().cacheKey(),
                 registry.action(id)->icon().cacheKey());
        const auto *focused = focus->widgetForAction(registry.action(id));
        QVERIFY(focused);
        // Preserve the icon and its 24-pixel hover face. The area between
        // neighbors belongs to their targets, not to a row of tiny gaps.
        constexpr int side = ::neverd::limits::gui_config::kRowToolTarget;
        for (const QWidget *target :
             {static_cast<const QWidget *>(button), focused}) {
          const QSize room =
              target->minimumSizeHint().expandedTo(target->minimumSize());
          QVERIFY(room.width() >= side && room.height() >= side);
        }
      }
      // The directed jumps form one blue family. The actual lists keep
      // the hues of their tabs, not those of the jumps or the utilities.
      QHash<QString, QColor> families;
      for (const auto &[id, role] :
           {std::pair{ActionId::FileSave, "IconInline"},
            {ActionId::JumpFunction, "IconNavigation"},
            {ActionId::JumpByName, "IconNavigation"},
            {ActionId::JumpSegment, "IconNavigation"},
            {ActionId::JumpEntry, "IconNavigation"},
            {ActionId::SearchBytes, "IconSearch"},
            {ActionId::SearchNextText, "IconSearch"},
            {ActionId::ViewToggleGraph, "IconList"},
            {ActionId::ViewMedIR, "IconList"},
            {ActionId::ViewHex, "IconLibrary"},
            {ActionId::ViewNames, "IconTransform"},
            {ActionId::ViewStrings, "IconSearch"},
            {ActionId::ViewImports, "IconNavigation"},
            {ActionId::ViewExports, "IconTransform"},
            {ActionId::ViewSegments, "IconLibrary"},
            {ActionId::ViewLocalTypes, "IconNavigation"},
            {ActionId::JumpXrefsTo, "IconNavigation"},
            {ActionId::FileLoadSignatures, "IconInline"},
            {ActionId::OptionsPalette, "IconInline"},
            {ActionId::OptionsGeneral, "IconInline"}}) {
        auto *action = registry.action(id);
        auto *button = tool(id);
        auto *compact =
            qobject_cast<QToolButton *>(focus->widgetForAction(action));
        QVERIFY(button && compact);
        // Qt copies the shared action's icon again when its state changes.
        action->setEnabled(false);
        QVERIFY(!button->isEnabled() && !compact->isEnabled());
        const auto disabled = button->icon().pixmap(32, 32, QIcon::Disabled);
        QVERIFY(!disabled.isNull() && solidColors(disabled).isEmpty());
        QCOMPARE(alpha(disabled),
                 alpha(action->icon().pixmap(32, 32, QIcon::Disabled)));
        action->setEnabled(true);
        QCOMPARE(button->defaultAction(), action);
        QCOMPARE(compact->icon().cacheKey(), button->icon().cacheKey());
        const auto normal = button->icon().pixmap(32, 32);
        const auto on = button->icon().pixmap(32, 32, QIcon::Normal, QIcon::On);
        const auto command = action->icon().pixmap(32, 32);
        QCOMPARE(alpha(normal), alpha(command));
        QCOMPARE(normal.toImage() == command.toImage(), theme.highContrast());
        if (!theme.highContrast()) {
          const auto colors = solidColors(normal);
          QCOMPARE(colors.size(), 1);
          const auto ink = QColor::fromRgb(*colors.begin());
          const auto family = theme.chrome(QLatin1String(role));
          if (family == theme.chrome("IconInline")) {
            QCOMPARE(ink, family);
          } else {
            // Keep the hue but reduce chroma, not the stroke's opacity.
            const auto chroma = [](const QColor &c) {
              return std::max({c.red(), c.green(), c.blue()}) -
                     std::min({c.red(), c.green(), c.blue()});
            };
            QVERIFY2(qAbs(ink.hue() - family.hue()) <= 3, role);
            QVERIFY2(chroma(ink) >= chroma(family) * 0.5, role);
            QVERIFY2(chroma(ink) <= chroma(family) * 0.75, role);
            QCOMPARE(ink, families.value(role, ink));
            families.insert(role, ink);
          }
        }
        // A latched command regains its own color, not a transient hover.
        QCOMPARE(on.toImage(), command.toImage());
        QCOMPARE(button->icon().pixmap(32, 32, QIcon::Active).toImage(),
                 normal.toImage());
      }
      // The same glyph can be a neutral secondary tool in a panel.
      const auto inlineSearch = toolIcon("search_bytes").pixmap(32, 32);
      const auto grouped = tool(ActionId::SearchBytes)->icon().pixmap(32, 32);
      QCOMPARE(inlineSearch.toImage() == grouped.toImage(),
               theme.highContrast());
      if (!captures.isEmpty()) {
        QApplication::processEvents();
        const auto prefix = captures + "/toolbar-" + Theme::choiceName(choice);
        QVERIFY(window.grab().save(prefix + ".png"));
        auto *save = tool(ActionId::FileSave);
        auto *previous = tool(ActionId::JumpFunction);
        auto *jump = tool(ActionId::JumpByName);
        auto *search = tool(ActionId::SearchBytes);
        // Exercise a real Tab traversal, not a programmatic focus change.
        previous->setFocusPolicy(Qt::StrongFocus);
        jump->setFocusPolicy(Qt::StrongFocus);
        QWidget::setTabOrder(previous, jump);
        previous->setFocus(Qt::MouseFocusReason);
        save->setAttribute(Qt::WA_UnderMouse);
        const auto idleJump = jump->grab().toImage();
        QTest::keyClick(previous, Qt::Key_Tab);
        QVERIFY(jump->hasFocus());
        QVERIFY(jump->grab().toImage() != idleJump);
        search->setDown(true);
        auto *exports = registry.action(ActionId::ViewExports);
        exports->setEnabled(false);
        QVERIFY(window.grab().save(prefix + "-states.png"));
        exports->setEnabled(true);
        search->setDown(false);
        jump->clearFocus();
        save->setAttribute(Qt::WA_UnderMouse, false);
      }
    }
  }

  void commentKeysShareOneViewScopedAction() {
    QMainWindow window;
    auto *view = new QWidget(&window);
    view->setFocusPolicy(Qt::StrongFocus);
    auto *layout = new QVBoxLayout(view);
    auto *input = new QLineEdit(view);
    auto *editor = new QPlainTextEdit(view);
    layout->addWidget(input);
    layout->addWidget(editor);
    window.setCentralWidget(view);
    ActionRegistry registry;
    registry.buildMenus(window.menuBar(), [](QMenu *, const QString &) {});
    registry.attachViewShortcuts(view);
    auto *comment = registry.action(ActionId::EditRepeatableComment);
    QCOMPARE(comment->shortcuts(), QList({QKeySequence(Qt::Key_Semicolon),
                                          QKeySequence(Qt::Key_Slash)}));
    QCOMPARE(comment->shortcutContext(), Qt::WidgetWithChildrenShortcut);
    QVERIFY(comment->toolTip().contains(QStringLiteral(";, /")));
    QVERIFY(!registry.findChild<QAction *>(QStringLiteral("EditComment")));
    for (auto *action : registry.allActions())
      QVERIFY(!action->shortcuts().contains(QKeySequence(Qt::Key_Colon)));
    auto *menu = window.findChild<QMenu *>(QStringLiteral("menuComments"));
    QVERIFY(menu);
    QCOMPARE(menu->actions(), QList({comment}));
    QSignalSpy triggered(comment, &QAction::triggered);
    window.show();
    window.raise();
    window.activateWindow();
    const bool active = QTest::qWaitForWindowActive(&window);
    if (!active && QGuiApplication::platformName() == QLatin1String("cocoa"))
      QSKIP("Comment key dispatch requires a foreground Cocoa window.");
    QVERIFY(active);
    view->setFocus();
    QTRY_VERIFY(view->hasFocus());
    auto *handle = window.windowHandle();
    QTest::keyClick(handle, Qt::Key_Semicolon);
    QCOMPARE(triggered.size(), 1);
    QTest::keyClick(handle, Qt::Key_Slash);
    QCOMPARE(triggered.size(), 2);
    QTest::keyClick(handle, Qt::Key_Colon, Qt::ShiftModifier);
    QCOMPARE(triggered.size(), 2);
    input->setFocus();
    QTRY_VERIFY(input->hasFocus());
    QTest::keyClicks(input, ";/:");
    QCOMPARE(input->text(), QStringLiteral(";/:"));
    editor->setFocus();
    QTRY_VERIFY(editor->hasFocus());
    QTest::keyClicks(editor, ";/:");
    QCOMPARE(editor->toPlainText(), QStringLiteral(";/:"));
    QCOMPARE(triggered.size(), 2);
    view->setFocus();
    QTRY_VERIFY(view->hasFocus());
    comment->setEnabled(false);
    QTest::keyClick(handle, Qt::Key_Semicolon);
    QTest::keyClick(handle, Qt::Key_Slash);
    QCOMPARE(triggered.size(), 2);
  }

  void deepLinksTakeIdasFormAndRefuseWhatTheyCannotName() {
    // NeverD's links take IDA's form, and NeverD reads IDA's links.
    const auto link = [](const QString &text) {
      const ParsedLink parsed = parseDeepLink(text);
      return parsed.link ? *parsed.link : DeepLink{};
    };
    const DeepLink function = link(QStringLiteral(
        "neverd:///trojan%201.exe/functions?rva=0x1240&view=pseudocode"
        "&sha256=0123456789ABCDEF&from=chat"));
    QCOMPARE(function.scheme, QStringLiteral("neverd"));
    QCOMPARE(function.input, QStringLiteral("trojan 1.exe"));
    QCOMPARE(function.resource, LinkResource::Functions);
    QCOMPARE(function.rva, std::optional<Address>(0x1240));
    QCOMPARE(function.shownView(), LinkView::Pseudocode);
    QCOMPARE(function.sha256, QStringLiteral("0123456789abcdef"));
    QCOMPARE(function.address(0x400000), std::optional<Address>(0x401240));
    QVERIFY(function.namesHash(QStringLiteral("0123456789abcdef") +
                               QString(48, QLatin1Char('0'))));
    QVERIFY(!function.namesHash(QString(64, QLatin1Char('f'))));
    // A parameter another tool adds stays out of the link NeverD writes.
    QCOMPARE(formatDeepLink(function),
             QStringLiteral("neverd:///trojan%201.exe/functions?rva=0x1240"
                            "&view=pseudocode&sha256=0123456789abcdef"));
    const DeepLink ida = link(QStringLiteral(
        "ida://malware-samples/trojan1.i64/types?name=std%3A%3Astring"));
    QCOMPARE(ida.scheme, QStringLiteral("ida"));
    QCOMPARE(ida.source, QStringLiteral("malware-samples"));
    QCOMPARE(ida.resource, LinkResource::Types);
    QCOMPARE(ida.name, QStringLiteral("std::string"));
    QCOMPARE(ida.shownView(), LinkView::Types);
    QCOMPARE(
        link(QStringLiteral("ida://localhost/addresses?ea=4198400")).address(0),
        std::optional<Address>(0x401000));
    QVERIFY(link(QStringLiteral("ida://localhost/addresses?ea=1"))
                .source.isEmpty());
    QCOMPARE(link(QStringLiteral("neverd:///bookmarks?rva=0x10")).shownView(),
             LinkView::Disasm);
    // An address shows at its line of the pseudocode, which IDA's do not.
    QCOMPARE(link(QStringLiteral("neverd:///addresses?rva=0x10&view="
                                 "pseudocode"))
                 .shownView(),
             LinkView::Pseudocode);

    const auto refusal = [](const QString &text) {
      return parseDeepLink(text).error;
    };
    QVERIFY(!refusal(QStringLiteral("https://example.com/functions?rva=1"))
                 .isEmpty());
    QCOMPARE(refusal(QStringLiteral("neverd:///functions?rva=1&ea=2")),
             QStringLiteral("A link gives rva or ea, not both."));
    QCOMPARE(refusal(QStringLiteral("neverd:///functions")),
             QStringLiteral("functions links give their address with rva= "
                            "or ea=."));
    QCOMPARE(refusal(QStringLiteral("neverd:///types?rva=1")),
             QStringLiteral("A types link names its type with name=, not an "
                            "address."));
    QCOMPARE(refusal(QStringLiteral("neverd:///imports?rva=1&view=graph")),
             QStringLiteral("imports links show in imports, disasm, "
                            "hexdump, not in graph."));
    QCOMPARE(refusal(QStringLiteral("neverd:///functions?rva=-1")),
             QStringLiteral("rva is a number, decimal or after 0x, not "
                            "\"-1\"."));
    QVERIFY(!refusal(QStringLiteral("neverd:///functions?rva=1&sha256=12"))
                 .isEmpty());
    for (const int digits : {8, 16, 64})
      QVERIFY(
          parseDeepLink(QStringLiteral("neverd:///functions?rva=1&sha256=") +
                        QString(digits, QLatin1Char('a')))
              .link.has_value());
    for (const QString &hash :
         {QString(7, QLatin1Char('a')), QString(65, QLatin1Char('a')),
          QString(16, QLatin1Char('z'))})
      QVERIFY(
          !refusal(QStringLiteral("neverd:///functions?rva=1&sha256=") + hash)
               .isEmpty());
    QVERIFY(!refusal(QStringLiteral("neverd:///code?rva=1")).isEmpty());
    QVERIFY(!refusal(QStringLiteral("ida://ke.example.com/api/v1/buckets/b/"
                                    "assets/k"))
                 .isEmpty());
    QVERIFY(looksLikeDeepLink(QStringLiteral(" IDA:///functions?rva=1")));
    QVERIFY(!looksLikeDeepLink(QStringLiteral("/tmp/neverd.bin")));

    // IDA names a program's database after it.
    QVERIFY(
        linkNamesInput(QStringLiteral("foo.exe"), QStringLiteral("foo.exe")));
    QVERIFY(linkNamesInput(QStringLiteral("foo.exe.i64"),
                           QStringLiteral("foo.exe")));
    QVERIFY(
        linkNamesInput(QStringLiteral("foo.idb"), QStringLiteral("foo.exe")));
    QVERIFY(
        !linkNamesInput(QStringLiteral("bar.i64"), QStringLiteral("foo.exe")));
  }

  void aLinkGoesToTheWorkbenchThatHasItsProgram() {
    // As IDA's hcli routes a link: by the input's hash, else its name, else
    // to the only workbench with a program open.
    const QList<QJsonObject> instances{
        {{"loaded", false}},
        {{"loaded", true},
         {"input_name", "a.out"},
         {"sha256", QString(64, QLatin1Char('a'))}},
        {{"loaded", true},
         {"input_name", "b.out"},
         {"sha256", QString(64, QLatin1Char('b'))}}};
    const auto choose = [&](const QString &text,
                            const QList<QJsonObject> &among) {
      const ParsedLink parsed = parseDeepLink(text);
      return parsed.link ? chooseInstance(among, *parsed.link)
                         : InstanceChoice{};
    };
    QCOMPARE(
        choose(QStringLiteral("neverd:///b.out/functions?rva=1"), instances)
            .index,
        2);
    // The hash outranks a name the file no longer has.
    QCOMPARE(choose(QStringLiteral("neverd:///old.out/functions?rva=1"
                                   "&sha256=aaaaaaaa"),
                    instances)
                 .index,
             1);
    QCOMPARE(
        choose(QStringLiteral("neverd:///c.out/functions?rva=1"), instances)
            .index,
        -1);
    // A name match must not bypass an explicitly different build hash.
    QCOMPARE(choose(QStringLiteral("neverd:///a.out/functions?rva=1"
                                   "&sha256=cccccccc"),
                    instances)
                 .index,
             -1);
    const InstanceChoice unnamed =
        choose(QStringLiteral("neverd:///functions?rva=1"), instances);
    QCOMPARE(unnamed.index, -1);
    QVERIFY(unnamed.ambiguous);
    QCOMPARE(
        choose(QStringLiteral("neverd:///functions?rva=1"), instances.mid(0, 2))
            .index,
        1);
  }

  void relativeLinksDoNotWrap() {
    DeepLink relative;
    relative.rva = std::numeric_limits<Address>::max();
    QVERIFY(!relative.address(1));
    QCOMPARE(relative.address(0), relative.rva);
    relative.rva = 0;
    QCOMPARE(relative.address(std::numeric_limits<Address>::max()),
             std::optional<Address>(std::numeric_limits<Address>::max()));
  }

  void linkNumbersContainOnlyDigits() {
    for (const QString &number :
         {QStringLiteral("%091"), QStringLiteral("1%09"),
          QStringLiteral("%0a1"), QStringLiteral("1%0d"),
          QStringLiteral("0x%091")}) {
      const auto parsed =
          parseDeepLink(QStringLiteral("neverd:///addresses?ea=") + number);
      QVERIFY2(!parsed.link, qPrintable(number));
      QVERIFY(!parsed.error.isEmpty());
    }
  }

  void commandsKeepIdasShortcuts() {
    ActionRegistry registry;
    QSet<QAction *> shared;
    // Every key IDA gives a command, so that a command IDA does not have
    // takes none of them.
    QHash<QKeySequence, QString> idaCommands;
#define NEVERD_IDA_ACTION(IdaAction, Shortcut, NeverDAction)                   \
  {                                                                            \
    auto *action = registry.action(ActionId::NeverDAction);                    \
    const auto keys = idaKeys(QLatin1StringView(Shortcut));                    \
    QVERIFY2(keys.isEmpty() ? action->shortcut().isEmpty()                     \
                            : keys.contains(action->shortcut()),               \
             qPrintable(QStringLiteral("%1 has \"%2\", IDA's %3 \"%4\"")       \
                            .arg(action->objectName(),                         \
                                 action->shortcut().toString(                  \
                                     QKeySequence::PortableText),              \
                                 QLatin1StringView(IdaAction),                 \
                                 QLatin1StringView(Shortcut))));               \
    shared.insert(action);                                                     \
    for (const auto &key : keys)                                               \
      idaCommands.insert(key, QStringLiteral(IdaAction));                      \
  }
#define NEVERD_IDA_PLANNED(IdaAction, Shortcut, Group)                         \
  for (const auto &key : idaKeys(QLatin1StringView(Shortcut)))                 \
    idaCommands.insert(key, QStringLiteral(IdaAction));
#include "IdaActions.def"
    int patchOnly = 1; // NeverD's menu opener, whose free key is tested below.
#define NEVERD_PATCH_ITEM(Id, Key, Kind)                                       \
  if (!shared.contains(registry.action(ActionId::Id)))                         \
    ++patchOnly;
#include "PatchMenu.def"
    // NeverD has commands IDA has no counterpart of (the IR windows and their
    // references, recovery from other languages, comparison). The table must
    // still cover the great majority, so that a lost include or a dropped row
    // is noticed, without every new NeverD-only command moving the bound.
    QVERIFY(shared.size() > (int(ActionId::Count) - patchOnly) * 7 / 10);
    for (auto *action : registry.allActions())
      if (!shared.contains(action) && !action->shortcut().isEmpty())
        QVERIFY2(!idaCommands.contains(action->shortcut()),
                 qPrintable(action->objectName() +
                            QStringLiteral(" takes the key of IDA's ") +
                            idaCommands.value(action->shortcut())));
    // The spellings the table uses mean the keys Qt reads.
    QCOMPARE(idaKeys(QLatin1StringView("Ctrl-Shift-Down")),
             QList{QKeySequence(QStringLiteral("Ctrl+Shift+Down"))});
    QCOMPARE(idaKeys(QLatin1StringView("Enter")),
             QList{QKeySequence(Qt::Key_Return)});
    QCOMPARE(idaKeys(QLatin1StringView("sys(ZoomOut)")),
             QKeySequence::keyBindings(QKeySequence::ZoomOut));
  }

  void patchShortcutsDoNotTakeHexRaysKeys() {
    ActionRegistry registry;
    QSet<QKeySequence> keys;
#define NEVERD_HEXRAYS_KEY(Name, Key)                                          \
  keys.insert(QKeySequence(QStringLiteral(Key)));
#include "HexRaysShortcuts.def"
    QVERIFY(keys.contains(QKeySequence("Z")));
    const auto patch = registry.action(ActionId::EditPatchMenu)->shortcut();
    QCOMPARE(patch, QKeySequence("J"));
    QVERIFY(!keys.contains(patch));
    QCOMPARE(registry.action(ActionId::EditPatchedBytes)->shortcut(),
             QKeySequence("Ctrl+Alt+P"));
    QVERIFY(registry.action(ActionId::EditPatchAssemble)->shortcut().isEmpty());
  }

  void patchMenuUsesEngineChoicesAndFixedKeys() {
    ActionRegistry registry;
    QMenu menu;
    PatchMenu binding(&menu);
    registry.action(ActionId::EditPatchNop)
        ->setText(QString::fromUtf8("填充空指令"));
    QSignalSpy nop(registry.action(ActionId::EditPatchNop),
                   &QAction::triggered);
    QSignalSpy rename(registry.action(ActionId::EditRename),
                      &QAction::triggered);
    binding.fill(registry, {"nop", "bytes"});
    QCOMPARE(menu.actions().size(), 2);
    menu.show();
    QTest::keyClick(&menu, Qt::Key_N);
    QCOMPARE(rename.size(), 0);
    QTest::keyClick(&menu, Qt::Key_J);
    QCOMPARE(nop.size(), 1);
    QMenu pending;
    PatchMenu waiting(&pending);
    pending.show();
    QTest::keyClick(&pending, Qt::Key_J);
    waiting.fill(registry, {"nop"});
    QCOMPARE(nop.size(), 2);
  }

  void cancelledPatchMenuDiscardsItsPendingKey() {
    ActionRegistry registry;
    QMenu menu;
    PatchMenu binding(&menu);
    menu.addAction(QStringLiteral("Checking available patches"));
    QSignalSpy nop(registry.action(ActionId::EditPatchNop),
                   &QAction::triggered);
    menu.show();
    QTest::keyClick(&menu, Qt::Key_J);
    QTest::keyClick(&menu, Qt::Key_Escape);
    QVERIFY(!menu.isVisible());
    binding.fill(registry, {"nop"});
    QCOMPARE(nop.size(), 0);
  }

  void everyIconRenders() {
    QDirIterator icons(QStringLiteral(":/neverd/icons"),
                       {QStringLiteral("*.svg")});
    int count = 0;
    while (icons.hasNext()) {
      const auto name = QFileInfo(icons.next()).completeBaseName();
      const auto rendered = icon(name).pixmap(QSize(16, 16));
      QVERIFY2(!rendered.isNull(), qPrintable(name));
      ++count;
    }
    QVERIFY(count >= 60);
    QVERIFY(icon(QStringLiteral("no-such-icon")).isNull());
  }

  void iconsAreRecordedWithTheirSource() {
    QSet<QString> palette;
    QHash<QString, QString> groups, sources;
#define NEVERD_ICON_COLOR(Hex, Use) palette.insert(QStringLiteral(Hex));
#define NEVERD_ICON(Name, Group, Source)                                       \
  groups.insert(QStringLiteral(Name), QStringLiteral(#Group));                 \
  sources.insert(QStringLiteral(Name), QStringLiteral(Source));
#include "IconSet.def"
    // The icon engine paints currentColor in the group's color. Other
    // artwork keeps its recorded palette. Neither may include raster images,
    // text, external references, scripts or editor metadata.
    static const QRegularExpression Foreign(
        QStringLiteral("<image|<text|<foreignObject|<metadata|<script|href=|"
                       "url\\(|@import|style=|rgb\\(|inkscape:|sodipodi:"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression Color(QStringLiteral("#[0-9A-Fa-f]{3,8}"));
    static const QRegularExpression Paint(
        QStringLiteral("(?:fill|stroke|stop-color)=\"([^\"]*)\""));
    QSet<QString> files;
    QDirIterator icons(QStringLiteral(":/neverd/icons"),
                       {QStringLiteral("*.svg")});
    while (icons.hasNext()) {
      const QFileInfo info(icons.next());
      const auto name = info.completeBaseName();
      files.insert(name);
      QVERIFY2(groups.contains(name),
               qPrintable(name + QStringLiteral(" is not in IconSet.def")));
      if (groups.value(name) == QLatin1String("Brand"))
        continue;
      QFile file(info.filePath());
      QVERIFY(file.open(QIODevice::ReadOnly));
      const auto svg = QString::fromUtf8(file.readAll());
      // Control chrome takes the size of the part it draws, line glyphs the
      // 24 px grid they are drawn on, and an icon of NeverD's the 16 px grid.
      // A Codicon is as Microsoft published it, on 16 px or, for a few, on 24.
      const QSvgRenderer renderer(info.filePath());
      QVERIFY2(renderer.isValid(), qPrintable(name));
      const QRectF box = renderer.viewBoxF();
      if (groups.value(name) == QLatin1String("Glyph"))
        QVERIFY2(box.width() == 24 && box.height() == 24, qPrintable(name));
      else if (groups.value(name) != QLatin1String("Chrome"))
        QVERIFY2(
            (box.width() == 16 ||
             (box.width() == 24 &&
              sources.value(name).startsWith(QLatin1String("Codicons: ")))) &&
                box.width() == box.height(),
            qPrintable(name + QStringLiteral(" is not on the 16 px grid")));
      const auto foreign = Foreign.match(svg);
      QVERIFY2(!foreign.hasMatch(),
               qPrintable(name + QStringLiteral(": ") + foreign.captured()));
      const bool current = drawsInCurrentColor(sources.value(name));
      QVERIFY2(current == svg.contains(QStringLiteral("currentColor")),
               qPrintable(name + QStringLiteral(" is recorded as ") +
                          sources.value(name) +
                          QStringLiteral(", which does not match the colors "
                                         "it is drawn in")));
      // An icon that draws in currentColor needs a group that colors it.
      if (current)
        QVERIFY2(groups.value(name) != QLatin1String("Chrome") &&
                     groups.value(name) != QLatin1String("Glyph"),
                 qPrintable(name + QStringLiteral(" has no group color")));
      for (auto paints = Paint.globalMatch(svg); paints.hasNext();) {
        const auto paint = paints.next().captured(1);
        const bool listed = Color.match(paint).captured() == paint &&
                            palette.contains(paint.toUpper());
        QVERIFY2(
            paint == QLatin1String("none") ||
                (current ? paint == QLatin1String("currentColor") : listed),
            qPrintable(name + QStringLiteral(" paints ") + paint));
      }
    }
    for (auto it = groups.cbegin(); it != groups.cend(); ++it)
      QVERIFY2(files.contains(it.key()),
               qPrintable(it.key() + QStringLiteral(" is recorded but has no "
                                                    "file")));
    // Whose it is comes first: Microsoft's, JetBrains' or NeverD's.  None is
    // called original.
    for (auto it = sources.cbegin(); it != sources.cend(); ++it)
      QVERIFY2(drawsInCurrentColor(it.value()) ||
                   it.value().startsWith(QLatin1String("NeverD: ")),
               qPrintable(it.key() + QStringLiteral(" is recorded as ") +
                          it.value() +
                          QStringLiteral(", which names no owner")));
  }

  void theCodiconsLicenseShipsInTheExecutable() {
    // CC BY 4.0 asks for the license to travel with the icons, so the build
    // embeds its text beside them, with the note that names the release.
    QFile license(QStringLiteral(":/neverd/icons/Codicons-LICENSE.txt"));
    QVERIFY(license.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(license.readAll());
    QVERIFY(text.contains(QStringLiteral("Attribution 4.0 International")));
    QVERIFY(text.contains(QStringLiteral(
        "Creative Commons Attribution 4.0 International Public License")));
    QFile provenance(QStringLiteral(":/neverd/icons/README.md"));
    QVERIFY(provenance.open(QIODevice::ReadOnly));
    QVERIFY(QString::fromUtf8(provenance.readAll())
                .contains(QStringLiteral("@vscode/codicons")));
  }

  void everyColoredIconHasARoleInEveryTheme() {
    // Icons.cpp paints an icon in the role of its tone, else of its group.  A
    // tone that names no icon or no role would leave the icon in the plain
    // color, unseen, so the record is held to it here.
    QHash<QString, QString> groups, sources, tones;
#define NEVERD_ICON(Name, Group, Source)                                       \
  groups.insert(QStringLiteral(Name), QStringLiteral(#Group));                 \
  sources.insert(QStringLiteral(Name), QStringLiteral(Source));
#define NEVERD_ICON_TONE(Name, Tone)                                           \
  tones.insert(QStringLiteral(Name), QStringLiteral(#Tone));
#include "IconSet.def"
    for (auto it = tones.cbegin(); it != tones.cend(); ++it)
      QVERIFY2(groups.contains(it.key()),
               qPrintable(it.key() + QStringLiteral(" has a tone but is not "
                                                    "recorded")));
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    for (const auto mode :
         {Theme::Mode::Dark, Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight}) {
      theme.setMode(mode);
      for (auto it = groups.cbegin(); it != groups.cend(); ++it) {
        if (!drawsInCurrentColor(sources.value(it.key())))
          continue;
        const QString role =
            QStringLiteral("Icon") + tones.value(it.key(), it.value());
        QVERIFY2(theme.chrome(role).isValid(),
                 qPrintable(it.key() + QStringLiteral(" takes ") + role +
                            QStringLiteral(", which ChromeColors.def lacks in "
                                           "theme %1")
                                .arg(int(mode))));
      }
    }
  }

  void jumpCommandsHaveTheirOwnSilhouettes() {
    ActionRegistry actions;
    const auto shape = [&](ActionId id) {
      return actions.action(id)
          ->icon()
          .pixmap(16, 16)
          .toImage()
          .convertToFormat(QImage::Format_Alpha8);
    };
    QVERIFY(shape(ActionId::JumpFunction) != shape(ActionId::ViewFunctions));
    QVERIFY(shape(ActionId::JumpByName) != shape(ActionId::ViewNames));
    QVERIFY(shape(ActionId::JumpFunction) != shape(ActionId::JumpByName));
  }

  void commandsShareIconsWithTheirDestinations() {
    ActionRegistry actions;
    const auto key = [&](ActionId id) {
      return actions.action(id)->icon().cacheKey();
    };
    const auto tab = [](const char *name) {
      return icon(CodeView::iconNameOf(QLatin1String(name))).cacheKey();
    };
    QCOMPARE(key(ActionId::ViewLowIR), tab("low"));
    QCOMPARE(key(ActionId::ViewMedIR), tab("med"));
    QCOMPARE(key(ActionId::ViewHighIR), tab("high"));
    QCOMPARE(key(ActionId::ViewLLVMIR), tab("llvm"));
    QCOMPARE(key(ActionId::ViewLLVMC), tab("llvmc"));
    QCOMPARE(tab("source"), tab("fast"));
    QCOMPARE(key(ActionId::FileObjectInspector),
             key(ActionId::ViewObjectInspector));
    QVERIFY(key(ActionId::FileLineage) != key(ActionId::FileCompare));
    QVERIFY(key(ActionId::FilePythonRecovery) != key(ActionId::FileOpen));
    QVERIFY(key(ActionId::FilePackageReview) != key(ActionId::FileOpen));
    QVERIFY(key(ActionId::HelpIRReference) != key(ActionId::HelpContents));
    QVERIFY(key(ActionId::HelpX87Capabilities) !=
            key(ActionId::HelpInstruction));
  }

  void iconsTakeTheColorOfTheirGroup() {
    // One solid color per kind of command, the same icon following a change of
    // theme.  An icon is kept by name, as the workbench keeps it, so a color
    // left over from the theme before would show here.
    static const struct {
      const char *name;
      const char *role;
    } cases[] = {{"open", "IconFolder"},
                 {"folder", "IconFolder"},
                 {"folder_new", "IconFolder"},
                 {"patch", "IconEdit"},
                 {"back", "IconNavigation"},
                 {"forward", "IconNavigation"},
                 {"jump", "IconNavigation"},
                 {"bytes", "IconView"},
                 {"search_text", "IconSearch"},
                 {"functions", "IconList"},
                 {"function_thunk", "IconNavigation"},
                 {"segments", "IconLibrary"},
                 {"patch_nop", "IconLibrary"},
                 {"patch_assemble", "IconNavigation"},
                 {"patch_revert", "IconEdit"},
                 {"hex", "IconLibrary"},
                 {"jump_function", "IconList"},
                 {"jump_segment", "IconLibrary"},
                 {"jump_name", "IconTransform"},
                 {"ir_low", "IconLibrary"},
                 {"ir_med", "IconList"},
                 {"ir_high", "IconTransform"},
                 {"copy", "IconEdit"},
                 {"undo", "IconEdit"},
                 {"refresh", "IconEdit"},
                 {"save", "IconFile"},
                 {"close", "IconInline"},
                 {"exit", "IconInline"},
                 {"zoom_in", "IconSettings"},
                 {"zoom_out", "IconSettings"},
                 {"zoom_reset", "IconSettings"},
                 {"window_list", "IconList"},
                 {"analyze", "IconView"},
                 {"cancel", "IconAnalysis"},
                 {"function_library", "IconLibrary"},
                 {"options", "IconSettings"},
                 // Tones that differ from the group's.
                 {"function_create", "IconEdit"},
                 {"list_remove", "IconList"},
                 {"function_delete", "IconAnalysis"},
                 {"about", "IconNavigation"},
                 {"message_warning", "IconWarning"},
                 {"message_critical", "IconError"}};
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    for (int round = 0; round < 2; ++round) {
      for (const auto mode :
           {Theme::Mode::Dark, Theme::Mode::Light,
            Theme::Mode::HighContrastDark, Theme::Mode::HighContrastLight}) {
        theme.setMode(mode);
        for (const auto &icon_ : cases) {
          const QColor want = theme.chrome(QLatin1String(icon_.role));
          QVERIFY2(want.isValid(), icon_.role);
          // Large enough that a thin stroke covers whole pixels.
          const auto colors = solidColors(
              icon(QLatin1String(icon_.name)).pixmap(QSize(64, 64)));
          const QString what = QStringLiteral("%1 under theme %2")
                                   .arg(QLatin1String(icon_.name))
                                   .arg(int(mode));
          QVERIFY2(!colors.isEmpty(), qPrintable(what + " draws nothing"));
          QVERIFY2(describe(colors) == want.name(),
                   qPrintable(what + QStringLiteral(" is drawn in ") +
                              describe(colors) + QStringLiteral(", not ") +
                              want.name()));
        }
      }
    }
  }

  void rowIconsShareOnlyTheDrawingWithCommands() {
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    static const struct {
      const char *name;
      const char *commandTone;
      const char *rowTone;
    } cases[] = {{"folder", "Folder", "Folder"},
                 {"open", "Folder", "Folder"},
                 {"output_clear", "Analysis", "List"},
                 {"functions", "List", "List"},
                 {"imports", "Navigation", "Navigation"},
                 {"exports", "Transform", "Transform"},
                 {"palette_repeat", "Navigation", "Transform"},
                 {"segment", "List", "Library"},
                 {"data_item", "Library", "Library"},
                 {"strings", "Search", "Search"},
                 {"string_item", "List", "Search"},
                 {"names", "Transform", "Transform"},
                 {"xrefs", "Navigation", "Navigation"},
                 {"string_references", "Navigation", "Navigation"},
                 {"pathfinder", "Navigation", "Navigation"},
                 {"local_types", "Navigation", "Navigation"},
                 {"type_libraries", "Library", "Library"},
                 {"type_struct", "Navigation", "Navigation"},
                 {"type_typedef", "List", "Library"},
                 {"extensions", "Library", "Library"},
                 {"bookmark", "Edit", "Edit"},
                 {"search_text", "Search", "Search"},
                 {"patched_bytes", "List", "List"}};
    for (const auto &[name, commandTone, rowTone] : cases) {
      const auto command = icon(QLatin1String(name));
      const auto row = rowIcon(QLatin1String(name));
      for (auto mode :
           {Theme::Mode::Dark, Theme::Mode::Light,
            Theme::Mode::HighContrastDark, Theme::Mode::HighContrastLight}) {
        theme.setMode(mode);
        const auto full = command.pixmap(64, 64);
        const auto repeated = row.pixmap(64, 64);
        const auto tone =
            theme.chrome(QStringLiteral("RowIcon") + QLatin1String(rowTone));
        QVERIFY(tone.isValid());
        QCOMPARE(
            describe(solidColors(full)),
            theme.chrome(QStringLiteral("Icon") + QLatin1String(commandTone))
                .name());
        QCOMPARE(describe(solidColors(repeated)), tone.name());
        QCOMPARE(full.toImage().createAlphaMask(),
                 repeated.toImage().createAlphaMask());
        // High contrast uses the full tone of the row's own group.
        QCOMPARE(tone == theme.chrome(QStringLiteral("Icon") +
                                      QLatin1String(rowTone)),
                 theme.highContrast());
        QCOMPARE(describe(solidColors(row.pixmap(64, 64, QIcon::Selected))),
                 tone.name());
      }
    }
  }

  void selectedEntryPointsKeepTheirOwnColor() {
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    for (const auto mode :
         {Theme::Mode::Dark, Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight}) {
      theme.setMode(mode);
      const QIcon entry = icon(QStringLiteral("entry"));
      for (auto state : {QIcon::Normal, QIcon::Selected})
        QCOMPARE(describe(solidColors(entry.pixmap(64, 64, state))),
                 theme.chrome("IconNavigation").name());
    }
  }

  void aPluginIconKeepsItsColors() {
    // Only the workbench's own icons take the color of a group: a plugin's
    // drawing is shown as it made it, in every theme.
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("mark.svg"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QVERIFY(file.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" "
                       "height=\"16\" viewBox=\"0 0 16 16\"><rect width=\"16\" "
                       "height=\"16\" fill=\"#C03020\"/></svg>") > 0);
    file.close();
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    const QIcon mark = iconFromFile(path);
    QVERIFY(!mark.isNull());
    for (const auto mode :
         {Theme::Mode::Dark, Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight}) {
      theme.setMode(mode);
      for (const auto state : {QIcon::Normal, QIcon::Selected})
        QCOMPARE(describe(solidColors(mark.pixmap(QSize(16, 16), state))),
                 QColor(0xC0, 0x30, 0x20).name());
    }
  }

  void databaseSaveCanUseTheLastPoolThread() {
    QTemporaryDir directory, working;
    QVERIFY(directory.isValid() && working.isValid());
    const auto input = directory.filePath(QStringLiteral("pages.bin"));
    const auto database = ProjectDatabase::pathFor(input);
    // Several chunks, with a short final one. Keep their order observable.
    constexpr auto chunk = neverd::limits::support::kProjectDatabaseChunkBytes;
    QByteArray bytes(chunk, 'a');
    bytes.append(QByteArray(chunk, 'b'));
    bytes.append('c');
    QFile file(input);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), bytes.size());
    file.close();

    // Session saves on this pool. Compression must also work when the save
    // itself is the only task the pool can run.
    auto *pool = QThreadPool::globalInstance();
    const QScopeGuard restore([pool, previous = pool->maxThreadCount()] {
      pool->setMaxThreadCount(previous);
    });
    pool->setMaxThreadCount(1);
    auto saved = QtConcurrent::run(pool, [input, database] {
      return ProjectDatabase::save(database, input, {});
    });
    QTRY_VERIFY(saved.isFinished());
    QCOMPARE(saved.result(), QString());
    QString error;
    const auto restored =
        ProjectDatabase::unpack(database, working.path(), &error);
    QVERIFY2(!restored.isEmpty(), qPrintable(error));
    QFile copy(restored);
    QVERIFY(copy.open(QIODevice::ReadOnly));
    QCOMPARE(copy.readAll(), bytes);
  }

  void projectDatabaseRoundTrip() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    // More than one compression chunk, with incompressible content.
    QByteArray input(9 * 1024 * 1024 + 123, Qt::Uninitialized);
    QRandomGenerator generator(3389);
    for (auto &byte : input)
      byte = char(generator.bounded(256));
    const auto binary = directory.filePath(QStringLiteral("sample.bin"));
    const auto write = [](const QString &path, const QByteArray &bytes) {
      QDir().mkpath(QFileInfo(path).absolutePath());
      QFile file(path);
      return file.open(QIODevice::WriteOnly) &&
             file.write(bytes) == bytes.size();
    };
    QVERIFY(write(binary, input));
    QVERIFY(write(binary + ".neverd/annotations.json",
                  R"([{"addr":"0x10","text":"one"}])"));
    QVERIFY(write(binary + ".neverd/renames.json", "[]"));
    // Every table the worker keeps, and how a binary file is read.
    QVERIFY(write(binary + ".neverd/items.json",
                  R"([{"addr":"0x20","kind":"data","size":4}])"));
    QVERIFY(write(binary + ".neverd/load.json",
                  R"({"loader":"binary","processor":"x86_64"})"));
    const auto database = ProjectDatabase::pathFor(binary);
    QCOMPARE(database, binary + QStringLiteral(".nddb"));
    QVERIFY(ProjectDatabase::isDatabase(database));
    QCOMPARE(ProjectDatabase::save(
                 database, binary,
                 {{QStringLiteral("location"), R"({"address":"0x10"})"}}),
             QString());
    QVERIFY(QFileInfo::exists(database));
    QVERIFY(!QFileInfo::exists(database + QStringLiteral(".saving")));
    QString error;
    auto contents = ProjectDatabase::read(database, &error);
    QVERIFY2(contents, qPrintable(error));
    QCOMPARE(contents->inputName, QStringLiteral("sample.bin"));
    QCOMPARE(contents->inputSize, input.size());
    QCOMPARE(contents->inputSha256,
             QString::fromLatin1(
                 QCryptographicHash::hash(input, QCryptographicHash::Sha256)
                     .toHex()));
    QCOMPARE(contents->sidecars.size(), 4);
    QCOMPARE(contents->state.value(QStringLiteral("location")),
             QByteArray(R"({"address":"0x10"})"));

    // A second save updates sidecars and state in place.
    QVERIFY(write(binary + ".neverd/annotations.json",
                  R"([{"addr":"0x10","text":"two"}])"));
    QCOMPARE(ProjectDatabase::saveState(database,
                                        {{QStringLiteral("bookmarks"), "[]"}}),
             QString());
    QCOMPARE(ProjectDatabase::save(database, binary, {}), QString());
    contents = ProjectDatabase::read(database, &error);
    QVERIFY(contents->sidecars.value(QStringLiteral(".neverd-annotations.json"))
                .contains("two"));
    QCOMPARE(contents->state.value(QStringLiteral("bookmarks")),
             QByteArray("[]"));

    // Unpacking elsewhere restores the input and its sidecars exactly.
    QTemporaryDir elsewhere;
    const auto unpacked =
        ProjectDatabase::unpack(database, elsewhere.path(), &error);
    QVERIFY2(!unpacked.isEmpty(), qPrintable(error));
    QFile copy(unpacked);
    QVERIFY(copy.open(QIODevice::ReadOnly));
    QCOMPARE(copy.readAll(), input);
    QFile annotations(unpacked + ".neverd/annotations.json");
    QVERIFY(annotations.open(QIODevice::ReadOnly));
    QVERIFY(annotations.readAll().contains("two"));
    QFile items(unpacked + ".neverd/items.json");
    QVERIFY(items.open(QIODevice::ReadOnly));
    QVERIFY(items.readAll().contains("0x20"));
    QFile load(unpacked + ".neverd/load.json");
    QVERIFY(load.open(QIODevice::ReadOnly));
    QVERIFY(load.readAll().contains("x86_64"));
    QVERIFY(!QFileInfo::exists(unpacked + ".neverd/local/history.json"));

    // Damage is reported, never unpacked as a different input.
    {
      auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                          QStringLiteral("damage"));
      db.setDatabaseName(database);
      QVERIFY(db.open());
      QSqlQuery query(db);
      QVERIFY(query.exec(QStringLiteral(
          "UPDATE blobs SET data = X'00000001ff' WHERE chunk = 1")));
      db.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("damage"));
    QTemporaryDir damaged;
    QVERIFY(
        ProjectDatabase::unpack(database, damaged.path(), &error).isEmpty());
    QVERIFY(!error.isEmpty());
    QVERIFY(!QFileInfo::exists(damaged.filePath(QStringLiteral("sample.bin"))));

    // A database cannot name an input outside its directory.
    {
      auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                          QStringLiteral("escape"));
      db.setDatabaseName(database);
      QVERIFY(db.open());
      QSqlQuery query(db);
      QVERIFY(query.exec(QStringLiteral(
          "UPDATE meta SET value = '../escape.bin' WHERE key = 'input_name'")));
      db.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("escape"));
    QVERIFY(!ProjectDatabase::read(database, &error));
    QVERIFY(!ProjectDatabase::read(
        directory.filePath(QStringLiteral("missing.nddb")), &error));
  }

  void databaseRecoverySurvivesConsumedJournalAndRejectsConflictingPack() {
    QTemporaryDir directory, working;
    const auto binary = directory.filePath(QStringLiteral("recover.bin"));
    const auto write = [](const QString &path, const QByteArray &bytes) {
      QDir().mkpath(QFileInfo(path).absolutePath());
      QFile file(path);
      return file.open(QIODevice::WriteOnly) &&
             file.write(bytes) == bytes.size();
    };
    const auto read = [](const QString &path) {
      QFile file(path);
      return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    };
    QVERIFY(write(binary, "fixture"));
    QVERIFY(write(binary + ".neverd/annotations.json", "packed"));
    const auto database = ProjectDatabase::pathFor(binary);
    QCOMPARE(ProjectDatabase::save(database, binary, {}), QString());
    QString error;
    bool recovered = true;
    const auto input =
        ProjectDatabase::unpack(database, working.path(), &error, &recovered);
    QVERIFY2(!input.isEmpty(), qPrintable(error));
    QVERIFY(!recovered);
    const auto journal = input + ".neverd/local/journal.json";
    QVERIFY(write(journal, "pending worker transaction"));
    QVERIFY(write(input + ".neverd/annotations.json", "newest"));
    QCOMPARE(
        ProjectDatabase::unpack(database, working.path(), &error, &recovered),
        input);
    QVERIFY(recovered);
    QVERIFY(QFile::remove(journal));
    QCOMPARE(
        ProjectDatabase::unpack(database, working.path(), &error, &recovered),
        input);
    QVERIFY(recovered);
    QCOMPARE(read(input + ".neverd/annotations.json"), QByteArray("newest"));
    // A different writer changes the packed database while the recovery is
    // pending. Refuse to replace either copy of the edits.
    QVERIFY(write(binary + ".neverd/annotations.json", "other writer"));
    QCOMPARE(ProjectDatabase::save(database, binary, {}), QString());
    QVERIFY(
        ProjectDatabase::unpack(database, working.path(), &error, &recovered)
            .isEmpty());
    QCOMPARE(read(input + ".neverd/annotations.json"), QByteArray("newest"));
    // Explicit Discard retires the marker and allows the packed state back.
    QCOMPARE(ProjectDatabase::finishRecovery(input), QString());
    QCOMPARE(
        ProjectDatabase::unpack(database, working.path(), &error, &recovered),
        input);
    QVERIFY(!recovered);
    QCOMPARE(read(input + ".neverd/annotations.json"),
             QByteArray("other writer"));
  }

  void projectFilesPackWithTheProject() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto binary = directory.filePath(QStringLiteral("sample.bin"));
    const auto write = [](const QString &path, const QByteArray &bytes) {
      QDir().mkpath(QFileInfo(path).absolutePath());
      QFile file(path);
      return file.open(QIODevice::WriteOnly) &&
             file.write(bytes) == bytes.size();
    };
    const auto read = [](const QString &path) {
      QFile file(path);
      return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    };
    QVERIFY(write(binary, "\x90\xc3"));
    // The project's own files read like the worker's: two-space indents,
    // keys sorted, one final line break.
    // Bookmarks as the command line's bookmarks command keeps them: by
    // address, one at each, addresses in lowercase.
    const QJsonArray marks = ProjectDatabase::bookmarkFile(QJsonArray{
        QJsonObject{{"address", "0x1A"}, {"text", "later"}},
        QJsonObject{{"address", "0x9"}, {"text", QString::fromUtf8("标记")}},
        QJsonObject{{"address", "0x1a"}, {"text", "last"}, {"note", "kept"}}});
    QCOMPARE(ProjectDatabase::writeProjectFile(binary,
                                               ProjectDatabase::BookmarksSuffix,
                                               QJsonDocument(marks)),
             QString());
    QCOMPARE(read(binary + ".neverd/bookmarks.json"),
             QByteArray("[\n  {\n    \"addr\": \"0x9\",\n    \"name\": \"") +
                 QString::fromUtf8("标记").toUtf8() +
                 "\",\n    \"note\": \"\"\n  },\n  {\n    \"addr\": \"0x1a\",\n"
                 "    \"name\": \"last\",\n    \"note\": \"kept\"\n  }\n]\n");
    const auto rows = ProjectDatabase::bookmarkRows(
        ProjectDatabase::readProjectFile(binary,
                                         ProjectDatabase::BookmarksSuffix)
            ->array());
    QCOMPARE(rows.size(), 2);
    QCOMPARE(
        rows.at(1).toObject(),
        (QJsonObject{{"address", "0x1a"}, {"text", "last"}, {"note", "kept"}}));
    // No bookmarks read as the command line writes none, and an empty
    // member closes where it opens.
    const auto empty = directory.filePath(QStringLiteral("empty.bin"));
    QCOMPARE(ProjectDatabase::writeProjectFile(empty,
                                               ProjectDatabase::BookmarksSuffix,
                                               QJsonDocument(QJsonArray())),
             QString());
    QCOMPARE(read(empty + ".neverd/bookmarks.json"), QByteArray("[]\n"));
    QCOMPARE(ProjectDatabase::writeProjectFile(
                 empty, ProjectDatabase::DebugFilesSuffix,
                 QJsonDocument(QJsonObject{{"pdb", QJsonObject()},
                                           {"paths", QJsonArray()}})),
             QString());
    QCOMPARE(read(empty + ".neverd/debug.json"),
             QByteArray("{\n  \"paths\": [],\n  \"pdb\": {}\n}\n"));
    QVERIFY(!ProjectDatabase::readProjectFile(
        binary, ProjectDatabase::WorkbenchSuffix));
    QVERIFY(write(binary + ".neverd/debug.json", R"({"pdb":{"mode":"none"}})"));
    QVERIFY(write(binary + ".neverd/types.json", R"({"types":["struct T"]})"));
    QVERIFY(write(binary + ".neverd/items.json", "[]"));
    QVERIFY(write(
        binary + ".neverd/patches.json",
        R"([{"addr":"0x0","file_off":"0x0","va":"0x0","size":1,"original":"90","current":"cc","kind":"bytes"}])"));
    // A workbench file is the user's own; a database keeps its own state.
    QVERIFY(write(binary + ".neverd/local/workbench.json", "{}"));

    // Local types, bookmarks and debug files go into the database and come
    // back out of it.
    const auto database = ProjectDatabase::pathFor(binary);
    QCOMPARE(ProjectDatabase::save(database, binary, {}), QString());
    QString error;
    auto contents = ProjectDatabase::read(database, &error);
    QVERIFY2(contents, qPrintable(error));
    for (const char *suffix : {".neverd-types.json", ".neverd-bookmarks.json",
                               ".neverd-debug.json", ".neverd-items.json"})
      QVERIFY2(contents->sidecars.contains(QLatin1String(suffix)), suffix);
    QVERIFY(
        !contents->sidecars.contains(QStringLiteral(".neverd-workbench.json")));
    QVERIFY(contents->packedSuffixes.contains(
        QStringLiteral(".neverd-types.json")));
    QTemporaryDir elsewhere;
    const auto unpacked =
        ProjectDatabase::unpack(database, elsewhere.path(), &error);
    QVERIFY2(!unpacked.isEmpty(), qPrintable(error));
    QCOMPARE(read(unpacked + ".neverd/types.json"),
             read(binary + ".neverd/types.json"));
    QCOMPARE(read(unpacked + ".neverd/bookmarks.json"),
             read(binary + ".neverd/bookmarks.json"));
    QCOMPARE(read(unpacked + ".neverd/debug.json"),
             read(binary + ".neverd/debug.json"));
    QCOMPARE(read(unpacked + ".neverd/patches.json"),
             read(binary + ".neverd/patches.json"));

    // A database written before it named the files it packs packed no local
    // types: unpacking it keeps the types beside the input, while a table it
    // did pack and now lacks is removed.
    {
      auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                          QStringLiteral("legacy"));
      db.setDatabaseName(database);
      QVERIFY(db.open());
      QSqlQuery query(db);
      QVERIFY(query.exec(
          QStringLiteral("DELETE FROM meta WHERE key = 'sidecar_suffixes'")));
      QVERIFY(query.exec(QStringLiteral(
          "DELETE FROM sidecars WHERE suffix IN ('.neverd-types.json', "
          "'.neverd-items.json', '.neverd-bookmarks.json', "
          "'.neverd-debug.json')")));
      db.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("legacy"));
    contents = ProjectDatabase::read(database, &error);
    QVERIFY2(contents, qPrintable(error));
    QVERIFY(!contents->packedSuffixes.contains(
        QStringLiteral(".neverd-types.json")));
    QVERIFY(write(unpacked + ".neverd/types.json", "only copy"));
    QVERIFY(write(unpacked + ".neverd/items.json", "stale"));
    QCOMPARE(ProjectDatabase::unpack(database, elsewhere.path(), &error),
             unpacked);
    QCOMPARE(read(unpacked + ".neverd/types.json"), QByteArray("only copy"));
    QVERIFY(!QFileInfo::exists(unpacked + ".neverd/items.json"));
    QVERIFY(QFileInfo::exists(unpacked + ".neverd/bookmarks.json"));
  }

  void projectDatabaseIdentity() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto write = [](const QString &path, const QByteArray &bytes) {
      QDir().mkpath(QFileInfo(path).absolutePath());
      QFile file(path);
      return file.open(QIODevice::WriteOnly) &&
             file.write(bytes) == bytes.size();
    };
    const auto contents = [](const QString &path) {
      QFile file(path);
      return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    };
    const auto applicationId = [&](const QString &path) {
      return contents(path).mid(68, 4);
    };
    // Statements run on a SQLite file the way another application would.
    const auto sql = [](const QString &path, const QStringList &statements) {
      bool ok = false;
      {
        auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                            QStringLiteral("identity"));
        db.setDatabaseName(path);
        ok = db.open();
        for (const auto &statement : statements)
          ok = ok && QSqlQuery(db).exec(statement);
        db.close();
      }
      QSqlDatabase::removeDatabase(QStringLiteral("identity"));
      return ok;
    };
    // GeoPackage's application id, "GPKG".
    const auto otherId =
        QStringLiteral("PRAGMA application_id = %1").arg(0x47504B47);
    const auto binary = directory.filePath(QStringLiteral("sample.bin"));
    QVERIFY(write(binary, QByteArray(4096, '\x90')));
    const auto database = ProjectDatabase::pathFor(binary);
    QCOMPARE(ProjectDatabase::save(database, binary, {}), QString());
    QCOMPARE(applicationId(database), QByteArray("NDDB"));

    // The header, not the name, makes a database.
    const auto renamed = directory.filePath(QStringLiteral("project.sqlite"));
    QVERIFY(QFile::copy(database, renamed));
    QVERIFY(ProjectDatabase::isDatabase(renamed));
    QVERIFY(!ProjectDatabase::isDatabase(binary));
    QString error;
    QVERIFY2(ProjectDatabase::read(renamed, &error), qPrintable(error));
    const auto other = directory.filePath(QStringLiteral("other.sqlite"));
    QVERIFY(sql(other, {otherId, QStringLiteral("CREATE TABLE t(x)")}));
    QVERIFY(!ProjectDatabase::isDatabase(other));

    // A database written before the id was stamped still reads, and its next
    // write stamps the id.
    QVERIFY(sql(database, {QStringLiteral("PRAGMA application_id = 0")}));
    QCOMPARE(applicationId(database), QByteArray(4, '\0'));
    QVERIFY2(ProjectDatabase::read(database, &error), qPrintable(error));
    QCOMPARE(ProjectDatabase::saveState(database, {}), QString());
    QCOMPARE(applicationId(database), QByteArray("NDDB"));

    // Another application's SQLite file is neither read nor written, even
    // with a NeverD format row and the .nddb suffix.
    const auto foreign = directory.filePath(QStringLiteral("foreign.nddb"));
    QVERIFY(sql(foreign, {otherId,
                          QStringLiteral("CREATE TABLE meta(key TEXT PRIMARY "
                                         "KEY, value TEXT NOT NULL)"),
                          QStringLiteral("INSERT INTO meta VALUES('format', "
                                         "'1')")}));
    const auto foreignBytes = contents(foreign);
    QVERIFY(!ProjectDatabase::read(foreign, &error));
    QCOMPARE(error, QStringLiteral("NDDB: not a NeverD database"));
    QVERIFY(!ProjectDatabase::saveState(foreign, {}).isEmpty());
    QVERIFY(!ProjectDatabase::save(foreign, binary, {}).isEmpty());
    QCOMPARE(contents(foreign), foreignBytes);

    // Nor is a SQLite file without an id that NeverD did not write.
    const auto plain = directory.filePath(QStringLiteral("plain.nddb"));
    QVERIFY(sql(plain, {QStringLiteral("CREATE TABLE t(x)")}));
    const auto plainBytes = contents(plain);
    QCOMPARE(ProjectDatabase::save(plain, binary, {}),
             QStringLiteral("%1 is not a NeverD database.").arg(plain));
    QCOMPARE(contents(plain), plainBytes);
  }

  void loadDialogKeepsTheFileVisibleAndShowsOnlyRelevantFields() {
    const QString name = QStringLiteral("Gallery & Notes.exe");
    const QString path =
        QStringLiteral("/test/") + QString(160, 'a') + u'/' + name;
    const QJsonArray rows{QJsonObject{{"loader", "pe"},
                                      {"processor", "x86_64"},
                                      {"text", "PE"},
                                      {"loadable", true}},
                          QJsonObject{{"loader", "binary"},
                                      {"text", "Binary file"},
                                      {"loadable", true}},
                          QJsonObject{{"loader", "macho"},
                                      {"processor", "arm"},
                                      {"text", "Mach-O"},
                                      {"loadable", true}}};
    LoadFileDialog dialog(path, rows);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *list = dialog.findChild<QListWidget *>("loaders");
    auto *tree = dialog.findChild<QTreeWidget *>("processors");
    auto *base = dialog.findChild<QLineEdit *>("base");
    auto *platform = dialog.findChild<QComboBox *>("platform");
    auto *modes = dialog.findChild<QLineEdit *>("armFunctionModes");
    auto *file = dialog.findChild<QLabel *>("loadFileName");
    auto *summary = dialog.findChild<QLabel *>("loadProcessor");
    QVERIFY(list && tree && base && platform && modes);
    QVERIFY(!tree->isVisible() && !base->isVisible() && !platform->isVisible());
    QVERIFY(file && summary && summary->isVisible());
    QCOMPARE(file->textFormat(), Qt::PlainText);
    QCOMPARE(file->text(), name);
    QCOMPARE(file->toolTip(), path);
    QVERIFY(summary->text().contains("x86_64"));
    QVERIFY(!modes->isVisible());
    const int compact = dialog.height();
    list->setFocus();
    QTest::keyClick(list, Qt::Key_Down);
    QTRY_VERIFY(tree->isVisible() && base->isVisible() &&
                platform->isVisible());
    QVERIFY(!summary->isVisible());
    QVERIFY(dialog.height() > compact);
    base->setText("0x120");
    QTest::keyClick(list, Qt::Key_Up);
    QTRY_COMPARE(dialog.height(), compact);
    QVERIFY(!tree->isVisible() && summary->isVisible());
    QCOMPARE(dialog.row(), 0);
    list->setCurrentRow(2);
    QVERIFY(modes->isVisible() && !base->isVisible());
    QVERIFY(!summary->text().contains("x86_64"));
    list->setCurrentRow(1);
    QCOMPARE(base->text(), QStringLiteral("0x120"));
    QVERIFY(!modes->isVisible());
  }

  void loadDialogLeavesFiveWholeRowsForLongMemberNames() {
    const auto path = QStringLiteral("chapters/").repeated(14);
    QJsonArray rows;
    for (int i = 0; i < 7; ++i) {
      const auto name = path + QStringLiteral("part-%1.o").arg(i);
      rows.append(QJsonObject{
          {"loader", "archive"},
          {"archive_member", name},
          {"text",
           QStringLiteral("Member %1 of a static library: ELF64").arg(name)},
          {"processor", "x86_64"},
          {"loadable", true}});
    }
    LoadFileDialog dialog(QStringLiteral("/test/book.a"), rows);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *list = dialog.findChild<QListWidget *>("loaders");
    QVERIFY(list);
    QVERIFY(!list->horizontalScrollBar()->isVisible());
    QCOMPARE(list->horizontalScrollBar()->maximum(), 0);
    // Qt reports the natural, unelided width. The whole row height must
    // fit in the viewport, both initially and after keyboard scrolling.
    const auto visible = [list](int row) {
      const QRect rect = list->visualItemRect(list->item(row));
      return rect.height() > 0 && rect.top() >= 0 &&
             rect.bottom() < list->viewport()->height();
    };
    QVERIFY(visible(0));
    QVERIFY(visible(4));
    QVERIFY(list->item(4)->toolTip().contains(path + "part-4.o"));
    list->setFocus();
    QTest::keyClick(list, Qt::Key_End);
    QCOMPARE(dialog.options().archiveMember, QJsonValue(path + "part-6.o"));
    QTRY_VERIFY(visible(6));
  }

  void loadDialogReadsTheMemberItsRowNames() {
    // A static library's members, each a row of its own, and the binary
    // file row that names none.
    const QJsonArray rows{
        QJsonObject{{"loader", "archive"},
                    {"processor", "x86_64"},
                    {"text", "Member alpha.o of a static library: ELF64"},
                    {"archive_member", "alpha.o"},
                    {"loadable", true}},
        QJsonObject{{"loader", "archive"},
                    {"processor", "x86_64"},
                    {"text", "Member beta.o of a static library: ELF64"},
                    {"archive_member", "beta.o"},
                    {"loadable", true}},
        QJsonObject{
            {"loader", "binary"}, {"text", "Binary file"}, {"loadable", true}}};
    LoadFileDialog dialog(QStringLiteral("/test/libmembers.a"), rows);
    auto *list = dialog.findChild<QListWidget *>("loaders");
    QVERIFY(list);
    QCOMPARE(dialog.row(), 0);
    QCOMPARE(dialog.options().archiveMember, QJsonValue("alpha.o"));
    QVERIFY(dialog.options().loader.isEmpty());
    list->setCurrentRow(1);
    QCOMPARE(dialog.options().archiveMember, QJsonValue("beta.o"));
    list->setCurrentRow(2);
    QVERIFY(dialog.options().archiveMember.isUndefined());
    QCOMPARE(dialog.options().loader, QStringLiteral("binary"));
    // Reopened, the member the load read is chosen again.
    dialog.setOptions(
        QJsonObject{{"loader", "auto"}, {"archive_member", "beta.o"}}, true,
        true);
    QCOMPARE(dialog.row(), 1);
  }

  void loadDialogReadsTheViewItsRowNames() {
    // A hybrid PE image's rows, as the engine identifies them: its native
    // view, its x64 view, and the binary file row that names none.
    const QJsonArray rows{
        QJsonObject{{"loader", "pe"},
                    {"processor", "aarch64"},
                    {"bits", 64},
                    {"text", "Portable executable for ARM64EC (PE)"},
                    {"loadable", true}},
        QJsonObject{{"loader", "pe"},
                    {"processor", "x86_64"},
                    {"bits", 64},
                    {"text", "Portable executable for ARM64EC, x64 view (PE)"},
                    {"hybrid_view", "x64"},
                    {"loadable", true}},
        QJsonObject{
            {"loader", "binary"}, {"text", "Binary file"}, {"loadable", true}}};
    LoadFileDialog dialog(QStringLiteral("/test/hybrid.dll"), rows);
    auto *list = dialog.findChild<QListWidget *>("loaders");
    QVERIFY(list);
    QCOMPARE(dialog.row(), 0);
    QVERIFY(dialog.options().hybridView.isEmpty());
    QVERIFY(dialog.options().loader.isEmpty());
    list->setCurrentRow(1);
    QCOMPARE(dialog.options().hybridView, QStringLiteral("x64"));
    QVERIFY(dialog.options().loader.isEmpty());
    list->setCurrentRow(2);
    QVERIFY(dialog.options().hybridView.isEmpty());
    QCOMPARE(dialog.options().loader, QStringLiteral("binary"));
    // Reopened, the view the load read is chosen again, and a load of the
    // native view, which names none, its own row.
    dialog.setOptions(QJsonObject{{"loader", "auto"}, {"hybrid_view", "x64"}},
                      true, true);
    QCOMPARE(dialog.row(), 1);
    dialog.setOptions(QJsonObject{{"loader", "pe"}}, true, true);
    QCOMPARE(dialog.row(), 0);
  }

  void loadDialogChoosesThePreferredUniversalSlice() {
    // A universal Mach-O file lists every slice; the preferred one, the
    // host's own, starts chosen, and any slice can be chosen.
    const QJsonArray rows{
        QJsonObject{{"loader", "macho"},
                    {"processor", "x86_64"},
                    {"text", "Fat Mach-O file, 1. X86_64"},
                    {"macho_slice", "x86_64"},
                    {"loadable", true}},
        QJsonObject{{"loader", "macho"},
                    {"processor", "aarch64"},
                    {"text", "Fat Mach-O file, 2. ARM64E"},
                    {"macho_slice", "arm64e"},
                    {"preferred", true},
                    {"loadable", true}},
        QJsonObject{
            {"loader", "binary"}, {"text", "Binary file"}, {"loadable", true}}};
    LoadFileDialog dialog(QStringLiteral("/bin/ls"), rows);
    auto *list = dialog.findChild<QListWidget *>("loaders");
    QVERIFY(list);
    QCOMPARE(dialog.row(), 1);
    QCOMPARE(dialog.options().machoSlice, QStringLiteral("arm64e"));
    QVERIFY(list->item(0)->flags() & Qt::ItemIsEnabled);
    list->setCurrentRow(0);
    QCOMPARE(dialog.options().machoSlice, QStringLiteral("x86_64"));
    // Reopened, the slice the load read is chosen again.
    dialog.setOptions(QJsonObject{{"loader", "auto"}, {"macho_slice", "x86_64"}},
                      true, true);
    QCOMPARE(dialog.row(), 0);
  }

  void loadDialogOffersWhatTheEngineLoads() {
    // An ELF file NeverD loads, and the binary file it cannot load yet.
    const QJsonArray rows{
        QJsonObject{{"loader", "elf"},
                    {"text", "ELF64 for x86-64 (Shared object)"},
                    {"processor", "x86_64"},
                    {"loadable", true}},
        QJsonObject{{"loader", "binary"},
                    {"text", "Binary file"},
                    {"processor", ""},
                    {"loadable", false},
                    {"reason", "Loading a binary file is not supported yet"}}};
    LoadFileDialog dialog(QStringLiteral("/tmp/xxd"), rows);
    auto *loaders = dialog.findChild<QListWidget *>(QStringLiteral("loaders"));
    QVERIFY(loaders);
    QCOMPARE(loaders->count(), 2);
    QCOMPARE(loaders->item(0)->text(),
             QStringLiteral("ELF64 for x86-64 (Shared object) [elf]"));
    QCOMPARE(loaders->item(1)->text(), QStringLiteral("Binary file"));
    // The first loadable row is chosen; a row NeverD cannot load says why.
    QCOMPARE(dialog.row(), 0);
    QVERIFY(!(loaders->item(1)->flags() & Qt::ItemIsEnabled));
    QCOMPARE(loaders->item(1)->toolTip(),
             QStringLiteral("Loading a binary file is not supported yet"));
    // The header's processor shows, and cannot be changed.
    auto *processors =
        dialog.findChild<QTreeWidget *>(QStringLiteral("processors"));
    QVERIFY(processors && !processors->isEnabled());
    QVERIFY(processors->currentItem());
    QCOMPARE(processors->currentItem()->data(0, Qt::UserRole).toString(),
             QStringLiteral("x86_64"));
    // Loading reads debug information and analyzes in idle time by default.
    QVERIFY(dialog.options().debugInfo && dialog.options().analysis);
    dialog.findChild<QCheckBox *>(QStringLiteral("analysis"))
        ->setChecked(false);
    QVERIFY(!dialog.options().analysis);
    dialog.setIndicator(false);
    QVERIFY(!dialog.indicator());
    QVERIFY(dialog.findChild<QPushButton *>(QStringLiteral("ok"))->isEnabled());

    loaders->clearSelection();
    QCOMPARE(dialog.row(), -1);
    QCOMPARE(dialog.findChild<QLabel *>("note")->text(),
             QStringLiteral("Choose a format to load this file."));

    // A file no row can load offers nothing to accept, and says why.
    const QJsonArray mips{
        QJsonObject{{"loader", "elf"},
                    {"text", "ELF64 for MIPS (Executable)"},
                    {"processor", ""},
                    {"loadable", false},
                    {"reason", "NeverD has no MIPS processor"}},
        rows[1]};
    // A row a loader took for the file's name alone is never the default.
    const QJsonArray named{QJsonObject{{"loader", "evm"},
                                       {"text", "EVM bytecode"},
                                       {"processor", "evm"},
                                       {"loadable", true},
                                       {"by_name", true}},
                           rows[1]};
    LoadFileDialog byName(QStringLiteral("/tmp/firmware.bin"), named);
    QCOMPARE(byName.row(), -1);
    auto *accept = byName.findChild<QPushButton *>(QStringLiteral("ok"));
    QVERIFY(!accept->isEnabled());
    // The view may give the first row keyboard focus on show. A suggestion
    // based only on the file name still needs an explicit choice.
    auto *formats = byName.findChild<QListWidget *>("loaders");
    byName.show();
    QVERIFY(QTest::qWaitForWindowExposed(&byName));
    formats->setFocus(Qt::TabFocusReason);
    QTRY_VERIFY(formats->hasFocus());
    QCOMPARE(byName.row(), -1);
    QVERIFY(!accept->isEnabled());
    QTest::mouseClick(formats->viewport(), Qt::LeftButton, {},
                      formats->visualItemRect(formats->item(0)).center());
    QCOMPARE(byName.row(), 0);
    QVERIFY(accept->isEnabled());
    QCOMPARE(byName.options().loader, QStringLiteral("evm"));
    formats->clearSelection();
    QCOMPARE(byName.row(), -1);
    QVERIFY(!accept->isEnabled());
    formats->setCurrentRow(0);
    QCOMPARE(byName.row(), 0);
    QVERIFY(accept->isEnabled());

    LoadFileDialog refused(QStringLiteral("/tmp/mips"), mips);
    QCOMPARE(refused.row(), -1);
    QVERIFY(
        !refused.findChild<QPushButton *>(QStringLiteral("ok"))->isEnabled());
    QVERIFY(refused.findChild<QLabel *>(QStringLiteral("note"))
                ->text()
                .contains(QStringLiteral("NeverD has no MIPS processor")));
  }

  void loadDialogReadsABinaryFileAsTheUserSays() {
    // Data no header names: a binary file, read as the processor and at the
    // address the user picks.
    const QJsonArray rows{QJsonObject{{"loader", "binary"},
                                      {"text", "Binary file"},
                                      {"processor", ""},
                                      {"loadable", true}}};
    LoadFileDialog dialog(QStringLiteral("/tmp/firmware.bin"), rows);
    QCOMPARE(dialog.row(), 0);
    auto *processors =
        dialog.findChild<QTreeWidget *>(QStringLiteral("processors"));
    auto *accept = dialog.findChild<QPushButton *>(QStringLiteral("ok"));
    QVERIFY(processors->isEnabled());
    // No processor is assumed.
    QVERIFY(!accept->isEnabled());
    QTreeWidgetItem *aarch64 = nullptr, *evm = nullptr;
    for (int family = 0; family < processors->topLevelItemCount(); ++family)
      for (int child = 0;
           child < processors->topLevelItem(family)->childCount(); ++child) {
        auto *item = processors->topLevelItem(family)->child(child);
        const auto name = item->data(0, Qt::UserRole).toString();
        if (name == QLatin1String("aarch64"))
          aarch64 = item;
        if (name == QLatin1String("evm"))
          evm = item;
      }
    QVERIFY(aarch64 && evm);
    // Bytecode machines read no binary file.
    QVERIFY(!(evm->flags() & Qt::ItemIsEnabled));
    processors->setCurrentItem(aarch64);
    QVERIFY(accept->isEnabled());
    dialog.findChild<QLineEdit *>(QStringLiteral("base"))
        ->setText(QStringLiteral("0x80000"));
    const auto options = dialog.options();
    QCOMPARE(options.processor, QStringLiteral("aarch64"));
    QCOMPARE(options.base, quint64(0x80000));
    QCOMPARE(options.offset, quint64(0));
    QVERIFY(!options.entry);
    // A field that holds no number stops the load and says so.
    dialog.findChild<QLineEdit *>(QStringLiteral("entry"))
        ->setText(QStringLiteral("start"));
    QVERIFY(!accept->isEnabled());
    QVERIFY(dialog.findChild<QLabel *>(QStringLiteral("note"))
                ->text()
                .contains(QStringLiteral("start")));
    QCOMPARE(options.loader, QStringLiteral("binary"));
    // The platform is read from the code unless the user names one.
    auto *platform = dialog.findChild<QComboBox *>(QStringLiteral("platform"));
    QVERIFY(platform && platform->isEnabled());
    QVERIFY(options.platform.isEmpty());
    platform->setCurrentIndex(platform->findData(QStringLiteral("windows")));
    QCOMPARE(dialog.options().platform, QStringLiteral("windows"));
    // The processor picked last time is picked again.
    LoadFileDialog again(QStringLiteral("/tmp/firmware.bin"), rows);
    again.setBinaryProcessor(QStringLiteral("thumb"));
    QCOMPARE(again.options().processor, QStringLiteral("thumb"));
    QVERIFY(again.findChild<QPushButton *>(QStringLiteral("ok"))->isEnabled());
    // A loader the file's name alone suggests is never the default, and
    // reads the file only when the user chooses it.
    const QJsonArray named{QJsonObject{{"loader", "evm"},
                                       {"text", "EVM bytecode"},
                                       {"processor", "evm"},
                                       {"loadable", true},
                                       {"by_name", true}},
                           rows[0]};
    LoadFileDialog chosen(QStringLiteral("/tmp/firmware.bin"), named);
    QCOMPARE(chosen.row(), 1);
    chosen.findChild<QListWidget *>(QStringLiteral("loaders"))
        ->setCurrentRow(0);
    QCOMPARE(chosen.options().loader, QStringLiteral("evm"));
    QVERIFY(!chosen.findChild<QComboBox *>(QStringLiteral("platform"))
                 ->isEnabled());
    QVERIFY(chosen.options().processor.isEmpty());
    QVERIFY(chosen.findChild<QPushButton *>(QStringLiteral("ok"))->isEnabled());
  }

  void loadDialogPreselectsTheProcessorTheBytesName() {
    const auto binaryRow = [](QJsonObject identified) {
      identified.insert("loader", "binary");
      identified.insert("text", "Binary file");
      identified.insert("processor", "");
      identified.insert("loadable", true);
      return QJsonArray{identified};
    };
    // The bytes read as ARM64 beat the processor picked for another file,
    // and keeping it lets the engine record it as read.
    LoadFileDialog dialog(
        QStringLiteral("/tmp/firmware.bin"),
        binaryRow(
            {{"guesses", QJsonArray{QJsonObject{{"isa", "aarch64"},
                                                {"name", "ARM64 (AArch64)"},
                                                {"processor", "aarch64"},
                                                {"share", 0.97}}}},
             {"code_share", 0.6},
             {"status", "settled"},
             {"detected", "aarch64"},
             {"evidence", "ARM64 (AArch64) 97% of the code"}}));
    dialog.setBinaryProcessor(QStringLiteral("thumb"));
    QCOMPARE(dialog.options().processor, QStringLiteral("auto"));
    QVERIFY(dialog.findChild<QPushButton *>(QStringLiteral("ok"))->isEnabled());
    QVERIFY(dialog.findChild<QLabel *>(QStringLiteral("note"))
                ->text()
                .contains(QStringLiteral("ARM64")));
    // Another processor, chosen, is the user's.
    auto *processors =
        dialog.findChild<QTreeWidget *>(QStringLiteral("processors"));
    for (int family = 0; family < processors->topLevelItemCount(); ++family)
      for (int child = 0;
           child < processors->topLevelItem(family)->childCount(); ++child) {
        auto *item = processors->topLevelItem(family)->child(child);
        if (item->data(0, Qt::UserRole).toString() == QLatin1String("x86_64"))
          processors->setCurrentItem(item);
      }
    QCOMPARE(dialog.options().processor, QStringLiteral("x86_64"));

    // A set NeverD cannot decode preselects nothing and says what it is.
    LoadFileDialog foreign(
        QStringLiteral("/tmp/router.bin"),
        binaryRow({{"guesses",
                    QJsonArray{QJsonObject{{"isa", "mips"},
                                           {"name", "MIPS big-endian (32-bit)"},
                                           {"processor", ""},
                                           {"share", 0.94}}}},
                   {"code_share", 0.7},
                   {"status", "settled"},
                   {"detected", ""},
                   {"evidence", "MIPS big-endian (32-bit) 94% of the code"}}));
    QVERIFY(
        !foreign.findChild<QPushButton *>(QStringLiteral("ok"))->isEnabled());
    QVERIFY(foreign.findChild<QLabel *>(QStringLiteral("note"))
                ->text()
                .contains(QStringLiteral("NeverD cannot decode")));

    // A family whose instructions do not tell its width names both sets.
    LoadFileDialog wide(
        QStringLiteral("/tmp/dump.bin"),
        binaryRow(
            {{"guesses", QJsonArray{QJsonObject{{"isa", "x86"},
                                                {"name", "Intel x86 (32-bit)"},
                                                {"processor", "x86"},
                                                {"share", 0.6}},
                                    QJsonObject{{"isa", "x86_64"},
                                                {"name", "x86-64"},
                                                {"processor", "x86_64"},
                                                {"share", 0.4}}}},
             {"status", "width_unclear"},
             {"detected", ""}}));
    const QString both =
        wide.findChild<QLabel *>(QStringLiteral("note"))->text();
    QVERIFY(both.contains(QStringLiteral("Intel x86 (32-bit)")) &&
            both.contains(QStringLiteral("x86-64")));
    QVERIFY(!wide.findChild<QPushButton *>(QStringLiteral("ok"))->isEnabled());

    // Code whose instructions start two bytes into its words reads from
    // there.
    LoadFileDialog shifted(
        QStringLiteral("/tmp/carved.bin"),
        binaryRow(
            {{"guesses", QJsonArray{QJsonObject{{"isa", "aarch64"},
                                                {"name", "ARM64 (AArch64)"},
                                                {"processor", "aarch64"},
                                                {"share", 1.0}}}},
             {"status", "settled"},
             {"code_unit", 4},
             {"code_offset", 2},
             {"detected", "aarch64"},
             {"evidence", "ARM64 (AArch64) 100% of the code"}}));
    QCOMPARE(shifted.findChild<QLineEdit *>(QStringLiteral("offset"))->text(),
             QStringLiteral("0x2"));
    QCOMPARE(shifted.options().offset, quint64(2));
    QCOMPARE(shifted.options().processor, QStringLiteral("auto"));

    // Bytes that look like no known code say so.
    LoadFileDialog data(QStringLiteral("/tmp/data.bin"),
                        binaryRow({{"guesses", QJsonArray()},
                                   {"status", "no_code"},
                                   {"detected", ""}}));
    QVERIFY(data.findChild<QLabel *>(QStringLiteral("note"))
                ->text()
                .startsWith(QStringLiteral("No part of the file")));

    // A Cortex-M vector table says where the code runs.
    LoadFileDialog firmware(
        QStringLiteral("/tmp/stm32.bin"),
        binaryRow(
            {{"guesses", QJsonArray()},
             {"code_share", 0.0},
             {"detected", "thumb"},
             {"evidence", "a Cortex-M vector table at the start"},
             {"fingerprint", QJsonObject{{"name", "Cortex-M vector table"},
                                         {"processor", "thumb"},
                                         {"entry", "0x8000040"},
                                         {"base", "0x8000000"}}}}));
    QCOMPARE(firmware.findChild<QLineEdit *>(QStringLiteral("base"))->text(),
             QStringLiteral("0x8000000"));
    QCOMPARE(firmware.findChild<QLineEdit *>(QStringLiteral("entry"))->text(),
             QStringLiteral("0x8000040"));
    QCOMPARE(firmware.options().processor, QStringLiteral("auto"));
    QCOMPARE(firmware.options().base, quint64(0x8000000));
  }

  void dockSeparatorsAreHairlines() {
    auto &theme = Theme::instance();
    theme.setMode(Theme::Mode::Dark);
    theme.apply();
    DockPair pair;
    QVERIFY(QTest::qWaitForWindowExposed(&pair.window));
    // The docks' contents meet at a one-pixel gap, with no frame of their own.
    const QRect left = pair.contentRect(pair.left);
    const QRect right = pair.contentRect(pair.right);
    const int gap = left.right() + 1;
    QCOMPARE(right.left(), gap + 1);
    QCOMPARE(pair.pixel(gap), theme.chrome(QStringLiteral("DockSeparator")));
    QCOMPARE(pair.pixel(gap - 1), DockPair::LeftColor);
    QCOMPARE(pair.pixel(gap + 1), DockPair::RightColor);
    // The separator's grab area spreads two pixels over either neighbor.
    auto *separator = pair.separator();
    QVERIFY(separator);
    QCOMPARE(separator->mapTo(&pair.window, QPoint()).x(), gap - 2);
    QCOMPARE(separator->width(), 5);

    theme.setMode(Theme::Mode::Light);
    QCOMPARE(pair.pixel(gap), theme.chrome(QStringLiteral("DockSeparator")));
    theme.setMode(Theme::Mode::Dark);
  }

  void dockSeparatorsLightUpWhileHoveredOrDragged() {
    auto &theme = Theme::instance();
    theme.setMode(Theme::Mode::Dark);
    theme.apply();
    DockPair pair;
    QVERIFY(QTest::qWaitForWindowExposed(&pair.window));
    auto *separator = pair.separator();
    QVERIFY(separator);
    const int gap = pair.contentRect(pair.left).right() + 1;
    const QColor hover = theme.chrome(QStringLiteral("ResizeTrack"));
    const QPoint hairline(2, separator->height() / 2);

    // A pointer that only crosses the separator leaves it alone.
    QEnterEvent enter(hairline, separator->mapTo(&pair.window, hairline),
                      separator->mapToGlobal(hairline));
    QCoreApplication::sendEvent(separator, &enter);
    QCOMPARE(pair.pixel(gap - 1), DockPair::LeftColor);
    // One that rests on it lights a bar over the hairline and its neighbors.
    QTRY_COMPARE(pair.pixel(gap - 1), hover);
    QCOMPARE(pair.pixel(gap), hover);
    QCOMPARE(pair.pixel(gap + 1), hover);
    QCOMPARE(pair.pixel(gap - 2), DockPair::LeftColor);
    QEvent leave(QEvent::Leave);
    QCoreApplication::sendEvent(separator, &leave);
    QTRY_COMPARE(pair.pixel(gap),
                 theme.chrome(QStringLiteral("DockSeparator")));
    QCOMPARE(pair.pixel(gap - 1), DockPair::LeftColor);

    // Dragging moves the gap with the pointer and keeps the bar lit.  On
    // Windows the layout asks the system whether the button is really down,
    // and a synthesized press is not.
#ifndef Q_OS_WIN
    const int width = pair.left->widget()->width();
    QTest::mousePress(separator, Qt::LeftButton, {}, hairline);
    QTest::mouseMove(separator, hairline + QPoint(40, 0));
    QTest::mouseRelease(separator, Qt::LeftButton, {}, hairline);
    QCOMPARE(pair.left->widget()->width(), width + 40);
    QTRY_COMPARE(pair.pixel(gap + 40), hover);
#endif
  }

  void floatingWindowsTakeTheThemeOutline() {
    auto &theme = Theme::instance();
    theme.setMode(Theme::Mode::Dark);
    theme.apply();
    auto dock = std::unique_ptr<KDDockWidgets::QtWidgets::DockWidget>(
        DockPair::dock("floating", DockPair::LeftColor));
    dock->show();
    QWidget *window = dock->QWidget::window();
    QVERIFY(window != dock.get());
    QVERIFY(QTest::qWaitForWindowExposed(window));
    const auto capture = window->grab().toImage();
    const int edge = window->contentsMargins().left();
    QVERIFY(edge > 0);
    const int row = capture.height() / 2;
    QVERIFY(capture.pixelColor(0, row).alpha() <
            capture.pixelColor(qRound(edge * capture.devicePixelRatio()), row)
                .alpha());
  }

  void tabsShowCloseButtonsWhenCurrentOrHovered() {
    auto &theme = Theme::instance();
    theme.setMode(Theme::Mode::Dark);
    theme.apply();
    DockPair pair;
    pair.right->addDockWidgetAsTab(
        DockPair::dock("tabbed", DockPair::LeftColor));
    QVERIFY(QTest::qWaitForWindowExposed(&pair.window));
    QTabBar *bar = nullptr;
    for (auto *candidate : pair.window.findChildren<QTabBar *>())
      if (candidate->count() == 2)
        bar = candidate;
    QVERIFY(bar);
    const auto side =
        static_cast<QTabBar::ButtonPosition>(bar->style()->styleHint(
            QStyle::SH_TabBar_CloseButtonPosition, nullptr, bar));
    const int current = bar->currentIndex();
    const int other = 1 - current;
    const auto closable = [&](int index) {
      return bar->tabButton(index, side)->isVisible();
    };
    QVERIFY(closable(current));
    QVERIFY(!closable(other));

    // A hovered tab shows its button in the room it kept.
    const QRect room = bar->tabRect(other);
    const QPointF center = room.center();
    QHoverEvent hover(QEvent::HoverMove, center, bar->mapToGlobal(center),
                      center);
    QCoreApplication::sendEvent(bar, &hover);
    QVERIFY(closable(other));
    QCOMPARE(bar->tabRect(other), room);
    QHoverEvent leave(QEvent::HoverLeave, QPointF(-1, -1), QPointF(-1, -1),
                      center);
    QCoreApplication::sendEvent(bar, &leave);
    QVERIFY(!closable(other));

    // The button moves with the current tab.
    bar->setCurrentIndex(other);
    QVERIFY(closable(other));
    QVERIFY(!closable(current));
  }

  void mnemonicsShowWhileAltIsHeld() {
    auto &theme = Theme::instance();
    theme.setMode(Theme::Mode::Dark);
    theme.apply();
    QLabel label(QStringLiteral("&Address"));
    label.show();
    const auto underlined = [&] {
      return label.style()->styleHint(QStyle::SH_UnderlineShortcut, nullptr,
                                      &label);
    };
    QCOMPARE(underlined(), 0);
    QKeyEvent press(QEvent::KeyPress, Qt::Key_Alt, Qt::AltModifier);
    QKeyEvent release(QEvent::KeyRelease, Qt::Key_Alt, Qt::NoModifier);
    QCoreApplication::sendEvent(&label, &press);
    QCOMPARE(underlined(), 1);
    QCoreApplication::sendEvent(&label, &release);
    QCOMPARE(underlined(), 0);

    // A menu that Alt opened keeps them until it closes.
    QCoreApplication::sendEvent(&label, &press);
    QMenu menu;
    menu.addAction(QStringLiteral("&Open"));
    menu.popup(label.mapToGlobal(QPoint()));
    QVERIFY(QTest::qWaitForWindowExposed(&menu));
    QCoreApplication::sendEvent(&label, &release);
    QCOMPARE(underlined(), 1);
    menu.hide();
    QTRY_COMPARE(underlined(), 0);

    // An Alt whose release went elsewhere ends with the next plain input.
    QCoreApplication::sendEvent(&label, &press);
    QMouseEvent move(QEvent::MouseMove, QPointF(3, 3),
                     label.mapToGlobal(QPointF(3, 3)), Qt::NoButton,
                     Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&label, &move);
    QCOMPARE(underlined(), 0);
  }

  void windowFrameResizesFromEdgesAndCorners() {
    // The visible window spans [10, 390) x [10, 290) inside its shadow.
    const QSize size(400, 300);
    const QMargins shadow(10, 10, 10, 10);
    const auto at = [&](int x, int y) {
      return WindowFrame::edgesAt(QPoint(x, y), size, shadow);
    };
    QCOMPARE(at(200, 150), Qt::Edges());
    QCOMPARE(at(2, 150), Qt::Edges(Qt::LeftEdge));
    QCOMPARE(at(12, 150), Qt::Edges(Qt::LeftEdge));
    QCOMPARE(at(16, 150), Qt::Edges(Qt::LeftEdge));
    QCOMPARE(at(18, 150), Qt::Edges());
    QCOMPARE(at(395, 150), Qt::Edges(Qt::RightEdge));
    QCOMPARE(at(200, 5), Qt::Edges(Qt::TopEdge));
    QCOMPARE(at(200, 292), Qt::Edges(Qt::BottomEdge));
    QCOMPARE(at(5, 5), Qt::TopEdge | Qt::LeftEdge);
    // A 24 px face centered in a 36 px title slot starts at pixel 6.
    // Both trailing corners (LTR and RTL) must click, not start a resize.
    QCOMPARE(at(16, 28), Qt::Edges());
    QCOMPARE(at(383, 28), Qt::Edges());
    QCOMPARE(at(372, 16), Qt::Edges());
    QCOMPARE(at(372, 15), Qt::Edges(Qt::TopEdge));
    QCOMPARE(at(384, 28), Qt::Edges(Qt::RightEdge));
    // Within a corner's reach an edge resizes both ways.
    QCOMPARE(at(12, 20), Qt::TopEdge | Qt::LeftEdge);
    QCOMPARE(at(380, 292), Qt::BottomEdge | Qt::RightEdge);
    // Without a shadow the edges lie just inside the window.
    QCOMPARE(WindowFrame::edgesAt(QPoint(1, 150), size, QMargins()),
             Qt::Edges(Qt::LeftEdge));
    QCOMPARE(WindowFrame::edgesAt(QPoint(6, 150), size, QMargins()),
             Qt::Edges(Qt::LeftEdge));
    QCOMPARE(WindowFrame::edgesAt(QPoint(8, 150), size, QMargins()),
             Qt::Edges());
  }

  void windowFrameLeavesScrollbarsClickable_data() {
    QTest::addColumn<int>("edge");
    QTest::newRow("left") << int(Qt::LeftEdge);
    QTest::newRow("right") << int(Qt::RightEdge);
    QTest::newRow("top") << int(Qt::TopEdge);
    QTest::newRow("bottom") << int(Qt::BottomEdge);
  }

  void windowFrameLeavesScrollbarsClickable() {
    QFETCH(int, edge);
    QWidget window;
    QVERIFY(WindowFrame::attach(window));
    window.resize(400, 300);
    const int shadow = ::neverd::limits::gui_config::kWindowFrameShadowExtent;
    const bool vertical = edge == Qt::LeftEdge || edge == Qt::RightEdge;
    struct ScrollBar : QScrollBar {
      using QScrollBar::initStyleOption;
      using QScrollBar::QScrollBar;
    } scrollbar(vertical ? Qt::Vertical : Qt::Horizontal, &window);
    scrollbar.setRange(0, 100);
    scrollbar.setPageStep(20);
    const QRect visible =
        window.rect().adjusted(shadow, shadow, -shadow, -shadow);
    scrollbar.setGeometry(
        vertical
            ? QRect(edge == Qt::LeftEdge ? visible.left()
                                         : visible.right() - 11,
                    visible.top() + 30, 12, visible.height() - 60)
            : QRect(visible.left() + 30,
                    edge == Qt::TopEdge ? visible.top() : visible.bottom() - 11,
                    visible.width() - 60, 12));
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const QRect original = window.geometry();
    QPoint point = scrollbar.geometry().center();
    if (edge == Qt::LeftEdge)
      point.setX(scrollbar.geometry().left() + 1);
    else if (edge == Qt::RightEdge)
      point.setX(scrollbar.geometry().right() - 1);
    else if (edge == Qt::TopEdge)
      point.setY(scrollbar.geometry().top() + 1);
    else
      point.setY(scrollbar.geometry().bottom() - 1);
    QVERIFY(WindowFrame::edgesAt(point, window.size(),
                                 QMargins(shadow, shadow, shadow, shadow)));
    // Deliver through QWindow, where the frame used to consume the press
    // before QWidget could dispatch it to this scrollbar.
    QTest::mouseClick(window.windowHandle(), Qt::LeftButton, {}, point);
    QVERIFY(scrollbar.value() > 0);
    QCOMPARE(window.geometry(), original);
    QVERIFY(QWidget::mouseGrabber() != &window);

    scrollbar.setValue(0);
    QStyleOptionSlider option;
    scrollbar.initStyleOption(&option);
    const QRect thumb = scrollbar.style()->subControlRect(
        QStyle::CC_ScrollBar, &option, QStyle::SC_ScrollBarSlider, &scrollbar);
    if (vertical)
      point.setY(scrollbar.y() + thumb.center().y());
    else
      point.setX(scrollbar.x() + thumb.center().x());
    QCOMPARE(
        scrollbar.style()->hitTestComplexControl(
            QStyle::CC_ScrollBar, &option, point - scrollbar.pos(), &scrollbar),
        QStyle::SC_ScrollBarSlider);
    const QPoint end = point + (vertical ? QPoint(0, 40) : QPoint(40, 0));
    QTest::mousePress(window.windowHandle(), Qt::LeftButton, {}, point);
    QTest::mouseMove(window.windowHandle(), end);
    QTest::mouseRelease(window.windowHandle(), Qt::LeftButton, {}, end);
    QVERIFY(scrollbar.value() > 0);
    QCOMPARE(window.geometry(), original);
    QVERIFY(QWidget::mouseGrabber() != &window);
  }

  void titleBarControlsTheWindow() {
    auto &theme = Theme::instance();
    theme.setMode(Theme::Mode::Dark);
    theme.apply();
    QWidget window;
    auto *menus = new QMenuBar;
    menus->addMenu(QStringLiteral("&File"));
    auto *bar = new TitleBar(window, menus);
    QCOMPARE(menus->parentWidget(), bar);
    QAction palette;
    int runs = 0;
    QWidget *clicked = nullptr;
    QWidget popup;
    connect(&palette, &QAction::triggered, &window, [&] {
      ++runs;
      clicked = bar->commandPaletteAnchor(popup);
    });
    bar->setCommandCenterAction(&palette);
    bar->setCommandCenterText(QStringLiteral("xxd"),
                              QStringLiteral("NeverD - xxd /tmp"));
    auto *layout = new QVBoxLayout(&window);
    layout->setContentsMargins(QMargins());
    layout->addWidget(bar);
    layout->addStretch();
    window.resize(900, 400);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const auto button = [&](const char *name) {
      return bar->findChild<QAbstractButton *>(QLatin1String(name));
    };
    QVERIFY(button("minimizeButton") && button("maximizeButton") &&
            button("closeButton"));
    QCOMPARE(button("maximizeButton")->accessibleName(),
             QStringLiteral("Maximize"));

    // The command center names the file and runs its command, which can tell
    // a click on the field, which it drops from, from its key.
    auto *center = button("commandCenter");
    QVERIFY(center && center->isVisible());
    QCOMPARE(center->text(), QStringLiteral("xxd"));
    // The hint follows the action, but never registers another shortcut.
    const auto plain = center->grab().toImage();
    palette.setShortcut(QKeySequence("Ctrl+Shift+P"));
    QVERIFY(center->shortcut().isEmpty());
    // Hit the keycap's own trailing padding, not a letter in the binding.
    const auto cap = center->grab().toImage();
    const int inset = ::neverd::limits::gui_config::kTitleBarCenterPadding;
    const QPoint pad(center->width() - inset - 3, center->height() / 2);
    QVERIFY(cap.pixelColor(pad * cap.devicePixelRatio()) !=
            plain.pixelColor(pad * plain.devicePixelRatio()));
    palette.setShortcut({});
    QCOMPARE(center->grab().toImage(), plain);
    // Leave both ends of a long filename alone. Check both trailing edges.
    for (auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      center->setLayoutDirection(direction);
      bar->setCommandCenterText(QString(200, 'W'), QString());
      const auto full = center->grab().toImage();
      palette.setShortcut(QKeySequence("Ctrl+Shift+P"));
      QCOMPARE(center->grab().toImage(), full);
      palette.setShortcut({});
    }
    center->unsetLayoutDirection();
    bar->setCommandCenterText(QStringLiteral("xxd"),
                              QStringLiteral("NeverD - xxd /tmp"));
    QTest::mouseClick(center, Qt::LeftButton);
    QCOMPARE(runs, 1);
    QCOMPARE(clicked, static_cast<QWidget *>(center));
    QVERIFY(!bar->commandPaletteAnchor(popup));
    palette.trigger();
    QCOMPARE(runs, 2);
    QVERIFY(!clicked);

    // Only explicit keyboard focus takes Return. Clicking the title leaves
    // the palette's commands addressed to the pane, even with a literal '&'.
    bar->setCommandCenterText(QStringLiteral("a&b.bin"), QString());
    QVERIFY(center->shortcut().isEmpty());
    QCOMPARE(center->focusPolicy(), Qt::TabFocus);
    const auto bounds = center->geometry();
    auto *input = new QLineEdit(&window);
    layout->insertWidget(1, input);
    input->show();
    input->setFocus();
    QTRY_VERIFY(input->hasFocus());
    QTest::keyClick(input, Qt::Key_Return);
    QCOMPARE(runs, 2);
    QTest::mouseClick(center, Qt::LeftButton);
    QCOMPARE(runs, 3);
    QCOMPARE(window.focusWidget(), input);
    center->setFocus(Qt::TabFocusReason);
    QTRY_VERIFY(center->hasFocus());
    QTest::keyClick(center, Qt::Key_Return);
    QCOMPARE(runs, 4);
    QCOMPARE(clicked, static_cast<QWidget *>(center));
    palette.setEnabled(false);
    QVERIFY(!center->isEnabled());
    center->click();
    QCOMPARE(runs, 4);
    palette.setEnabled(true);
    QVERIFY(center->isEnabled());
    QCOMPARE(center->geometry(), bounds);

    // Changing UI type at runtime must grow the field, not clip a key.
    const auto original = bar->font();
    auto large = original;
    large.setPixelSize(center->height() + 2);
    bar->setFont(large);
    QTRY_VERIFY(center->height() >=
                center->fontMetrics().height() +
                    4 * ::neverd::limits::gui_config::kKeyHintVerticalInset);
    QVERIFY(bar->rect().contains(center->geometry()));
    bar->setFont(original);
    QTRY_COMPARE(center->geometry(), bounds);

    // The maximize button and a double click on the bar's empty part toggle
    // the maximized state, and the button then offers to restore.
    QTest::mouseClick(button("maximizeButton"), Qt::LeftButton);
    QTRY_VERIFY(window.isMaximized());
    QCOMPARE(button("maximizeButton")->accessibleName(),
             QStringLiteral("Restore"));
    const QPoint empty(center->geometry().right() + 20, bar->height() / 2);
    QVERIFY(!bar->childAt(empty));
    QTest::mouseDClick(bar, Qt::LeftButton, Qt::NoModifier, empty);
    QTRY_VERIFY(!window.isMaximized());

    // Full screen hides the window controls.
    window.showFullScreen();
    QTRY_VERIFY(!button("closeButton")->isVisible());
    window.showNormal();
    QTRY_VERIFY(button("closeButton")->isVisible());
  }

  void titleBarControlsRepaintOnPointerLeave() {
    // A native-window handoff can deliver Leave without HoverLeave. Clearing
    // underMouse must also repaint the close button's previous red highlight.
    QWidget window;
    auto *bar = new TitleBar(window);
    window.resize(500, 300);
    bar->setGeometry(0, 0, 500, bar->sizeHint().height());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *close = bar->findChild<QAbstractButton *>("closeButton");
    QVERIFY(close && close->isVisible());
    const QPoint center = close->rect().center();
    QEnterEvent enter(center, close->mapTo(&window, center),
                      close->mapToGlobal(center));
    QCoreApplication::sendEvent(close, &enter);
    QHoverEvent hover(QEvent::HoverEnter, center, close->mapToGlobal(center),
                      QPointF(-1, -1));
    QCoreApplication::sendEvent(close, &hover);
    QVERIFY(close->underMouse());
    QCoreApplication::processEvents();
    class PaintCounter final : public QObject {
    public:
      int paints = 0;
      bool eventFilter(QObject *, QEvent *event) override {
        if (event->type() == QEvent::Paint)
          ++paints;
        return false;
      }
    } counter;
    close->installEventFilter(&counter);
    QEvent leave(QEvent::Leave);
    QCoreApplication::sendEvent(close, &leave);
    QVERIFY(!close->underMouse());
    QTRY_VERIFY(counter.paints > 0);
  }

  void loadQuestionKeepsTheFullDetailAndCautiousDefault() {
    const auto path = QStringLiteral("/tmp/") + QString(160, 'x') +
                      QStringLiteral("/Gallery & Notes.map");
    MapPromptDialog dialog(QJsonObject{{"path", path},
                                       {"match", "mismatch"},
                                       {"dialect", "MSVC"},
                                       {"functions", 12}});
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *line = dialog.findChild<QLabel *>("path");
    auto *no = dialog.findChild<QPushButton *>("no");
    QVERIFY(line && no && no->isDefault());
    QCOMPARE(line->accessibleName(), QDir::toNativeSeparators(path));
    QCOMPARE(line->toolTip(), line->accessibleName());
    QVERIFY(line->text().contains("Gallery & Notes.map"));
    QVERIFY(line->text().size() < path.size());
    QTest::keyClick(&dialog, Qt::Key_Return);
    QTRY_VERIFY(!dialog.isVisible());
    QCOMPARE(dialog.result(), int(QDialog::Rejected));
  }

  void loadQuestionFitsTheFontsItShowsWith() {
    // The style sheet gives the detail line its font only as the dialog
    // polishes; the question measured before then was a pixel short in
    // Chinese and Japanese.  A larger detail font shows the same gap.
    SymbolTablePromptDialog dialog(QJsonObject{
        {"table", QStringLiteral(".symtab")},
        {"names", QJsonArray{QStringLiteral("main"), QStringLiteral("die")}}});
    dialog.setStyleSheet(
        QStringLiteral("QLabel[statusLine=\"true\"] { font-size: 40px; }"));
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    QVERIFY2(
        dialog.height() >= dialog.layout()->totalHeightForWidth(dialog.width()),
        qPrintable(
            QStringLiteral("%1 < %2")
                .arg(dialog.height())
                .arg(dialog.layout()->totalHeightForWidth(dialog.width()))));
  }

  void titleFitLeavesAMessageBoxItsWrapping() {
    // A rich text wraps from the start, as About NeverD's does.  Fitting the
    // title measured it wrapped, so the box then showed it unwrapped and cut
    // off at the title's width, with no way to resize it.
    const QString text = QStringLiteral(
        "<h3>NeverD 1.0</h3><p>Interactive disassembler and decompiler "
        "workbench.</p><p>Licensed under the GNU Affero General Public "
        "License v3. Most icons are <a "
        "href=\"https://github.com/microsoft/vscode-codicons\">Codicons</a> "
        "by Microsoft, used under <a "
        "href=\"https://creativecommons.org/licenses/by/4.0/\">CC BY "
        "4.0</a>; operand formats are outlines of JetBrains Mono NL; "
        "the control chrome, quick start glyphs and the logo are "
        "NeverD's.</p>");
    QMessageBox plain(QMessageBox::Information, QStringLiteral("About"), text);
    QMessageBox fitted(QMessageBox::Information, QStringLiteral("About"), text);
    WindowFrame::fitTitle(fitted, 240);
    plain.show();
    fitted.show();
    QVERIFY(QTest::qWaitForWindowExposed(&fitted));
    QCOMPARE(fitted.size(), plain.size());
    const auto *label =
        fitted.findChild<QLabel *>(QStringLiteral("qt_msgbox_label"));
    QVERIFY(label && label->wordWrap());
    QVERIFY(label->heightForWidth(label->width()) <= label->height());
  }

  void titleFitWidensAShortMessage() {
    // A text narrower than the title still widens to show the title whole.
    for (const QString &text :
         {QStringLiteral("Done."), QStringLiteral("<b>Done.</b>")}) {
      QMessageBox box(QMessageBox::Information, QStringLiteral("Saved"), text);
      WindowFrame::fitTitle(box, 420);
      box.show();
      QVERIFY(QTest::qWaitForWindowExposed(&box));
      QVERIFY2(box.width() >= 420, qPrintable(text));
    }
  }

  void earlyDialogWindowsLeaveTheWorkbenchWhole() {
    // A file dialog is polished while it is built, and its frame then takes
    // its native window before it first shows (WindowFrame::attach).  Qt
    // gave every child of the dialog's parent a native window as well: the
    // workbench's title bar, toolbars, docks and status bar became Wayland
    // subsurfaces that GNOME stopped updating once Load file > FLIRT
    // signature file was cancelled.  Over a view inside the workbench, as
    // Extensions' Import manifest opens one, this climbed through every
    // widget around the view.
    QMainWindow workbench;
    workbench.setMenuBar(new QMenuBar);
    workbench.menuBar()->addMenu(QStringLiteral("&File"));
    workbench.addToolBar(QStringLiteral("File"))
        ->addAction(QStringLiteral("Open"));
    auto *central = new QWidget;
    auto *layout = new QVBoxLayout(central);
    layout->addWidget(new QLabel(QStringLiteral("Status")));
    auto *view = new QPlainTextEdit;
    layout->addWidget(view);
    workbench.setCentralWidget(central);
    workbench.show();
    QVERIFY(QTest::qWaitForWindowExposed(&workbench));
    for (QWidget *parent :
         {static_cast<QWidget *>(&workbench), static_cast<QWidget *>(view)}) {
      QDialog dialog(parent);
      QVERIFY(!dialog.windowHandle());
      dialog.winId();
      QVERIFY(dialog.windowHandle());
      const auto widgets = workbench.findChildren<QWidget *>();
      QVERIFY(widgets.size() >= 5);
      for (const QWidget *widget : widgets)
        if (!widget->isWindow())
          QVERIFY2(!widget->internalWinId(), widget->metaObject()->className());
    }
  }

  void restoredGeometrySurvivesHiddenNativeEvents_data() {
    QTest::addColumn<bool>("maximized");
    QTest::newRow("normal") << false;
    QTest::newRow("maximized") << true;
  }

  void restoredGeometrySurvivesHiddenNativeEvents() {
    QFETCH(bool, maximized);
    // Keep the saved size on X11's resize grid at 150% scale as well.
    const QSize normal(704, 448);
    QByteArray geometry;
    {
      QWidget previous;
      previous.setGeometry(QRect(QPoint(60, 60), normal));
      if (maximized)
        previous.setWindowState(Qt::WindowMaximized);
      geometry = previous.saveGeometry();
    }

    QWidget window;
    auto *frame = WindowFrame::attach(window);
    QVERIFY(frame);
    QVERIFY(frame->restoreWindowedGeometry(geometry));
    // Startup can run the event loop for Quick Start or the worker before
    // showing this already-created native window. Its old size must not win.
    QCoreApplication::processEvents();
    QVERIFY(!window.isVisible());
    QCOMPARE(window.size(), normal);
    test::NativeWindowStates applied(*window.windowHandle());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QTRY_COMPARE(window.isMaximized(), maximized);
    if (maximized) {
      QTRY_VERIFY(applied.is(Qt::WindowMaximized));
      frame->setWindowState(Qt::WindowNoState);
      QTRY_VERIFY(applied.is(Qt::WindowNoState));
      if (QGuiApplication::platformName() == QLatin1String("offscreen"))
        QSKIP("Restored native geometry needs a window manager; hidden "
              "geometry and window states were checked above.");
    }
    QTRY_COMPARE(window.size(), normal);
  }

  void fullScreenRetainsTheRestoreState_data() {
    QTest::addColumn<bool>("maximized");
    QTest::newRow("normal") << false;
    QTest::newRow("maximized") << true;
  }

  void fullScreenRetainsTheRestoreState() {
    if (QGuiApplication::platformName() != QLatin1String("offscreen"))
      QSKIP("Native transitions are covered by the native frame regression");
    QFETCH(bool, maximized);
    QWidget window;
    auto *frame = WindowFrame::attach(window);
    QVERIFY(frame);
    window.resize(900, 600);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    if (maximized)
      window.showMaximized();
    for (int round = 0; round < 2; ++round) {
      frame->toggleFullScreen();
      QVERIFY(window.isFullScreen());
      // Some platforms report full screen alone. Losing the maximized bit
      // must not change where the user's second F11 returns the window.
      window.setWindowState(Qt::WindowFullScreen);
      frame->toggleFullScreen();
      QVERIFY(!window.isFullScreen());
      QCOMPARE(window.isMaximized(), maximized);
    }
  }

  void analysisProgressFollowsOpeningAndBackground() {
    using Stage = AnalysisProgress::Stage;
    AnalysisProgress progress;
    QSignalSpy finished(&progress, &AnalysisProgress::finished);
    QCOMPARE(progress.stage(), Stage::Idle);
    QCOMPARE(progress.statusText(), QStringLiteral("AU: idle"));
    // An open into the empty workbench, step by step.
    progress.update(true, false, true, QStringLiteral("/data/input.exe"), {});
    QCOMPARE(progress.stage(), Stage::Loading);
    QVERIFY(progress.firstLoad());
    QCOMPARE(progress.fileName(), QStringLiteral("input.exe"));
    QVERIFY(progress.fraction() < 0);
    QCOMPARE(progress.statusText(), QStringLiteral("AU: loading"));
    progress.loadProgress(QStringLiteral("hash"), 0.5, QString());
    QCOMPARE(progress.statusText(), QStringLiteral("AU: loading 50%"));
    QCOMPARE(progress.stepText(), QStringLiteral("Reading the file"));
    // A step of the whole file has the file's name as detail.
    progress.loadProgress(QStringLiteral("read"), -1,
                          QStringLiteral("/data/input.exe"));
    QVERIFY(progress.detail().isEmpty());
    progress.loadProgress(QStringLiteral("parse"), -1,
                          QStringLiteral("PE/COFF code literals"));
    QCOMPARE(progress.stepText(), QStringLiteral("Parsing the format"));
    QCOMPARE(progress.detail(), QStringLiteral("PE/COFF code literals"));
    QCOMPARE(progress.statusText(), QStringLiteral("AU: loading"));
    progress.loadProgress(QStringLiteral("load-discovery"), -1, {});
    QCOMPARE(progress.stepText(), QStringLiteral("Finding code"));
    progress.loadProgress(QStringLiteral("prepare_views"), -1,
                          QStringLiteral("Preparing the decompiler"));
    QCOMPARE(progress.stepText(), QStringLiteral("Preparing the decompiler"));
    QVERIFY(progress.detail().isEmpty());
    // Loaded: the worker reports its background work after the open, finds
    // functions, then indexes their references.
    progress.update(false, true, true, QString(), {});
    QCOMPARE(progress.stage(), Stage::Discovering);
    QVERIFY(!progress.firstLoad());
    progress.update(false, true, true, QString(),
                    {{"state", "pending"}, {"discovery_complete", false}});
    QCOMPARE(progress.statusText(), QStringLiteral("AU: finding functions"));
    progress.update(false, true, true, QString(),
                    {{"state", "pending"}, {"discovery_complete", true}});
    QCOMPARE(progress.statusText(), QStringLiteral("AU: indexing references"));
    progress.update(false, true, true, QString(),
                    {{"state", "building"},
                     {"discovery_complete", true},
                     {"done", 25},
                     {"total", 100}});
    QCOMPARE(progress.statusText(),
             QStringLiteral("AU: indexing references 25%"));
    QCOMPARE(finished.size(), 0);
    progress.update(false, true, true, QString(),
                    {{"state", "ready"}, {"discovery_complete", true}});
    QCOMPARE(progress.stage(), Stage::Finished);
    QCOMPARE(progress.statusText(), QStringLiteral("AU: analysis finished"));
    QCOMPARE(finished.size(), 1);
    QVERIFY(finished.at(0).at(0).toString().startsWith(
        QStringLiteral("Analysis finished in ")));
    // Later replies report nothing again; the indicator then rests.
    progress.update(false, true, true, QString(), {{"state", "ready"}});
    QCOMPARE(finished.size(), 1);
    QTRY_COMPARE_WITH_TIMEOUT(progress.stage(), Stage::Idle, 10000);
    QCOMPARE(progress.statusText(), QStringLiteral("AU: idle"));
    progress.update(false, true, true, QString(), {{"state", "ready"}});
    QCOMPARE(progress.stage(), Stage::Idle);
    QCOMPARE(finished.size(), 1);
  }

  void analysisProgressRestsWithoutBackgroundWork() {
    using Stage = AnalysisProgress::Stage;
    AnalysisProgress progress;
    QSignalSpy finished(&progress, &AnalysisProgress::finished);
    // Without idle-time analysis the worker indexes references only for a
    // query that needs them.
    progress.update(true, false, false, QStringLiteral("input"), {});
    progress.update(false, true, false, QString(), {{"state", "pending"}});
    QCOMPARE(progress.stage(), Stage::Idle);
    progress.update(false, true, false, QString(),
                    {{"state", "building"}, {"done", 1}, {"total", 4}});
    QCOMPARE(progress.statusText(),
             QStringLiteral("AU: indexing references 25%"));
    progress.update(false, true, false, QString(), {{"state", "ready"}});
    QCOMPARE(progress.stage(), Stage::Idle);
    // Opening another file leaves the loaded one in view.
    progress.update(true, true, true, QStringLiteral("other"),
                    {{"state", "ready"}});
    QCOMPARE(progress.stage(), Stage::Loading);
    QVERIFY(!progress.firstLoad());
    // An index the worker cannot build, and progress after the open.
    progress.update(false, true, true, QString(), {{"state", "unavailable"}});
    QCOMPARE(progress.stage(), Stage::Idle);
    progress.loadProgress(QStringLiteral("parse"), -1, QString());
    QCOMPARE(progress.stage(), Stage::Idle);
    progress.update(false, true, true, QString(), {{"state", "ready"}});
    QCOMPARE(progress.stage(), Stage::Idle);
    // A failed open.
    progress.update(true, false, true, QStringLiteral("broken"), {});
    progress.update(false, false, true, QString(), {});
    QCOMPARE(progress.stage(), Stage::Idle);
    // A worker that reports no background work leaves the indicator idle once
    // its first report is overdue.
    progress.update(true, false, true, QStringLiteral("quiet"), {});
    progress.update(false, true, true, QString(), {});
    QCOMPARE(progress.stage(), Stage::Discovering);
    QTRY_COMPARE_WITH_TIMEOUT(
        [&] {
          progress.update(false, true, true, QString(), {});
          return progress.stage();
        }(),
        Stage::Idle, 10000);
    QCOMPARE(finished.size(), 0);
  }

  void analysisProgressReportsOnlyShownChanges() {
    AnalysisProgress progress;
    QSignalSpy changed(&progress, &AnalysisProgress::changed);
    const QJsonObject building{
        {"state", "building"}, {"done", 100}, {"total", 1000}};
    progress.update(false, true, true, QString(), building);
    const auto first = changed.size();
    QVERIFY(first > 0);
    // Every query reply refreshes the status bar.
    for (int reply = 0; reply < 100; ++reply)
      progress.update(false, true, true, QString(), building);
    // Less than a percent shows nothing new.
    progress.update(false, true, true, QString(),
                    {{"state", "building"}, {"done", 105}, {"total", 1000}});
    QCOMPARE(changed.size(), first);
    progress.update(false, true, true, QString(),
                    {{"state", "building"}, {"done", 110}, {"total", 1000}});
    QCOMPARE(changed.size(), first + 1);
  }

  void progressStripAnimatesOnlyWhileSweepingOnScreen() {
    const auto setState = [](Qt::ApplicationState state) {
      QWindowSystemInterface::handleApplicationStateChanged<
          QWindowSystemInterface::SynchronousDelivery>(state);
    };
    setState(Qt::ApplicationActive);
    QWidget window;
    auto *strip = new ProgressStrip(&window);
    strip->setFraction(-1);
    QVERIFY(!strip->animating());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    setState(Qt::ApplicationActive);
    QVERIFY(strip->animating());
    strip->setFraction(0.5);
    QVERIFY(!strip->animating());
    strip->setFraction(-1);
    QVERIFY(strip->animating());
    // While the user works in another application the bar rests.
    setState(Qt::ApplicationInactive);
    QVERIFY(!strip->animating());
    setState(Qt::ApplicationActive);
    QVERIFY(strip->animating());
    window.hide();
    QVERIFY(!strip->animating());
  }

  void progressStripFillsFromTheStartOfTheLine() {
    const QColor accent = Theme::instance().chrome(QStringLiteral("Accent"));
    ProgressStrip strip;
    strip.resize(100, strip.sizeHint().height());
    strip.setFraction(0.25);
    strip.show();
    QVERIFY(QTest::qWaitForWindowExposed(&strip));
    const auto filled = [&](int x) {
      return strip.grab().toImage().pixelColor(x, strip.height() / 2) == accent;
    };
    QVERIFY(filled(10));
    QVERIFY(!filled(90));
    strip.setLayoutDirection(Qt::RightToLeft);
    QVERIFY(!filled(10));
    QVERIFY(filled(90));
  }

  void analysisIndicatorKeepsTheStatusTextsInPlace() {
    AnalysisProgress progress;
    // The status bar's own padding around its texts.
    QStatusBar bar;
    auto *indicator = new AnalysisIndicator(progress, &bar);
    bar.addWidget(indicator);
    bar.addWidget(new QLabel(QStringLiteral("Down"), &bar));
    bar.resize(900, bar.sizeHint().height());
    bar.show();
    QVERIFY(QTest::qWaitForWindowExposed(&bar));
    const int idle = indicator->sizeHint().width();
    auto *dot = indicator->findChild<QFrame *>("analysisIdle");
    QVERIFY(dot && dot->isVisible() && !indicator->strip()->isVisible());
    progress.update(true, false, true, QStringLiteral("input"), {});
    QVERIFY(!dot->isVisible() && indicator->strip()->isVisible());
    const int busy = indicator->sizeHint().width();
    QVERIFY(busy > idle);
    // A narrow status bar may still shrink it to the text it shows.
    QVERIFY(indicator->minimumSizeHint().width() < busy);
    // Every stage and percent fits the room the first one took.
    progress.loadProgress(QStringLiteral("hash"), 1, QString());
    QCOMPARE(indicator->text(), QStringLiteral("AU: loading 100%"));
    QCOMPARE(indicator->sizeHint().width(), busy);
    progress.update(false, true, true, QString(), {{"state", "pending"}});
    QCOMPARE(indicator->text(), QStringLiteral("AU: finding functions"));
    QCOMPARE(indicator->sizeHint().width(), busy);
    progress.update(false, true, true, QString(),
                    {{"state", "building"}, {"done", 4}, {"total", 4}});
    QCOMPARE(indicator->text(), QStringLiteral("AU: indexing references 100%"));
    QCOMPARE(indicator->sizeHint().width(), busy);
    progress.update(false, true, true, QString(), {{"state", "ready"}});
    QCOMPARE(indicator->text(), QStringLiteral("AU: analysis finished"));
    QCOMPARE(indicator->sizeHint().width(), busy);
    // Idle returns to the compact dot and caption, not the busy reservation.
    progress.update(false, false, true, QString(), {});
    QVERIFY(dot->isVisible() && !indicator->strip()->isVisible());
    QCOMPARE(indicator->text(), QStringLiteral("AU: idle"));
    QCOMPARE(indicator->sizeHint().width(), idle);
  }

  void analysisIndicatorFitsANarrowStatusBar() {
    AnalysisProgress progress;
    QStatusBar bar;
    auto *indicator = new AnalysisIndicator(progress, &bar);
    bar.addWidget(indicator);
    bar.addWidget(new QLabel(QStringLiteral("Down"), &bar));
    progress.update(true, false, true, QStringLiteral("input"), {});
    // As narrow as the status bar gets: the bar narrows, the texts stay whole.
    bar.resize(bar.minimumSizeHint().width(), bar.sizeHint().height());
    bar.show();
    QVERIFY(QTest::qWaitForWindowExposed(&bar));
    QVERIFY(indicator->strip()->width() <
            indicator->strip()->sizeHint().width());
    for (const auto *label : bar.findChildren<QLabel *>())
      if (label->isVisible())
        QVERIFY2(label->width() >= label->sizeHint().width(),
                 qPrintable(label->text()));
  }

  void loadCardKeepsTheNameAndStepLiteral() {
    QWidget window;
    window.resize(600, 340);
    AnalysisProgress progress;
    auto *card = new LoadProgressCard(progress, window);
    window.show();
    progress.update(true, false, true, "/data/Notes <br> 1.nddb", {});
    progress.loadProgress("parse", 0.4, "<b>Notes</b>");
    QTRY_VERIFY(card->isVisible());
    for (const auto *id : {"loadProgressTitle", "loadProgressStep"}) {
      auto *line = card->findChild<QLabel *>(id);
      QVERIFY(line);
      QCOMPARE(line->textFormat(), Qt::PlainText);
      QVERIFY(line->text().contains('<'));
    }
    QCOMPARE(card->title(), QStringLiteral("Opening Notes <br> 1.nddb"));
    QVERIFY(card->step().endsWith("<b>Notes</b>"));
  }

  void loadCardShortensALongName() {
    QWidget window;
    window.resize(800, 600);
    AnalysisProgress progress;
    auto *card = new LoadProgressCard(progress, window);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const QString name = QString(200, u'n') + QStringLiteral(".exe");
    progress.update(true, false, true, QStringLiteral("/data/") + name, {});
    QTRY_VERIFY(card->isVisible());
    // The middle goes; the start and the extension stay.
    const auto title = card->title();
    QVERIFY(title.startsWith(QStringLiteral("Opening nnn")));
    QVERIFY(title.endsWith(QStringLiteral("nnn.exe")));
    QVERIFY(!title.contains(name));
    const auto *label =
        card->findChild<QLabel *>(QStringLiteral("loadProgressTitle"));
    QVERIFY(label);
    QVERIFY(label->fontMetrics().horizontalAdvance(title) <=
            label->contentsRect().width());
  }

  void loadCardFitsANarrowWindow() {
    QWidget window;
    window.resize(300, 400);
    auto *view = new QWidget(&window);
    view->setGeometry(100, 0, 200, 300);
    AnalysisProgress progress;
    auto *card = new LoadProgressCard(progress, window);
    card->setAnchor(view);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    progress.update(true, false, true, QStringLiteral("/data/large.exe"), {});
    QTRY_VERIFY(card->isVisible());
    // Narrower than the window by a margin on each side, and inside it.
    QVERIFY(card->width() < 300);
    const QRect inside = window.rect().adjusted(8, 8, -8, -8);
    QVERIFY2(inside.contains(card->geometry()),
             qPrintable(QStringLiteral("card at %1,%2 %3x%4")
                            .arg(card->x())
                            .arg(card->y())
                            .arg(card->width())
                            .arg(card->height())));
    // Wider again, it takes its own width back.
    window.resize(900, 600);
    QTRY_VERIFY(card->width() > 300);
    QVERIFY(window.rect().contains(card->geometry()));
  }

  void loadCardShowsOnlyOverAnEmptyWorkbench() {
    QWidget window;
    window.resize(800, 600);
    auto *view = new QWidget(&window);
    view->setGeometry(200, 0, 600, 500);
    AnalysisProgress progress;
    auto *card = new LoadProgressCard(progress, window);
    card->setAnchor(view);
    AnalysisIndicator indicator(progress);
    // An open can begin while the workbench waits behind a question; the card
    // then shows with it.  A quick load finishes before the card appears.
    progress.update(true, false, true, QStringLiteral("/data/large.exe"), {});
    QVERIFY(card->isHidden());
    QTRY_VERIFY(!card->isHidden());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QVERIFY(card->isVisible());
    QCOMPARE(card->title(), QStringLiteral("Opening large.exe"));
    QVERIFY(card->testAttribute(Qt::WA_TransparentForMouseEvents));
    const QPoint center = view->geometry().center();
    QVERIFY(qAbs(card->geometry().center().x() - center.x()) <= 1);
    QVERIFY(qAbs(card->geometry().center().y() - center.y()) <= 1);
    progress.loadProgress(QStringLiteral("parse"), -1,
                          QStringLiteral("ELF tables"));
    QCOMPARE(card->step(), QStringLiteral("Parsing the format · ELF tables"));
    QCOMPARE(indicator.text(), QStringLiteral("AU: loading"));
    QVERIFY(indicator.strip()->isVisibleTo(&indicator));
    progress.update(false, true, true, QString(), {});
    QVERIFY(!card->isVisible());
    QCOMPARE(indicator.text(), QStringLiteral("AU: finding functions"));
    // Opening another file keeps the loaded one in view; the status bar
    // alone reports it.
    progress.update(true, true, true, QStringLiteral("/data/next.exe"), {});
    QTest::qWait(600);
    QVERIFY(!card->isVisible());
    QCOMPARE(indicator.text(), QStringLiteral("AU: loading"));
    progress.update(false, false, true, QString(), {});
    QCOMPARE(indicator.text(), QStringLiteral("AU: idle"));
    QVERIFY(!indicator.strip()->isVisibleTo(&indicator));
  }

  void nativeFrameKeepsTheTitleBarOnScreen() {
    // The drawn frame must survive native state transitions on every desktop.
    if (QGuiApplication::platformName() == QLatin1String("offscreen"))
      QSKIP("Needs a native window manager");
    QWidget window;
    auto *menus = new QMenuBar;
    menus->addMenu(QStringLiteral("&File"));
    auto *bar = new TitleBar(window, menus);
    auto *frame = WindowFrame::attach(window, bar);
    QVERIFY(frame);
    // Small CI screens (1024x768) leave the default placement partly off
    // screen; start inside the available area.
    window.resize(900, 600);
    window.move(window.screen()->availableGeometry().topLeft() +
                QPoint(40, 40));
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    if (QGuiApplication::platformName() == QLatin1String("cocoa")) {
      // AppKit cannot complete a native full-screen transition for this
      // background test process when the desktop refuses activation.
      window.raise();
      window.activateWindow();
      if (!QTest::qWaitForWindowActive(&window))
        QSKIP("Cocoa full-screen validation requires a foreground window.");
    }
    test::NativeWindowStates applied(*window.windowHandle());
    QScreen *screen = window.screen();
    const auto barRect = [&] {
      return QRect(bar->mapToGlobal(QPoint(0, 0)), bar->size());
    };
    const auto report = [&](const char *step) {
      qInfo() << step << "applied" << applied.states << "handle"
              << window.windowHandle()->windowStates() << "widget"
              << window.windowState() << "frame" << window.frameGeometry()
              << "client" << window.geometry() << "contents"
              << window.contentsMargins() << "bar" << barRect() << "screen"
              << screen->geometry() << "available"
              << screen->availableGeometry();
    };
    // Each step waits until the window system confirms the state on the
    // native window: macOS animates full screen and ignores a request made
    // before an animation ends, and reports full screen alone over maximized.
    const auto request = [&](Qt::WindowStates states, const char *step) {
      const int before = applied.count;
      bool nativeFinished = true;
      const auto apply = [&] {
        if (states.testFlag(Qt::WindowFullScreen) != window.isFullScreen())
          frame->toggleFullScreen();
        else
          frame->setWindowState(states);
      };
#ifdef Q_OS_MACOS
      if (QGuiApplication::platformName() == QLatin1String("cocoa"))
        nativeFinished = test::setNativeWindowState(window, states, apply);
      else
#endif
        apply();
      const bool confirmed = QTest::qWaitFor(
          [&] { return applied.count > before && applied.is(states); }, 10000);
      QTest::qWait(300);
      report(step);
      return nativeFinished && confirmed && applied.is(states) &&
             test::NativeWindowStates::same(window.windowState(), states);
    };
    report("normal");
    const QSize normal = window.size();
    QVERIFY(screen->geometry().contains(barRect()));

    QVERIFY(request(Qt::WindowMaximized, "maximized"));
    QCOMPARE(window.contentsMargins().left(), 0);
    QCOMPARE(window.contentsMargins().right(), 0);
    QVERIFY(screen->availableGeometry().contains(barRect()));
    QVERIFY(request(Qt::WindowNoState, "restored"));
    QVERIFY(window.contentsMargins().left() > 0);
    QCOMPARE(window.size(), normal);

    // Full screen twice: its client area must not lose the title bar, and a
    // restore must not move the window's size.
    for (int round = 0; round < 2; ++round) {
      QVERIFY(request(Qt::WindowFullScreen, "full screen"));
      QVERIFY(screen->geometry().contains(barRect()));
      QCOMPARE(barRect().top(), screen->geometry().top());
      QVERIFY(request(Qt::WindowNoState, "restored"));
      QCOMPARE(window.size(), normal);
    }

    // F11 keeps a maximized window maximized under full screen: no border
    // inset there, and leaving full screen returns to the maximized size.
    QVERIFY(request(Qt::WindowMaximized, "maximized"));
    const QSize maximized = window.size();
    for (int round = 0; round < 2; ++round) {
      QVERIFY(request(Qt::WindowMaximized | Qt::WindowFullScreen,
                      "full screen from maximized"));
      QVERIFY(screen->geometry().contains(barRect()));
      QCOMPARE(barRect().top(), screen->geometry().top());
      QVERIFY(request(Qt::WindowMaximized, "maximized again"));
      QCOMPARE(window.size(), maximized);
      QVERIFY(screen->availableGeometry().contains(barRect()));
    }
    QVERIFY(request(Qt::WindowNoState, "restored"));
    QCOMPARE(window.size(), normal);
  }

  void dialogTitleBarOffersTheButtonsItsFlagsAskFor_data() {
    QTest::addColumn<bool>("customized");
    QTest::newRow("default-dialog-flags") << false;
    QTest::newRow("customized-flags") << true;
  }

  void dialogTitleBarOffersTheButtonsItsFlagsAskFor() {
    QFETCH(bool, customized);
    QDialog dialog;
    dialog.setWindowTitle(QStringLiteral("Jump anywhere"));
    auto *bar = new TitleBar(dialog);
    dialog.resize(500, 300);
    bar->setGeometry(0, 0, 500, bar->sizeHint().height());
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    const auto button = [](TitleBar *owner, const char *name) {
      return owner->findChild<QAbstractButton *>(QLatin1String(name));
    };
    // A dialog's bar has no command center and offers Close alone.
    QVERIFY(!button(bar, "commandCenter"));
    QVERIFY(button(bar, "closeButton")->isVisible());
    QVERIFY(!button(bar, "maximizeButton")->isVisible());
    QVERIFY(!button(bar, "minimizeButton")->isVisible());
    QTest::mouseDClick(bar, Qt::LeftButton, Qt::NoModifier,
                       QPoint(20, bar->height() / 2));
    QVERIFY(!dialog.isMaximized());
    QTest::mouseClick(button(bar, "closeButton"), Qt::LeftButton);
    QTRY_VERIFY(!dialog.isVisible());

    // A dialog whose flags ask for Maximize offers it.
    Qt::WindowFlags flags = Qt::Dialog | Qt::WindowTitleHint |
                            Qt::WindowCloseButtonHint |
                            Qt::WindowMinMaxButtonsHint;
    if (customized)
      flags |= Qt::CustomizeWindowHint;
    QDialog resizable(nullptr, flags);
    auto *second = new TitleBar(resizable);
    resizable.resize(500, 300);
    second->setGeometry(0, 0, 500, second->sizeHint().height());
    resizable.show();
    QVERIFY(QTest::qWaitForWindowExposed(&resizable));
    QAbstractButton *maximize = button(second, "maximizeButton");
    QVERIFY(maximize->isVisible());
    QTest::mouseClick(maximize, Qt::LeftButton);
    QTRY_VERIFY(resizable.isMaximized());
    QTest::mouseClick(maximize, Qt::LeftButton);
    QTRY_VERIFY(!resizable.isMaximized());
    QAbstractButton *minimize = button(second, "minimizeButton");
    QVERIFY(minimize->isVisible());
    QTest::mouseClick(minimize, Qt::LeftButton);
    QTRY_VERIFY(resizable.isMinimized());
  }

  void returnOpensTheCurrentItemOnce() {
    // macOS item views would edit the item on Return instead of opening it;
    // elsewhere the filter must not open it twice.
    QListWidget list;
    list.addItems({QStringLiteral("first"), QStringLiteral("second")});
    activateOnReturn(list);
    list.show();
    QVERIFY(QTest::qWaitForWindowExposed(&list));
    list.setCurrentRow(1);
    QStringList opened;
    connect(&list, &QListWidget::itemActivated, &list,
            [&opened](QListWidgetItem *item) { opened << item->text(); });
    QTest::keyClick(&list, Qt::Key_Return);
    QCOMPARE(opened, QStringList{QStringLiteral("second")});
    QTest::keyClick(&list, Qt::Key_Enter, Qt::KeypadModifier);
    QCOMPARE(opened.size(), 2);
  }

  void returnInADialogPressesItsDefaultButton() {
    // Qt's GNOME platform theme makes Return press the focused check box,
    // as this one does: after Alt+O checked "Does not return", Return
    // cleared it and the dialog stayed open.
    class ReturnPressedCheckBox final : public QCheckBox {
    public:
      using QCheckBox::QCheckBox;

    protected:
      void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)
          toggle();
        else
          QCheckBox::keyPressEvent(event);
      }
    };
    const std::unique_ptr<QObject> filter(acceptDialogsOnReturn(*qApp));
    QDialog dialog;
    auto *layout = new QVBoxLayout(&dialog);
    auto *box =
        new ReturnPressedCheckBox(QStringLiteral("D&oes not return"), &dialog);
    auto *buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(box);
    layout->addWidget(buttons);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    box->setFocus();
    QTest::keyClick(box, Qt::Key_Space);
    QVERIFY(box->isChecked());
    QTest::keyClick(box, Qt::Key_Return);
    QVERIFY(box->isChecked());
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QVERIFY(!dialog.isVisible());
    // Outside a dialog the button keeps the key.
    ReturnPressedCheckBox alone(QStringLiteral("Alone"));
    alone.show();
    QVERIFY(QTest::qWaitForWindowExposed(&alone));
    QTest::keyClick(&alone, Qt::Key_Return);
    QVERIFY(alone.isChecked());
  }

  void toolWindowsKeepReturnInTheirFields() {
    // Qt makes the first push button of a dialog its default as the dialog
    // shows, so Return in any field presses it: "Enable sharing" from the
    // server path of MCP connections, the import chooser from the plugin
    // filter, Close from the shortcut filter.
    QDialog plain;
    auto *plainLayout = new QVBoxLayout(&plain);
    auto *plainField = new QLineEdit(&plain);
    auto *plainFirst = new QPushButton(QStringLiteral("First"), &plain);
    plainLayout->addWidget(plainField);
    plainLayout->addWidget(plainFirst);
    int plainClicks = 0;
    connect(plainFirst, &QPushButton::clicked, &plain,
            [&plainClicks] { ++plainClicks; });
    plain.show();
    QVERIFY(QTest::qWaitForWindowExposed(&plain));
    // Where Qt appointed it, and it does under the workbench's style on
    // every desktop, the key presses it.  What follows holds either way.
    if (plainFirst->isDefault()) {
      plainField->setFocus();
      QTest::keyClick(plainField, Qt::Key_Return);
      QCOMPARE(plainClicks, 1);
    }
    plain.hide();

    QDialog tools;
    auto *layout = new QVBoxLayout(&tools);
    auto *field = new QLineEdit(&tools);
    auto *first = new QPushButton(QStringLiteral("First"), &tools);
    auto *second = new QPushButton(QStringLiteral("Second"), &tools);
    auto *box = new QCheckBox(QStringLiteral("Choice"), &tools);
    for (QWidget *widget :
         {static_cast<QWidget *>(field), static_cast<QWidget *>(first),
          static_cast<QWidget *>(second), static_cast<QWidget *>(box)})
      layout->addWidget(widget);
    int firstClicks = 0, secondClicks = 0, childClicks = 0;
    connect(first, &QPushButton::clicked, &tools,
            [&firstClicks] { ++firstClicks; });
    connect(second, &QPushButton::clicked, &tools,
            [&secondClicks] { ++secondClicks; });
    QSignalSpy returns(field, &QLineEdit::returnPressed);
    leaveWithoutDefaultButton(tools);
    // A window it opened keeps a default of its own, which QDialog would
    // press for a key its parent did not use.
    QDialog child(&tools);
    auto *childLayout = new QVBoxLayout(&child);
    auto *refresh = new QPushButton(QStringLiteral("Refresh"), &child);
    childLayout->addWidget(refresh);
    refresh->setDefault(true);
    connect(refresh, &QPushButton::clicked, &child,
            [&childClicks] { ++childClicks; });
    const std::unique_ptr<QObject> filter(acceptDialogsOnReturn(*qApp));
    tools.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tools));
    child.show();
    QVERIFY(QTest::qWaitForWindowExposed(&child));
    for (const QPushButton *button : {first, second}) {
      QVERIFY(!button->isDefault());
      QVERIFY(!button->autoDefault());
    }
    QVERIFY(refresh->isDefault());
    for (const auto key : {Qt::Key_Return, Qt::Key_Enter}) {
      field->setFocus();
      QTest::keyClick(field, key,
                      key == Qt::Key_Enter ? Qt::KeypadModifier
                                           : Qt::NoModifier);
      // A check box sends Return to its dialog, which has no use for it.
      box->setFocus();
      QTest::keyClick(box, key);
    }
    QCOMPARE(returns.size(), 2);
    QCOMPARE(firstClicks, 0);
    QCOMPARE(secondClicks, 0);
    QCOMPARE(childClicks, 0);
    QVERIFY(!box->isChecked());
    QVERIFY(tools.isVisible());
    // The button that holds the focus is the one the key presses, and the
    // focus alone makes none the default.
    second->setFocus();
    QVERIFY(!second->isDefault());
    QTest::keyClick(second, Qt::Key_Return);
    QCOMPARE(secondClicks, 1);
    QCOMPARE(firstClicks, 0);
    // Shown again, the dialog has none either.
    tools.hide();
    first->setAutoDefault(true);
    tools.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tools));
    QVERIFY(!first->isDefault());
    QVERIFY(!second->isDefault());
    field->setFocus();
    QTest::keyClick(field, Qt::Key_Escape);
    QVERIFY(!tools.isVisible());
  }

  void returnOnAListOfChoicesPressesTheDefaultButton() {
    // The GNOME theme makes Return open a combo box's list as well, so
    // Return after choosing a theme opened the list again.
    class ReturnOpenedComboBox final : public QComboBox {
    public:
      using QComboBox::QComboBox;
      int opened = 0;

    protected:
      void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)
          ++opened;
        else
          QComboBox::keyPressEvent(event);
      }
    };
    const std::unique_ptr<QObject> filter(acceptDialogsOnReturn(*qApp));
    QDialog dialog;
    auto *layout = new QVBoxLayout(&dialog);
    auto *choices = new ReturnOpenedComboBox(&dialog);
    choices->addItems({QStringLiteral("Dark"), QStringLiteral("Light")});
    auto *typed = new ReturnOpenedComboBox(&dialog);
    typed->setEditable(true);
    auto *buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    for (QWidget *widget :
         {static_cast<QWidget *>(choices), static_cast<QWidget *>(typed),
          static_cast<QWidget *>(buttons)})
      layout->addWidget(widget);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    // A combo box that takes typing keeps Return for its text.
    typed->setFocus();
    QTest::keyClick(typed, Qt::Key_Return);
    QCOMPARE(typed->opened, 1);
    QVERIFY(dialog.isVisible());
    choices->setFocus();
    QTest::keyClick(choices, Qt::Key_Down);
    QCOMPARE(choices->currentText(), QStringLiteral("Light"));
    QTest::keyClick(choices, Qt::Key_Return);
    QCOMPARE(choices->opened, 0);
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QVERIFY(!dialog.isVisible());
  }

  void themeDrawsFlatControls() {
    auto &theme = Theme::instance();
    for (const auto mode : {Theme::Mode::Dark, Theme::Mode::Light}) {
      theme.setMode(mode);
      theme.apply();
      QDialog dialog;
      auto *layout = new QVBoxLayout(&dialog);
      auto *box = new QCheckBox(QStringLiteral("Unchecked"), &dialog);
      auto *combo = new QComboBox(&dialog);
      combo->addItem(QStringLiteral("Item"));
      auto *edit = new QLineEdit(&dialog);
      auto *log = new QPlainTextEdit(&dialog);
      log->setReadOnly(true);
      auto *buttons = new QDialogButtonBox(
          QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
      for (QWidget *widget :
           {static_cast<QWidget *>(box), static_cast<QWidget *>(combo),
            static_cast<QWidget *>(edit), static_cast<QWidget *>(log),
            static_cast<QWidget *>(buttons)})
        layout->addWidget(widget);
      dialog.show();
      QVERIFY(QTest::qWaitForWindowExposed(&dialog));
      const QImage image = dialog.grab().toImage();
      const auto pixel = [&](QWidget *widget, QPoint point) {
        const QPoint at = widget->mapTo(&dialog, point);
        const qreal scale = image.devicePixelRatio();
        return image.pixelColor(qRound(at.x() * scale), qRound(at.y() * scale));
      };

      // An unchecked box stands out from the dialog behind it.
      QStyleOptionButton option;
      option.initFrom(box);
      const QRect indicator = box->style()->subElementRect(
          QStyle::SE_CheckBoxIndicator, &option, box);
      const QPoint middle(indicator.left(), indicator.center().y());
      QCOMPARE(pixel(box, middle),
               theme.chrome(QStringLiteral("CheckboxBorder")));
      QCOMPARE(pixel(box, indicator.center()),
               theme.chrome(QStringLiteral("CheckboxBackground")));
      QVERIFY(theme.chrome(QStringLiteral("CheckboxBorder")) !=
              theme.chrome(QStringLiteral("Window")));

      // The combo box draws its chevron on the field.
      QStyleOptionComboBox comboOption;
      comboOption.initFrom(combo);
      const QRect arrow = combo->style()->subControlRect(
          QStyle::CC_ComboBox, &comboOption, QStyle::SC_ComboBoxArrow, combo);
      int glyph = 0;
      for (int y = arrow.top(); y <= arrow.bottom(); ++y)
        for (int x = arrow.left(); x <= arrow.right(); ++x)
          glyph += pixel(combo, {x, y}) !=
                   theme.chrome(QStringLiteral("ChoiceField"));
      QVERIFY(glyph > 4);

      // Text fields type in the code font; read-only text reads as content.
      // The families are what the theme asks for: a platform without the
      // code font (Windows offscreen) resolves it to another face.
      QCOMPARE(edit->font().family(), theme.codeFont().family());
      QVERIFY(box->font().family() != theme.codeFont().family());
      QCOMPARE(pixel(log, log->rect().center()),
               theme.chrome(QStringLiteral("Base")));
      // Dialog buttons carry no icons.
      for (auto *button : buttons->buttons())
        QVERIFY(button->icon().isNull());
      // Splitters inside views are hairlines, like those between docks.
      QSplitter splitter;
      splitter.addWidget(new QWidget);
      splitter.addWidget(new QWidget);
      splitter.ensurePolished();
      QCOMPARE(splitter.handleWidth(), 1);
    }
    theme.setMode(Theme::Mode::Dark);
  }

  void themesDefineEveryColor() {
    auto &theme = Theme::instance();
    for (const auto mode : {Theme::Mode::Dark, Theme::Mode::Light}) {
      theme.setMode(mode);
      for (int role = 0; role < int(ColorRole::Count); ++role)
        QVERIFY2(theme.color(ColorRole(role)).isValid(),
                 qPrintable(QString::number(role)));
    }
    theme.setMode(Theme::Mode::Dark);
    QVERIFY(theme.dark());
    // Visual Studio Code Dark+ editor background.
    QCOMPARE(theme.color(ColorRole::ListingBackground),
             QColor(0x1e, 0x1e, 0x1e));
  }

  void aFastViewStartsTheReplicaOnceTheOwnerHasAProject() {
    QStringList sent, wires;
    QueryService owner(
        [&](const QString &operation, const QJsonObject &, const QString &) {
          sent.append(operation);
          wires.append(QString::number(wires.size() + 1));
          return wires.back();
        });
    owner.setAvailable(true);
    const auto snapshots = [&] {
      return sent.count(QStringLiteral("analysis_snapshot"));
    };
    AnalysisService analysis(owner, QStringLiteral("/nonexistent/worker"));
    // Before a project there is nothing to read ahead.
    analysis.setFastViews(true);
    QTest::qWait(20);
    QCOMPARE(snapshots(), 0);
    QVERIFY(!analysis.replicaStarted());
    analysis.setFastViews(false);
    QObject reader;
    owner.enqueueCommand("open", {{"path", "fixture-one"}}, &reader, {});
    QTRY_COMPARE(sent.size(), 1);
    owner.receive({{"type", "response"},
                   {"request_id", wires.at(0)},
                   {"operation", sent.at(0)},
                   {"project_id", "project-one"},
                   {"revision", "1"},
                   {"status", "ok"}});
    QTRY_COMPARE(owner.projectId(), QStringLiteral("project-one"));
    // Out of fast pseudocode no replica starts for it.
    QTest::qWait(20);
    QCOMPARE(snapshots(), 0);
    QVERIFY(!analysis.replicaStarted());
    // Nor while a large image's discovery holds replicas back, until it
    // lets them start.
    analysis.setSnapshotBlocked(true);
    analysis.setFastViews(true);
    QTest::qWait(20);
    QCOMPARE(snapshots(), 0);
    QVERIFY(!analysis.replicaStarted());
    analysis.setSnapshotBlocked(false);
    QVERIFY(analysis.replicaStarted());
    QTRY_COMPARE(snapshots(), 1);
    // A replica free to start starts when fast pseudocode is turned on; the
    // owner answers both with the one snapshot it is asked for.
    AnalysisService other(owner, QStringLiteral("/nonexistent/worker"));
    QVERIFY(!other.replicaStarted());
    other.setFastViews(true);
    QVERIFY(other.replicaStarted());
  }

  void everyFastPageComesFromTheReplicaThatReadsTheFastText() {
    QStringList sent, wires;
    QueryService owner(
        [&](const QString &operation, const QJsonObject &, const QString &) {
          sent.append(operation);
          wires.append(QString::number(wires.size() + 1));
          return wires.back();
        });
    owner.setAvailable(true);
    QObject reader;
    owner.enqueueCommand("open", {{"path", "fixture-one"}}, &reader, {});
    QTRY_COMPARE(sent.size(), 1);
    owner.receive({{"type", "response"},
                   {"request_id", wires.at(0)},
                   {"operation", sent.at(0)},
                   {"project_id", "project-one"},
                   {"revision", "1"},
                   {"status", "ok"}});
    QTRY_COMPARE(owner.projectId(), QStringLiteral("project-one"));
    AnalysisPool pool(owner, QStringLiteral("/nonexistent/worker"));
    QObject first, second;
    const auto ignore = [](const QJsonObject &) {};
    const QJsonObject one{{"address", "0x1000"}, {"representation", "source"}};
    auto &lane = pool.queries(one, &first);
    QCOMPARE(&lane, &pool.externalQueries());
    lane.subscribe({"decompile", one}, &first, ignore);
    QTRY_COMPARE(lane.pendingReadCount(), 1);
    // While the first replica is busy, another function's source goes to the
    // other one...
    const QJsonObject two{{"address", "0x2000"}, {"representation", "source"}};
    QVERIFY(&pool.queries(two, &second) != &pool.externalQueries());
    // ...but its fast page comes from the first, which holds the fast text.
    const QJsonObject fast{{"address", "0x2000"}, {"representation", "fast"}};
    QCOMPARE(&pool.queries(fast, &second), &pool.externalQueries());
  }

  void analysisReadsGoAheadOfTheOwnersOrdinaryReads() {
    QStringList sent, wires;
    QueryService owner(
        [&](const QString &operation, const QJsonObject &, const QString &) {
          sent.append(operation);
          wires.append(QString::number(wires.size() + 1));
          return wires.back();
        });
    owner.setAvailable(true);
    const auto reply = [&](int at, QJsonObject response = {}) {
      response.insert("type", "response");
      response.insert("request_id", wires.at(at));
      response.insert("operation", sent.at(at));
      response.insert("project_id", "project-one");
      response.insert("revision", "1");
      if (!response.contains("status"))
        response.insert("status", "ok");
      owner.receive(response);
    };
    QObject reader;
    const auto ignore = [](const QJsonObject &) {};
    owner.enqueueCommand("open", {{"path", "fixture-one"}}, &reader, {});
    QTRY_COMPARE(sent.size(), 1);
    reply(0);
    QTRY_COMPARE(owner.projectId(), QStringLiteral("project-one"));
    // The owner has its project: a lane reads beside it from here on.
    AnalysisService analysis(owner, QStringLiteral("/nonexistent/worker"));
    analysis.setOwnerReadsKept(true);
    // An ordinary read runs, and two wait behind it.
    owner.subscribe({"listing", {}}, &reader, ignore);
    QTRY_COMPARE(sent.size(), 2);
    owner.subscribe({"imports", {}}, &reader, ignore);
    owner.subscribe({"exports", {}}, &reader, ignore);
    // A view reads a function: the lane asks the owner what it keeps and what
    // its store holds, which a view waits for.
    analysis.queries().subscribe(
        {"decompile", {{"address", "0x1000"}, {"representation", "source"}}},
        &reader, ignore);
    QTest::qWait(20);
    QCOMPARE(sent.size(), 2);
    reply(1);
    QTRY_COMPARE(sent.size(), 3);
    QCOMPARE(sent.at(2), QStringLiteral("decompile"));
    // Another discovery-complete heartbeat is not a cache miss. The
    // owner is still looking for the view's page.
    analysis.setSnapshotBlocked(false);
    QVERIFY(!analysis.replicaStarted());
    reply(2, {{"status", "error"},
              {"error",
               QJsonObject{{"code", "not_kept"}, {"message", "not kept"}}}});
    QTRY_VERIFY(analysis.replicaStarted());
    QTRY_COMPARE(sent.size(), 4);
    QCOMPARE(sent.at(3), QStringLiteral("kept_renders"));
  }

  void aPageTheOwnerGaveStartsNoReplicaAfterAChange() {
    QStringList sent, wires;
    QueryService owner(
        [&](const QString &operation, const QJsonObject &, const QString &) {
          sent.append(operation);
          wires.append(QString::number(wires.size() + 1));
          return wires.back();
        });
    owner.setAvailable(true);
    const auto reply = [&](int at, QJsonObject response = {},
                           const QString &revision = QStringLiteral("1")) {
      response.insert("type", "response");
      response.insert("request_id", wires.at(at));
      response.insert("operation", sent.at(at));
      response.insert("project_id", "project-one");
      response.insert("revision", revision);
      if (!response.contains("status"))
        response.insert("status", "ok");
      owner.receive(response);
    };
    QObject reader;
    owner.enqueueCommand("open", {{"path", "fixture-one"}}, &reader, {});
    QTRY_COMPARE(sent.size(), 1);
    reply(0);
    QTRY_COMPARE(owner.projectId(), QStringLiteral("project-one"));
    AnalysisService analysis(owner, QStringLiteral("/nonexistent/worker"));
    analysis.setOwnerReadsKept(true);
    // The owner gives the page from a store that holds part of the renders;
    // no replica starts meanwhile.
    analysis.setSnapshotBlocked(true);
    const QJsonObject function{{"address", "0x1000"},
                               {"representation", "source"}};
    QJsonObject page;
    const auto read = [&] {
      page = {};
      analysis.queries().subscribe(
          {"decompile", function}, &reader,
          [&](const QJsonObject &response) { page = response; });
    };
    read();
    QTRY_COMPARE(sent.size(), 2);
    QCOMPARE(sent.at(1), QStringLiteral("decompile"));
    reply(1, {{"payload", QJsonObject{{"etag", "owner-page"}, {"text", "t"}}}});
    QTRY_COMPARE(sent.size(), 3);
    QCOMPARE(sent.at(2), QStringLiteral("kept_renders"));
    reply(2, {{"payload", QJsonObject{{"kept", 1}, {"complete", false}}}});
    QTRY_VERIFY(!page.isEmpty());
    analysis.setSnapshotBlocked(false);
    // A change of names: the view reads the page the owner gave again, and
    // the owner answers for it, with no snapshot for a replica first.
    owner.enqueueCommand("rename", {{"address", "0x10"}, {"name", "n"}},
                         &reader, {});
    QTRY_COMPARE(sent.size(), 4);
    reply(3, {}, QStringLiteral("2"));
    read();
    QTRY_COMPARE(sent.size(), 5);
    QCOMPARE(sent.at(4), QStringLiteral("decompile"));
    QTest::qWait(20);
    QVERIFY(!sent.contains(QStringLiteral("analysis_snapshot")));
  }

  void aReadThatTakesAnEditsPageStartsAReplicaOnlyWhileTheEditIsAnswered() {
    // A view's read answered with the page its edit's reply carried goes to
    // no one, so what a read sent to the owner left behind it is kept by
    // hand: where the session says snapshots may be taken while such a read
    // is on its way, a replica starts.  The read that takes a carried page
    // counts as on its way from the edit's change until the edit has its
    // own answer, and no longer.
    QStringList sent, wires;
    QList<QJsonObject> payloads;
    QueryService *dispatcher = nullptr;
    QueryService owner([&](const QString &operation, const QJsonObject &payload,
                           const QString &) {
      sent.append(operation);
      payloads.append(payload);
      wires.append(QString::number(wires.size() + 1));
      // What the store holds is all of the renders, each time it is asked:
      // by itself that starts no replica.
      if (operation == QLatin1String("kept_renders"))
        QTimer::singleShot(
            0, dispatcher, [&, wire = wires.back(), at = sent.size() - 1] {
              dispatcher->receive(
                  {{"type", "response"},
                   {"request_id", wire},
                   {"operation", sent.at(at)},
                   {"project_id", "project-one"},
                   {"revision", dispatcher->revision()},
                   {"status", "ok"},
                   {"payload", QJsonObject{{"kept", 1}, {"complete", true}}}});
            });
      return wires.back();
    });
    dispatcher = &owner;
    owner.setAvailable(true);
    const auto reply = [&](int at, QJsonObject response,
                           const QString &revision) {
      response.insert("type", "response");
      response.insert("request_id", wires.at(at));
      response.insert("operation", sent.at(at));
      response.insert("project_id", "project-one");
      response.insert("revision", revision);
      if (!response.contains("status"))
        response.insert("status", "ok");
      owner.receive(response);
    };
    // The page of the function as an edit's reply carries it at \p revision.
    const auto carried = [](const QString &name, const QString &revision) {
      QJsonArray answers;
      answers.append(
          QJsonObject{{"status", "ok"},
                      {"payload", QJsonObject{{"etag", name},
                                              {"text", name},
                                              {"project_id", "project-one"},
                                              {"revision", revision}}}});
      return QJsonObject{{"then", answers}};
    };
    QObject reader;
    owner.enqueueCommand("open", {{"path", "fixture-one"}}, &reader, {});
    QTRY_COMPARE(sent.size(), 1);
    reply(0, {}, QStringLiteral("1"));
    QTRY_COMPARE(owner.projectId(), QStringLiteral("project-one"));
    AnalysisService analysis(owner, QStringLiteral("/nonexistent/worker"));
    analysis.setOwnerReadsKept(true);
    const QJsonObject function{{"address", "0x1000"},
                               {"representation", "source"}};
    QString shown;
    const auto read = [&] {
      shown.clear();
      analysis.queries().subscribe(
          {"decompile", function}, &reader, [&](const QJsonObject &response) {
            shown =
                response.value("payload").toObject().value("text").toString();
          });
    };
    // The owner gives the page.
    read();
    QTRY_VERIFY(sent.contains(QStringLiteral("decompile")));
    // The same heartbeat can arrive while a kept read is in flight.
    analysis.setSnapshotBlocked(false);
    QVERIFY(!analysis.replicaStarted());
    reply(int(sent.indexOf(QStringLiteral("decompile"))),
          {{"payload", QJsonObject{{"etag", "page-1"}, {"text", "page-1"}}}},
          QStringLiteral("1"));
    QTRY_COMPARE(shown, QStringLiteral("page-1"));
    QTRY_VERIFY(!owner.hasPending());
    QVERIFY(!analysis.replicaStarted());
    const auto edit = [&](const QString &page, const QString &revision,
                          std::function<void()> answered) {
      const auto before = sent.size();
      owner.enqueueCommand("rename", {{"address", "0x10"}, {"name", page}},
                           &reader, [answered](const QJsonObject &) {
                             if (answered)
                               answered();
                           });
      QTRY_VERIFY(sent.size() > before &&
                  sent.back() == QLatin1String("rename"));
      // The edit carries the read of the page the owner gave.
      QCOMPARE(payloads.back().value("then").toArray().size(), 1);
      reply(int(sent.size()) - 1, carried(page, revision), revision);
    };
    const auto pagesTaken = analysis.pagesTaken();
    const auto ownerReads = analysis.ownerReads();
    // An edit whose page the view reads once the edit has its answer: the
    // page is the carried one, the owner is asked nothing, and the session's
    // word starts no replica.
    bool edited = false;
    edit(QStringLiteral("page-2"), QStringLiteral("2"), [&] { edited = true; });
    QTRY_VERIFY(edited);
    read();
    // Said in the same breath as the read is made: it is no read on its way.
    analysis.setSnapshotBlocked(false);
    QTRY_COMPARE(shown, QStringLiteral("page-2"));
    QCOMPARE(analysis.pagesTaken(), pagesTaken + 1);
    analysis.setSnapshotBlocked(false);
    QTRY_VERIFY(!owner.hasPending());
    QVERIFY(!analysis.replicaStarted());
    // An edit whose page the view reads at its change, as a view shown does;
    // the session says snapshots may be taken only later, when the edit has
    // had its answer: no replica either.
    const auto atTheChange =
        connect(&owner, &QueryService::contextChanged, &reader, read);
    edited = false;
    edit(QStringLiteral("page-3"), QStringLiteral("3"), [&] { edited = true; });
    QTRY_VERIFY(edited);
    QTRY_COMPARE(shown, QStringLiteral("page-3"));
    QCOMPARE(analysis.pagesTaken(), pagesTaken + 2);
    QTRY_VERIFY(!owner.hasPending());
    analysis.setSnapshotBlocked(false);
    QTest::qWait(20);
    QVERIFY(!analysis.replicaStarted());
    // The same, and the session says so as it takes the edit's answer in: the
    // read was on its way then, and a replica starts.
    edit(QStringLiteral("page-4"), QStringLiteral("4"),
         [&] { analysis.setSnapshotBlocked(false); });
    QTRY_COMPARE(shown, QStringLiteral("page-4"));
    QCOMPARE(analysis.pagesTaken(), pagesTaken + 3);
    QTRY_VERIFY(analysis.replicaStarted());
    QTRY_VERIFY(sent.contains(QStringLiteral("analysis_snapshot")));
    // None of the three reads was asked of the owner.
    QCOMPARE(analysis.ownerReads(), ownerReads);
    QCOMPARE(sent.count(QStringLiteral("decompile")), 1);
    disconnect(atTheChange);
  }
};

QTEST_MAIN(WorkbenchUnitTests)
#include "WorkbenchUnitTests.moc"
