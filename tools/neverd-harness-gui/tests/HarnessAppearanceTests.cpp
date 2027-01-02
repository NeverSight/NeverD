//===- HarnessAppearanceTests.cpp - Standalone UI preferences -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise standalone overrides without writing the workbench's settings.
//===----------------------------------------------------------------------===//

#include "Config.h"
#include "app/ComposerImages.h"
#include "app/PathDirectory.h"
#include "app/ProjectDocument.h"
#include "app/ProjectGit.h"
#include "app/QuickMarkdownDocument.h"
#include "app/SourceSyntax.h"
#include "client/ImageInput.h"
#include "client/WorkspaceClient.h"
#include "platform/AppearanceSettings.h"
#include "platform/HarnessAppearance.h"
#include "platform/Translation.h"
#include "platform/WorkbenchSettings.h"
#include "tests/GuiModelServer.h"

#include <QAccessibilityHints>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QFontDatabase>
#include <QFontInfo>
#include <QGuiApplication>
#include <QImage>
#include <QInputMethodEvent>
#include <QJSValue>
#include <QJsonDocument>
#include <QLocale>
#include <QMimeData>
#include <QProcess>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QScreen>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QStyleHints>
#include <QTemporaryDir>
#include <QTextCursor>
#include <QTextLayout>
#include <QUrl>
#include <QWheelEvent>
#include <QtTest>
#include <initializer_list>
#include <memory>

using namespace neverd::harness;

class HarnessAppearanceTests : public QObject {
  Q_OBJECT

  // These fixtures check English strings and search terms. An isolated data
  // directory alone still inherits the language of the user's workbench.
  static QString useEnglish(HarnessAppearance &appearance) {
    auto values = appearance.preferences();
    values["language"] = "en";
    return appearance.save(values);
  }

  static QQuickItem *visibleItem(QQuickItem *root, const QString &name) {
    QList<QQuickItem *> items{root};
    while (!items.isEmpty()) {
      auto *item = items.takeLast();
      if (item->objectName() == name && item->isVisible())
        return item;
      items.append(item->childItems());
    }
    return nullptr;
  }

  // The face can change the painted color independently of glyphColor.
  static void checkButtonInk(QQuickItem *button, const QVariant &ink) {
    QVERIFY(button);
    auto *body = button->property("contentItem").value<QQuickItem *>();
    QVERIFY(body && !body->childItems().isEmpty());
    QCOMPARE(body->childItems().first()->property("paint"), ink);
  }

  static void checkCommandInk(QQuickWindow &window, QQmlEngine &engine,
                              QQuickItem *button) {
    QVERIFY(button);
    const auto *theme =
        engine.singletonInstance<QObject *>("NeverD.Harness", "Theme");
    QVERIFY(theme);
    button->setProperty("hoverEnabled", true);
    QTest::mouseMove(&window, {1, 1});
    QTRY_VERIFY(!button->property("hovered").toBool());
    checkButtonInk(button, theme->property("secondary"));
    QTest::mouseMove(
        &window, button->mapToScene(button->boundingRect().center()).toPoint());
    QTRY_VERIFY(button->property("hovered").toBool());
    checkButtonInk(button, theme->property("text"));
    QTest::mouseMove(&window, {1, 1});
    QTRY_VERIFY(!button->property("hovered").toBool());
    checkButtonInk(button, theme->property("secondary"));
  }

  static void checkNoteSelection(QQmlEngine &engine, QQuickItem *note) {
    QVERIFY(note);
    const auto *theme =
        engine.singletonInstance<QObject *>("NeverD.Harness", "Theme");
    QVERIFY(theme);
    QCOMPARE(note->property("selectionColor"),
             theme->property("passageSelection"));
    QCOMPARE(note->property("selectedTextColor"),
             theme->property("passageSelectionText"));
  }

  static bool waitForFrame(QQuickWindow &window) {
    QSignalSpy frame(&window, &QQuickWindow::frameSwapped);
    window.update();
    return frame.wait();
  }

  // Opt-in screenshots of the real sheet, not a duplicate test layout.
  static void captureSheet(QQuickWindow &window, QQmlEngine &engine,
                           HarnessAppearance &appearance, const QString &name) {
    const auto path = qEnvironmentVariable("NEVERD_HARNESS_UI_CAPTURES");
    if (path.isEmpty())
      return;
    const auto prefs = appearance.preferences();
    const auto size = window.size();
    for (const auto *theme : {"dark", "light", "hc-dark", "hc-light"}) {
      auto values = prefs;
      values["theme"] = theme;
      values["language"] = "zh-CN";
      values["interfacePx"] = 14;
      QCOMPARE(appearance.save(values), QString{});
      engine.retranslate();
      window.resize(1080, 736);
      QVERIFY(waitForFrame(window));
      QVERIFY(waitForFrame(window));
      QVERIFY(
          window.grabWindow().save(path + "/" + name + "-" + theme + ".png"));
    }
    window.resize(size);
    QCOMPARE(appearance.save(prefs), QString{});
    engine.retranslate();
    QVERIFY(waitForFrame(window));
  }

  // A temporary home directory does not isolate the native clipboard.
  static bool hasIsolatedClipboard() {
    return QGuiApplication::platformName() == "offscreen";
  }

  // A disposable repository, local identity and empty local hook folder.
  // Remote tests use a local bare repo, never credentials or the source tree.
  struct GitFixture {
    QDir root;
    QByteArray operator()(const QStringList &arguments) const {
      QProcess command;
      command.setWorkingDirectory(root.path());
      auto env = QProcessEnvironment::systemEnvironment();
      for (const auto &key : env.keys())
        if (key.startsWith("GIT_", Qt::CaseInsensitive))
          env.remove(key);
      env.insert("GIT_CONFIG_NOSYSTEM", "1");
      // Git for Windows rejects Qt's null device as a configuration path.
      env.insert("GIT_CONFIG_GLOBAL", root.absoluteFilePath("gitconfig"));
      command.setProcessEnvironment(env);
      command.start("git", arguments);
      if (!command.waitForFinished() ||
          command.exitStatus() != QProcess::NormalExit ||
          command.exitCode() != 0)
        return "git failed: " + command.readAllStandardError();
      return command.readAllStandardOutput();
    }
    void init() const {
      const auto &git = *this;
      QCOMPARE(git({"init", "-q"}), "");
      configure();
    }
    void configure() const {
      const auto &git = *this;
      QCOMPARE(git({"config", "user.name", "Editor test"}), "");
      QCOMPARE(git({"config", "user.email", "test@example.invalid"}), "");
      QCOMPARE(git({"config", "commit.gpgsign", "false"}), "");
      QCOMPARE(git({"config", "core.autocrlf", "false"}), "");
      QCOMPARE(git({"config", "core.hooksPath", ".git/test-hooks"}), "");
    }
  };

  // Sample both straight edges, away from the caret and the rounded ends.
  // A focus decoration can be drawn over an otherwise unchanged border.
  static bool evenInputEdges(QQuickWindow &window, QQuickItem *face) {
    const QImage frame = window.grabWindow();
    // The software grab can return physical pixels tagged as 1x. Map
    // scene coordinates using the window, not the image metadata.
    const auto scale = window.devicePixelRatio();
    const auto center = face->mapToScene(QPointF(face->width() / 2, 0)) * scale;
    const int x = qRound(center.x());
    const int top = qRound(center.y());
    const int bottom = qRound(center.y() + face->height() * scale) - 1;
    if (!frame.valid(x, top) || !frame.valid(x, bottom))
      return false;
    // Fractional scale can rasterize a hairline across two pixels. Check
    // the strongest contrast in each band rather than matching one pixel.
    const auto band = [&](int y, int step) {
      const int fill = qGray(frame.pixel(x, y + step * qRound(4 * scale)));
      int contrast = 0;
      for (int i = 0; i < qRound(2 * scale); ++i)
        contrast = std::max(contrast,
                            qAbs(qGray(frame.pixel(x, y + step * i)) - fill));
      return contrast;
    };
    return qAbs(band(top, 1) - band(bottom, -1)) < 20;
  }

  static QPoint textPoint(QQuickItem *editor, int position) {
    QRectF rect;
    QMetaObject::invokeMethod(editor, "positionToRectangle",
                              Q_RETURN_ARG(QRectF, rect), Q_ARG(int, position));
    return editor->mapToScene(rect.center()).toPoint();
  }

private slots:
  void initTestCase() {
    const auto theme = QFINDTESTDATA("../ui/Theme.qml");
    QVERIFY(!theme.isEmpty());
    qmlRegisterSingletonType(QUrl::fromLocalFile(theme), "NeverD.Harness", 1, 0,
                             "Theme");
    qmlRegisterType<AttachmentPreview>("NeverD.Harness", 1, 0,
                                       "AttachmentPreview");
    qmlRegisterType<ProjectGit>("NeverD.Harness", 1, 0, "ProjectGit");
    qmlRegisterType<ProjectDocument>("NeverD.Harness", 1, 0, "ProjectDocument");
    qmlRegisterType<PathDirectory>("NeverD.Harness", 1, 0, "PathDirectory");
    qmlRegisterType<QuickMarkdownDocument>("NeverD.Harness", 1, 0,
                                           "MarkdownDocument");
  }

  // A conversation of several turns used to open at its first message, and
  // a question sent from there stayed out of view: the transcript waited for
  // the height of a last message that was never created.
  void aConversationOpensAtItsLatestMessage_data() {
    QTest::addColumn<int>("turns");
    QTest::newRow("one turn") << 1;
    QTest::newRow("four turns") << 4;
    QTest::newRow("forty turns") << 40;
  }
  void aConversationOpensAtItsLatestMessage() {
    QFETCH(int, turns);
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/ChatTranscript.qml");
    QVERIFY(!path.isEmpty());
    QQmlComponent component(&engine);
    component.setData(
        "import QtQuick\nChatTranscript { width: 640; height: 360 }",
        QUrl::fromLocalFile(path).resolved(QUrl("TranscriptTest.qml")));
    QQuickWindow window;
    window.resize(640, 360);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *list = qobject_cast<QQuickItem *>(root.get());
    QVERIFY(list);
    list->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const auto turn = [](int index) {
      QString answer;
      for (int line = 0; line < 40; ++line)
        answer +=
            QString("Paragraph %1 of answer %2.\n\n").arg(line).arg(index);
      return QVariantList{QVariantMap{{"id", QString("q%1").arg(index)},
                                      {"role", "user"},
                                      {"text", "Question"},
                                      {"status", "saved"}},
                          QVariantMap{{"id", QString("a%1").arg(index)},
                                      {"role", "assistant"},
                                      {"text", answer},
                                      {"status", "done"}}};
    };
    // The view is at its end and stays there: no later measurement moves it.
    const auto settledAtEnd = [&] {
      if (!root->property("atYEnd").toBool())
        return false;
      const auto position = root->property("contentY").toReal();
      QTest::qWait(60);
      return root->property("atYEnd").toBool() &&
             root->property("contentY").toReal() == position;
    };
    QVariantList messages;
    for (int index = 0; index < turns; ++index)
      messages += turn(index);
    root->setProperty("messages", messages);
    QTRY_COMPARE(root->property("count").toInt(), 2 * turns);
    QTRY_VERIFY(root->property("contentHeight").toReal() > 360);
    QTRY_VERIFY(settledAtEnd());
    // The next question and its answer come into view as they arrive.
    messages += turn(turns);
    root->setProperty("messages", messages);
    QTRY_COMPARE(root->property("count").toInt(), 2 * turns + 2);
    QTRY_VERIFY(settledAtEnd());

    // New content must not take a reader away from an earlier turn. The
    // return button lives in the viewport, not in the scrolling delegate.
    auto *latest = list->findChild<QQuickItem *>("jumpToLatest");
    QVERIFY(latest);
    QVERIFY(!latest->isVisible());
    // A wheel notch can carry a tiny pixel hint as well. Do not scroll
    // twice, lose fractions of a notch or accelerate a precision gesture.
    const auto scroll = [&](int angle, int pixels,
                            Qt::ScrollPhase phase = Qt::NoScrollPhase) {
      const QPoint point(250, 156);
      QWheelEvent event(point, window.mapToGlobal(point), {0, pixels},
                        {0, angle}, Qt::NoButton, Qt::NoModifier, phase, false);
      QCoreApplication::sendEvent(&window, &event);
    };
    const auto y = [&] { return list->property("contentY").toReal(); };
    // A stream following the live edge yields as soon as the user
    // scrolls back, even with another line in flight.
    auto reply = messages.last().toMap();
    reply["status"] = "running";
    const auto appendLine = [&] {
      reply["text"] = reply["text"].toString() + "More text.\n\n";
      messages.last() = reply;
      root->setProperty("messages", messages);
    };
    appendLine();
    QTRY_VERIFY(settledAtEnd());
    appendLine();
    QTest::qWait(35);
    scroll(120, 3);
    QVERIFY(!list->property("followTail").toBool());
    QTRY_VERIFY(!list->property("wheelGliding").toBool());
    const qreal paused = y();
    appendLine();
    QTest::qWait(180);
    QVERIFY(!list->property("followTail").toBool());
    QVERIFY(qAbs(y() - paused) < 1);
    QTRY_VERIFY(!latest->property("text").toString().isEmpty());
    scroll(-1200, 0);
    QTRY_VERIFY(settledAtEnd());
    const qreal end = y();
    scroll(120, 3);
    // The step is immediate, even on desktops configured for one line.
    QVERIFY(end - y() > 20);
    QTRY_VERIFY(!list->property("wheelGliding").toBool());
    const qreal notch = end - y();
    QVERIFY(notch < list->height());
    QVERIFY(!list->property("followTail").toBool());
    QTRY_VERIFY(latest->isVisible());
    QVERIFY(latest->property("text").toString().isEmpty());
    // A status change alone is not fresh reply text.
    reply["status"] = "done";
    messages.last() = reply;
    root->setProperty("messages", messages);
    QVERIFY(latest->property("text").toString().isEmpty());
    for (int i = 0; i < 4; ++i)
      scroll(30, 0);
    QTRY_VERIFY(!list->property("wheelGliding").toBool());
    QVERIFY(qAbs(end - y() - 2 * notch) < 1);
    const qreal beforeGesture = y();
    scroll(120, 18, Qt::ScrollUpdate);
    QCOMPARE(y(), beforeGesture - 18);
    scroll(0, -18, Qt::ScrollEnd);
    QCOMPARE(y(), beforeGesture);
    scroll(-240, 0);
    QTRY_VERIFY(settledAtEnd());
    QVERIFY(list->property("followTail").toBool());
    QVERIFY(QMetaObject::invokeMethod(list, "positionViewAtBeginning"));
    scroll(-120, 0);
    scroll(120, 0);
    QTRY_VERIFY(latest->isVisible());
    messages += turn(turns + 1);
    root->setProperty("messages", messages);
    QTRY_VERIFY(list->property("atYBeginning").toBool());
    QTRY_VERIFY(!latest->property("text").toString().isEmpty());
    const auto center = latest->mapToScene(latest->boundingRect().center());
    QTest::mouseClick(&window, Qt::LeftButton, {}, center.toPoint());
    QTRY_VERIFY(settledAtEnd());
    QVERIFY(list->property("followTail").toBool());
    QVERIFY(!latest->isVisible());

    // A paused reader should still see the same paragraph after reflow,
    // even when most of the transcript is outside the delegate cache.
    scroll(480, 0);
    QQmlExpression bodyExpression(qmlContext(list), list,
                                  "itemAtIndex(count - 1).messageBody");
    auto *body = bodyExpression.evaluate().value<QQuickItem *>();
    QVERIFY(body);
    const auto height = body->height();
    QQmlExpression hit(qmlContext(body), body,
                       "positionAt(0, mapFromItem(null, 0, 20).y)");
    const int pos = hit.evaluate().toInt();
    QVERIFY(pos > 0);
    QQmlExpression line(
        qmlContext(body), body,
        QString("mapToItem(null, 0, positionToRectangle(%1).y).y").arg(pos));
    const auto before = line.evaluate().toReal();
    QVERIFY(!line.hasError());
    appearance.adjustReadingSize(3);
    // A remaining wheel animation would still target the old document
    // coordinates, even if the first reflow frame lands on the right line.
    QVERIFY(!list->property("wheelGliding").toBool());
    QTRY_VERIFY(body->height() > height);
    QTRY_VERIFY(qAbs(before - line.evaluate().toReal()) < 30);
    QVERIFY(!list->property("followTail").toBool());
  }

  // The usage line asks how wide it may be, to put the cache figure on a
  // line of its own where one line does not fit. Its own width follows its
  // text until a layout has set it, so asking that made the text depend on
  // itself when the usage of a shown answer arrived.
  void usageArrivesOnAShownAnswer() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/ChatTranscript.qml");
    QVERIFY(!path.isEmpty());
    QQmlComponent component(&engine);
    component.setData(
        "import QtQuick\nChatTranscript { width: 640; height: 360 }",
        QUrl::fromLocalFile(path).resolved(QUrl("TranscriptTest.qml")));
    QQuickWindow window;
    window.resize(640, 360);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *list = qobject_cast<QQuickItem *>(root.get());
    QVERIFY(list);
    list->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QTest::failOnWarning(QRegularExpression("Binding loop"));
    const QVariantMap question{{"id", "q"},
                               {"role", "user"},
                               {"text", "Question"},
                               {"status", "saved"}};
    QVariantMap answer{{"id", "a"},
                       {"role", "assistant"},
                       {"text", "Working"},
                       {"status", "running"}};
    root->setProperty("messages", QVariantList{question, answer});
    QTRY_COMPARE(root->property("count").toInt(), 2);
    // The usage lines of the messages, as the view's item tree has them.
    const auto usageLines = [&] {
      QList<QQuickItem *> found, open{list};
      while (!open.isEmpty()) {
        auto *item = open.takeFirst();
        if (item->objectName() == "turnUsage")
          found.append(item);
        open += item->childItems();
      }
      return found;
    };
    const auto usageText = [&] {
      QStringList shown;
      for (const auto *item : usageLines())
        if (item->isVisible())
          shown.append(item->property("text").toString());
      return shown.join('|');
    };
    QTRY_COMPARE(usageLines().size(), 2);
    QCOMPARE(usageText(), QString());
    answer["text"] = "Done";
    answer["status"] = "done";
    answer["turnUsage"] = QVariantMap{{"input", 123456},
                                      {"output", 2345},
                                      {"elapsedMs", 65000},
                                      {"cached", 61728},
                                      {"cacheIncomplete", false}};
    root->setProperty("messages", QVariantList{question, answer});
    const auto oneLine =
        QString("%1 in / %2 out · 1m 5s elapsed · Cache hits %3 (50%)")
            .arg(QLocale().toString(123456), QLocale().toString(2345),
                 QLocale().toString(61728));
    QTRY_VERIFY(visibleItem(list, "usageToggle"));
    auto *toggle = visibleItem(list, "usageToggle");
    QCOMPARE(toggle->property("text").toString(), "1m 5s");
    QVERIFY(usageText().isEmpty());
    toggle->forceActiveFocus();
    QTest::keyClick(&window, Qt::Key_Space);
    QTRY_COMPARE(usageText(), oneLine);
    // A column too narrow for the line gives the cache figure its own, and
    // a wide one takes it back.
    list->setWidth(260);
    QTRY_VERIFY(toggle->mapToItem(list, QPointF()).x() >= 0);
    QTRY_COMPARE(usageText(), QString(oneLine).replace(" · Cache", "\nCache"));
    list->setWidth(640);
    QTRY_COMPARE(usageText(), oneLine);
    QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
    QTRY_VERIFY(usageText().isEmpty());
    QVERIFY(toggle->isVisible());

    answer["status"] = "succeeded";
    for (const auto &key : {QString("verified"), QString("unverified")}) {
      auto usage = answer["turnUsage"].toMap();
      usage["delivery"] = key;
      answer["turnUsage"] = usage;
      root->setProperty("messages", QVariantList{question, answer});
      QTRY_VERIFY(visibleItem(list, "messageStatus"));
      QTRY_COMPARE(
          visibleItem(list, "messageStatus")->property("text").toString(),
          key == "verified" ? QString("Output constraints verified")
                            : QString("Generated · not verified"));
    }
    answer["edited"] = true;
    root->setProperty("messages", QVariantList{question, answer});
    QTRY_VERIFY(!visibleItem(list, "messageStatus"));

    // Interruptions can have both usage and a long, translated notice.
    list->setWidth(260);
    list->setProperty("allowQuote", true);
    answer["status"] = "interrupted";
    answer["edited"] = true;
    root->setProperty("messages", QVariantList{question, answer});
    QTRY_VERIFY(visibleItem(list, "messageStatus"));
    auto *status = visibleItem(list, "messageStatus");
    QTRY_VERIFY(status->property("lineCount").toInt() > 1);
    QTRY_VERIFY(status->mapToItem(toggle, QPointF(0, status->height())).y() <=
                0);
    QTest::qWait(50);
  }

  // The sheet for ARM/Thumb function modes: what NeverD holds fills the
  // field, a refusal leaves what was typed, and after saving the sheet shows
  // what the asserted functions begin with.
  void functionModesEditorFollowsWhatNeverDHolds() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/FunctionModesEditor.qml");
    QVERIFY(!path.isEmpty());
    QQmlComponent component(&engine, QUrl::fromLocalFile(path));
    QQuickWindow window;
    window.resize(560, 420);
    std::unique_ptr<QObject> editor(component.create());
    QVERIFY2(editor, qPrintable(component.errorString()));
    auto *item = qobject_cast<QQuickItem *>(editor.get());
    QVERIFY(item);
    item->setParentItem(window.contentItem());
    item->setWidth(520);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QTest::failOnWarning(QRegularExpression("."));
    const auto named = [&](const QString &name) {
      QList<QQuickItem *> found, open{item};
      while (!open.isEmpty()) {
        auto *each = open.takeFirst();
        if (each->objectName() == name)
          found.append(each);
        open += each->childItems();
      }
      return found;
    };
    const auto one = [&](const QString &name) -> QQuickItem * {
      const auto found = named(name);
      return found.size() == 1 ? found.first() : nullptr;
    };
    auto *field = one("functionModesField");
    auto *status = one("functionModesStatus");
    auto *save = one("functionModesSave");
    QVERIFY(field && status && save);
    QSignalSpy saved(editor.get(), SIGNAL(saveRequested(QString)));
    const auto hold = [&](QVariantMap modes) {
      editor->setProperty("modes", modes);
    };

    // Nothing is known yet: the field waits.
    QCOMPARE(editor->property("phase").toString(), QString("reading"));
    QVERIFY(!field->isEnabled() && !save->isEnabled());
    QVERIFY(status->isVisible() &&
            !status->property("text").toString().isEmpty());
    QVERIFY(QMetaObject::invokeMethod(editor.get(), "save"));
    QCOMPARE(saved.size(), 0);

    // A failed read cannot be repaired by saving a blank or stale field.
    hold({{"name", "validate"}, {"state", "failed"}, {"error", "No worker."}});
    QVERIFY(status->isVisible());
    QVERIFY(!field->isVisible() && !save->isVisible());
    QVERIFY(QMetaObject::invokeMethod(editor.get(), "save"));
    QCOMPARE(saved.size(), 0);

    hold({{"name", "validate"}, {"state", "ready"}, {"text", "0x1874:arm"}});
    QVERIFY(field->isEnabled() && save->isEnabled());
    QCOMPARE(field->property("text").toString(), QString("0x1874:arm"));
    QVERIFY(!status->isVisible());

    // A refusal says why and leaves what the person typed.
    field->setProperty("text", "0x1874:arm, 0x424");
    QVERIFY(QMetaObject::invokeMethod(editor.get(), "save"));
    QCOMPARE(saved.size(), 1);
    QCOMPARE(saved[0][0].toString(), QString("0x1874:arm, 0x424"));
    hold({{"name", "validate"}, {"state", "saving"}, {"text", "0x1874:arm"}});
    QVERIFY(!field->isEnabled() && !save->isEnabled());
    hold({{"name", "validate"},
          {"state", "failed"},
          {"text", "0x1874:arm, 0x424"},
          {"error", "Enter each address once."}});
    QVERIFY(field->isEnabled());
    QCOMPARE(field->property("text").toString(), QString("0x1874:arm, 0x424"));
    QCOMPARE(status->property("text").toString(),
             QString("Enter each address once."));

    // Saved: what NeverD kept, and what each function now begins with. One
    // that does not decode says so in place of code.
    hold({{"name", "validate"},
          {"state", "saved"},
          {"text", "0x424:thumb, 0x1874:arm"},
          {"more", 3},
          {"decoded",
           QVariantList{QVariantMap{{"address", "0x424"},
                                    {"mode", "thumb"},
                                    {"code", ""},
                                    {"issue", "nothing decodes here"}},
                        QVariantMap{{"address", "0x1874"},
                                    {"mode", "arm"},
                                    {"code", "push {r11, lr}; add r11, sp, #4"},
                                    {"issue", ""}}}}});
    QCOMPARE(field->property("text").toString(),
             QString("0x424:thumb, 0x1874:arm"));
    QTRY_COMPARE(named("functionModesDecoded").size(), 2);
    const auto rows = named("functionModesDecoded");
    QCOMPARE(rows[0]->property("text").toString(),
             QString("0x424  thumb  nothing decodes here"));
    QCOMPARE(rows[1]->property("text").toString(),
             QString("0x1874  arm  push {r11, lr}; add r11, sp, #4"));
    QVERIFY(status->isVisible());

    // A shallow sheet scrolls its contents, not the actions or the title.
    item->setHeight(180);
    auto *scroll = one("functionModesScroll");
    QVERIFY(scroll);
    auto *view = scroll->property("contentItem").value<QQuickItem *>();
    QVERIFY(view);
    QTRY_VERIFY(view->property("contentHeight").toReal() > view->height());
    const auto saveTop = [&] { return save->mapToItem(item, QPointF()).y(); };
    QTRY_VERIFY(saveTop() >= scroll->height());
    QVERIFY(saveTop() + save->height() <= item->height());
    const auto top = saveTop();
    const auto end = view->property("contentHeight").toReal() - view->height();
    view->setProperty("contentY", end);
    QTRY_VERIFY(rows.last()->mapToItem(scroll, QPointF()).y() <
                scroll->height());
    QCOMPARE(saveTop(), top);
    QCOMPARE(saved.size(), 1);

    // An image that takes no modes: the reason shows and nothing is typed.
    hold({{"name", "plain"},
          {"state", "unsupported"},
          {"error", "This object is not one."}});
    QVERIFY(!field->isEnabled() && !save->isEnabled());
    QCOMPARE(status->property("text").toString(),
             QString("This object is not one."));
    QTRY_COMPARE(named("functionModesDecoded").size(), 0);

    // What is held about another object is not this sheet's.
    hold({{"name", "other"}, {"state", "ready"}, {"text", "0x10:arm"}});
    editor->setProperty("current", false);
    QCOMPARE(editor->property("phase").toString(), QString("reading"));
    QVERIFY(!field->isEnabled());
  }

  void ordinaryUsageHasNoCeilingAndGoalsShowTheirOwnBudget() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/RunBudgetLabel.qml");
    QVERIFY(!path.isEmpty());
    QQmlComponent component(&engine, QUrl::fromLocalFile(path));
    QQuickWindow window;
    window.resize(650, 80);
    std::unique_ptr<QObject> label(component.create());
    QVERIFY2(label, qPrintable(component.errorString()));
    auto *item = qobject_cast<QQuickItem *>(label.get());
    QVERIFY(item);
    item->setParentItem(window.contentItem());
    window.show();
    label->setProperty("run", QVariantMap{{"tokens", 4200060}, {"limit", 0}});
    QTRY_VERIFY(item->isVisible());
    QVERIFY(!label->property("text").toString().isEmpty());
    QVERIFY(!label->property("text").toString().contains('/'));
    label->setProperty(
        "run", QVariantMap{{"tokens", 100}, {"limit", 0}, {"goal", true}});
    QVERIFY(label->property("text").toString().startsWith("Goal"));
    QVERIFY(!label->property("text").toString().contains('/'));
    label->setProperty("run", QVariantMap{{"tokens", 100}, {"limit", 500}});
    QVERIFY(label->property("text").toString().contains('/'));
  }

  void expertTeamDispatchesInTheSelectedChat() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    QQuickWindow window;
    window.resize(800, 650);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const auto path = QFINDTESTDATA("../ui/Conversation.qml");
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
ExpertTeam {
    id: team
    width: 360
    property string record: ""
    backend: QtObject {
        property string activeId: "project"
        property var activeProject: ({sessionId:"main"})
        property var modelSettings: ({maxAgents: 3, maxDepth: 1})
        property var expertLimits: ({nameLength:64, timeout:60000, minTimeout:100, maxTimeout:3600000,
                                     attempts:0, maxAttempts:2147483647, tokens:0,
                                     questionLength:65536, seconds:0, maxSeconds:2147483647})
        property var goal: ({})
        property string toolAccess: "full"
        property bool running: false
        property var pendingInputs: []
        property var expertTeam: []
        property var expertActivity: ({})
        property var expertBatch: ({})
        property var sideChat: ({id:"side", running:false, pendingInputs:[], expertTeam:[]})
        function previewBatch(path) {
            team.record = "preview/" + path
            return {revision:"approved", name:"stock", count:3, root:"/project", base:"/project/seed",
                    batches:path === "test input.json" ? ["alpha","beta"] : undefined,
                    runner:"/project/convert.py", checker:"/project/check.py",
                    updater:"/project/update.py", publish:"/project/delivery"}
        }
        function startBatch(side, spec) {
            team.record = ["batch",side,spec.projectId,spec.sessionId,spec.manifest,
                           spec.revision,spec.attempts,spec.tokenBudget,spec.timeoutMs,
                           spec.repairReserveTokens ?? "none"].join("/")
            return true
        }
        function startExpert(side, spec) {
            team.record = [side, spec.projectId, spec.sessionId, spec.taskName, spec.task,
                           spec.attempts, spec.tokenBudget, spec.timeoutMs].join("/")
            return true
        }
        function askExpert(side, spec) {
            team.record = ["ask",side,spec.projectId,spec.sessionId,spec.taskName,
                           spec.task,spec.tokenBudget,spec.timeLimitSeconds].join("/")
            return !("script" in spec || "target" in spec || "attempts" in spec)
        }
        function steerExpert(side, name, job, text) {
            team.record = ["update",side,name,job,text].join("/")
            return true
        }
        function expertAnswer(side, name, job) {
            return ["full",side,name,job].join("/")
        }
        function armExpertCheck(side, spec) {
            team.record = "arm/" + side + "/" + spec.sessionId + "/" + spec.taskName
            return true
        }
        function cancelExpert(side, name, job) {
            team.record = "stop/" + side + "/" + name + "/" + job
            return true
        }
    }
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("ExpertTest.qml")));
    std::unique_ptr<QObject> panel(component.createWithInitialProperties(
        {{"parent", QVariant::fromValue(window.contentItem())}}));
    QVERIFY2(panel, qPrintable(component.errorString()));
    auto *backend = panel->property("backend").value<QObject *>();
    QVERIFY(backend);
    auto *root = window.contentItem();
    const auto item = [root](const QString &name) {
      return visibleItem(root, name);
    };
    QVERIFY(!panel->property("visible").toBool());
    // Even without a receipt strip, the slash command can open the form.
    QVERIFY(QMetaObject::invokeMethod(panel.get(), "openTeam"));
    QTRY_VERIFY(item("expertSeconds") && item("expertAssignment"));
    QVERIFY(!item("expertTarget") && !item("expertScript") &&
            !item("expertAttempts"));
    item("expertName")->setProperty("text", "review");
    item("expertAssignment")->setProperty("text", "Inspect the data");
    item("expertTokens")->setProperty("text", "8200");
    for (auto bad : {"-1", "3.5", "2147483648"}) {
      item("expertSeconds")->setProperty("text", bad);
      QVERIFY(!item("submitExpert")->isEnabled());
    }
    item("expertSeconds")->setProperty("text", "60");
    QVERIFY(item("submitExpert")->isEnabled());
    QVERIFY(QMetaObject::invokeMethod(item("submitExpert"), "click"));
    QCOMPARE(panel->property("record").toString(),
             "ask/false/project/main/review/Inspect the data/8200/60");
    QTRY_VERIFY(!item("submitExpert"));
    QVERIFY(QMetaObject::invokeMethod(panel.get(), "openTeam"));
    QTRY_VERIFY(item("switchQuestionMode"));
    QVERIFY(QMetaObject::invokeMethod(item("switchQuestionMode"), "click"));
    QTRY_VERIFY(item("expertName") && item("expertScript") &&
                item("expertTarget") && item("expertAssignment"));
    item("expertName")->setProperty("text", "rows");
    item("expertScript")->setProperty("text", "/path with spaces/check.py");
    item("expertTarget")->setProperty("text", "rows.txt");
    auto *submit = item("submitExpert");
    QVERIFY(submit && !submit->isEnabled());
    item("expertAssignment")->setProperty("text", "Prepare rows");
    checkNoteSelection(engine, item("expertAssignment"));
    QVERIFY(item("expertAttempts") && item("expertTokens"));
    QVERIFY(!item("batchRepairReserve"));
    for (auto bad : {"-1", "3.5", "9007199254740992"}) {
      item("expertAttempts")->setProperty("text", bad);
      QVERIFY(!submit->isEnabled());
    }
    item("expertAttempts")->setProperty("text", "0");
    item("expertTokens")->setProperty("text", "x");
    QVERIFY(!submit->isEnabled());
    item("expertTokens")->setProperty("text", "12500");
    backend->setProperty("toolAccess", "read-only");
    QVERIFY(!submit->isEnabled());
    backend->setProperty("toolAccess", "full");
    QVERIFY(submit->isEnabled());
    QVERIFY(QMetaObject::invokeMethod(submit, "click"));
    QCOMPARE(panel->property("record").toString(),
             "false/project/main/rows/Prepare rows/0/12500/60000");
    QTRY_VERIFY(!item("submitExpert"));
    backend->setProperty("expertTeam",
                         QVariantList{QVariantMap{{"task_name", "rows"},
                                                  {"job_id", "instance-1"},
                                                  {"status", "checking"},
                                                  {"attempt", 2},
                                                  {"attempt_limit", 4},
                                                  {"active", true},
                                                  {"target", "rows.txt"}}});
    QTRY_VERIFY(panel->property("visible").toBool());
    QVERIFY(panel->property("text").toString().contains("rows"));
    QVERIFY(QMetaObject::invokeMethod(panel.get(), "click"));
    QTRY_VERIFY(item("stopExpert"));
    QVERIFY(!item("updateExpert"));
    QVERIFY(QMetaObject::invokeMethod(item("stopExpert"), "click"));
    QCOMPARE(panel->property("record").toString(),
             "stop/false/rows/instance-1");
    // Never transfer an open editor or the last script to another chat.
    panel->setProperty("side", true);
    QTRY_VERIFY(!item("stopExpert"));
    QVERIFY(QMetaObject::invokeMethod(panel.get(), "openTeam"));
    QTRY_VERIFY(item("switchQuestionMode"));
    QVERIFY(QMetaObject::invokeMethod(item("switchQuestionMode"), "click"));
    QTRY_VERIFY(item("expertName") && item("expertScript") &&
                item("expertTarget") && item("armNextExpert"));
    QCOMPARE(item("expertScript")->property("text").toString(), "");
    item("expertName")->setProperty("text", "rows");
    item("expertScript")->setProperty("text", "/tmp/test.py");
    item("expertTarget")->setProperty("text", "copy.txt");
    QVERIFY(QMetaObject::invokeMethod(item("armNextExpert"), "click"));
    submit = item("submitExpert");
    QVERIFY(submit && submit->isEnabled());
    QVERIFY(QMetaObject::invokeMethod(submit, "click"));
    QCOMPARE(panel->property("record").toString(), "arm/true/side/rows");
    QTRY_VERIFY(!item("submitExpert"));
    QVERIFY(QMetaObject::invokeMethod(panel.get(), "openBatch"));
    QTRY_VERIFY(item("batchManifest") && !item("expertName") &&
                !item("expertAssignment") && !item("armNextExpert"));
    submit = item("submitExpert");
    QVERIFY(submit);
    item("batchManifest")->setProperty("text", "test input.json");
    item("expertAttempts")->setProperty("text", "3");
    auto *reserve = item("batchRepairReserve");
    QVERIFY(reserve && reserve->property("text").toString().isEmpty());
    QVERIFY(submit->isEnabled());
    reserve->setProperty("text", "250");
    QVERIFY(!submit->isEnabled()); // No finite total.
    item("expertTokens")->setProperty("text", "1200");
    for (auto bad : {"-1", "0.5", "1200", "1201", "x"}) {
      reserve->setProperty("text", bad);
      QVERIFY(!submit->isEnabled());
    }
    reserve->setProperty("text", "250");
    QVERIFY(submit->isEnabled());
    QVERIFY(item("batchReserveHint"));
    QVERIFY(
        item("batchReserveHint")->property("text").toString().contains("950"));
    QVERIFY(QMetaObject::invokeMethod(submit, "click"));
    QCOMPARE(panel->property("record").toString(), "preview/test input.json");
    QTRY_VERIFY(item("batchReview"));
    for (auto part : {"stock", "alpha", "beta", "convert.py", "check.py",
                      "update.py", "delivery"})
      QVERIFY(item("batchReview")->property("text").toString().contains(part));
    item("expertAttempts")->setProperty("text", "0");
    QVERIFY(!submit->isEnabled());
    item("expertAttempts")->setProperty("text", "3");
    reserve->setProperty("text", "");
    item("expertTokens")->setProperty("text", "");
    QVERIFY(!submit->isEnabled());
    item("expertTokens")->setProperty("text", "1200");
    reserve->setProperty("text", "250");
    QVERIFY(submit->isEnabled());
    // A changed path always requires a new preview before dispatch.
    item("batchManifest")->setProperty("text", "batch.json");
    QTRY_VERIFY(!item("batchReview"));
    QVERIFY(QMetaObject::invokeMethod(submit, "click"));
    QCOMPARE(panel->property("record").toString(), "preview/batch.json");
    backend->setProperty("toolAccess", "read-only");
    QVERIFY(!submit->isEnabled());
    backend->setProperty("toolAccess", "full");
    QVERIFY(QMetaObject::invokeMethod(submit, "click"));
    QCOMPARE(panel->property("record").toString(),
             "batch/true/project/side/batch.json/approved/3/1200/60000/250");
    QTRY_VERIFY(!item("submitExpert"));
    // The next review must not inherit the previous batch's spending limits.
    QVERIFY(QMetaObject::invokeMethod(panel.get(), "openBatch"));
    QTRY_VERIFY(item("batchRepairReserve"));
    QCOMPARE(item("batchRepairReserve")->property("text").toString(), "");
    QCOMPARE(item("expertTokens")->property("text").toString(), "");
    submit = item("submitExpert");
    QVERIFY(submit && submit->isEnabled());
    QVERIFY(QMetaObject::invokeMethod(submit, "click"));
    QTRY_VERIFY(item("batchReview"));
    QVERIFY(QMetaObject::invokeMethod(submit, "click"));
    QCOMPARE(panel->property("record").toString(),
             "batch/true/project/side/batch.json/approved/0/0/60000/none");
    QTRY_VERIFY(!item("submitExpert"));
    panel->setProperty("side", false);
    QVariantMap worker{{"task_name", "look"},
                       {"job_id", "job-1"},
                       {"status", "working"},
                       {"active", true},
                       {"source", "agent"}};
    backend->setProperty("expertTeam", QVariantList{worker});
    backend->setProperty(
        "expertActivity",
        QVariantMap{{"job-1", QVariantMap{{"canSteer", true}}}});
    QVERIFY(QMetaObject::invokeMethod(panel.get(), "openTeam"));
    QTRY_VERIFY(item("updateExpert"));
    QVERIFY(QMetaObject::invokeMethod(item("updateExpert"), "click"));
    QTRY_VERIFY(item("expertAssignment") && !item("expertTokens"));
    QVERIFY(item("expertName")->property("readOnly").toBool());
    item("expertAssignment")->setProperty("text", "Only row 3");
    QVERIFY(item("submitExpert")->isEnabled());
    // A new job with the same name must not receive the previous correction.
    backend->setProperty("expertActivity", QVariantMap{});
    QVERIFY(!item("submitExpert")->isEnabled());
    backend->setProperty(
        "expertActivity",
        QVariantMap{{"job-1", QVariantMap{{"canSteer", true}}}});
    QVERIFY(QMetaObject::invokeMethod(item("submitExpert"), "click"));
    QCOMPARE(panel->property("record").toString(),
             "update/false/look/job-1/Only row 3");
    QTRY_VERIFY(!item("submitExpert"));
    worker.insert("status", "succeeded");
    worker.insert("active", false);
    worker.insert("answer", "preview");
    worker.insert("truncated", true);
    backend->setProperty("expertTeam", QVariantList{worker});
    QVERIFY(QMetaObject::invokeMethod(panel.get(), "openTeam"));
    QTRY_VERIFY(item("fullExpertAnswer"));
    QVERIFY(QMetaObject::invokeMethod(item("fullExpertAnswer"), "click"));
    QTRY_VERIFY(item("expertDetails")
                    ->property("text")
                    .toString()
                    .contains("full/false/look/job-1"));
    QVERIFY(QMetaObject::invokeMethod(item("resumeExpert"), "click"));
    QTRY_VERIFY(item("expertAssignment") && !item("expertScript"));
    QCOMPARE(item("expertName")->property("text").toString(), "look");
    item("expertAssignment")->setProperty("text", "What about row 4?");
    QVERIFY(QMetaObject::invokeMethod(item("submitExpert"), "click"));
    QCOMPARE(panel->property("record").toString(),
             "ask/false/project/main/look/What about row 4?/0/0");
    QTRY_VERIFY(!item("submitExpert"));
    backend->setProperty("expertTeam", QVariantList{});
    backend->setProperty("expertBatch", QVariantMap{{"batch_id", "batch-1"},
                                                    {"batch_name", "beta"},
                                                    {"batch_index", 2},
                                                    {"batch_count", 4},
                                                    {"name", "stock"},
                                                    {"active", true},
                                                    {"status", "replaying"},
                                                    {"passed", 2},
                                                    {"count", 3},
                                                    {"round", 2}});
    QTRY_VERIFY(panel->property("text").toString().contains("2/3"));
    QVERIFY(panel->property("text").toString().contains("2/4"));
    QVERIFY(panel->property("text").toString().contains("beta"));
    QVERIFY(QMetaObject::invokeMethod(panel.get(), "click"));
    QTRY_VERIFY(item("stopExpert"));
    QVERIFY(QMetaObject::invokeMethod(item("stopExpert"), "click"));
    QCOMPARE(panel->property("record").toString(), "stop/false/stock/batch-1");

    // A CLI predating questions still supports checked assignments and batches.
    panel->setProperty("side", true);
    QTRY_VERIFY(!item("submitExpert"));
    auto limits =
        backend->property("expertLimits").value<QJSValue>().toVariant().toMap();
    QVERIFY(limits.remove("questionLength"));
    limits.remove("seconds");
    limits.remove("maxSeconds");
    backend->setProperty("expertLimits", limits);
    QVERIFY(QMetaObject::invokeMethod(panel.get(), "openTeam"));
    QTRY_VERIFY(item("expertScript") && item("expertTarget"));
    QVERIFY(!item("expertSeconds") && !item("switchQuestionMode"));
    QVERIFY(item("switchExpertMode"));
    QVERIFY(QMetaObject::invokeMethod(item("switchExpertMode"), "click"));
    QTRY_VERIFY(item("batchManifest"));
    QVERIFY(!item("switchQuestionMode"));
    QVERIFY(item("switchExpertMode"));
    QCOMPARE(item("switchExpertMode")->property("text").toString(),
             "New assignment");
    QVERIFY(QMetaObject::invokeMethod(item("switchExpertMode"), "click"));
    QTRY_VERIFY(item("expertScript") && item("expertTarget"));
    QCOMPARE(panel->property("record").toString(), "stop/false/stock/batch-1");
  }

  void goalEditorKeepsRoundsIndependentOfTheBudget() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    QQuickWindow window;
    window.resize(800, 560);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const auto path = QFINDTESTDATA("../ui/GoalEditor.qml");
    QQmlComponent component(&engine);
    component.setData(R"(
import QtQuick
GoalEditor {
    property int submitted: -1
    backend: QtObject {
        property bool running: false
        property var goal: ({defaultTokenBudget:0, defaultRoundLimit:256, stallLimit:3, reviewLimit:3})
        function startGoal(text, tokens, rounds) {
            submitted = tokens
            return rounds === 256
        }
        function updateGoal(text, tokens, rounds) {
            submitted = tokens
            return rounds === 5
        }
        function resumeGoal() { return true }
    }
}
)",
                      QUrl::fromLocalFile(path).resolved(QUrl("GoalTest.qml")));
    std::unique_ptr<QObject> editor(component.createWithInitialProperties(
        {{"parent", QVariant::fromValue(window.contentItem())}}));
    QVERIFY2(editor, qPrintable(component.errorString()));
    auto *tokens = editor->findChild<QQuickItem *>("goalTokens");
    auto *rounds = editor->findChild<QQuickItem *>("goalRounds");
    auto *submit = editor->findChild<QQuickItem *>("submitGoal");
    QVERIFY(tokens && rounds && submit);
    editor->setProperty("initialObjective", "Check the result");
    QVERIFY(QMetaObject::invokeMethod(editor.get(), "open"));
    QTRY_VERIFY(editor->property("opened").toBool());
    QCOMPARE(tokens->property("text").toString(), "");
    QCOMPARE(tokens->property("placeholderText").toString(), "Unlimited");
    QCOMPARE(rounds->property("text").toString(), "256");
    checkNoteSelection(engine,
                       editor->findChild<QQuickItem *>("goalObjective"));
    for (const auto &bad : {"0", "-1", "1.5", "9007199254740992"}) {
      tokens->setProperty("text", bad);
      QVERIFY(!submit->isEnabled());
    }
    tokens->setProperty("text", "");
    rounds->setProperty("text", "0");
    QVERIFY(!submit->isEnabled());
    rounds->setProperty("text", "256");
    QVERIFY(submit->isEnabled());
    QVERIFY(QMetaObject::invokeMethod(submit, "click"));
    QTRY_VERIFY(!editor->property("visible").toBool());
    QCOMPARE(editor->property("submitted").toInt(), 0);

    auto *backend = editor->property("backend").value<QObject *>();
    QVERIFY(backend);
    backend->setProperty("goal", QVariantMap{{"id", "saved"},
                                             {"objective", "Review"},
                                             {"status", "paused"},
                                             {"tokenBudget", 200},
                                             {"usedTokens", 100},
                                             {"roundLimit", 5},
                                             {"rounds", 2}});
    QVERIFY(QMetaObject::invokeMethod(editor.get(), "open"));
    QTRY_VERIFY(editor->property("opened").toBool());
    QCOMPARE(tokens->property("text").toString(), "200");
    QCOMPARE(rounds->property("text").toString(), "5");
    tokens->setProperty("text", "100");
    QVERIFY(!submit->isEnabled());
    auto *clear = editor->findChild<QQuickItem *>("clearGoalTokenLimit");
    QVERIFY(clear && clear->isVisible());
    QVERIFY(QMetaObject::invokeMethod(clear, "click"));
    QCOMPARE(tokens->property("text").toString(), "");
    rounds->setProperty("text", "2");
    QVERIFY(!submit->isEnabled());
    rounds->setProperty("text", "5");
    editor->setProperty("submitted", -1);
    QVERIFY(QMetaObject::invokeMethod(submit, "click"));
    QTRY_VERIFY(!editor->property("visible").toBool());
    QCOMPARE(editor->property("submitted").toInt(), 0);

    auto done = backend->property("goal").toMap();
    done["status"] = "completed";
    done["defaultTokenBudget"] = 0;
    done["defaultRoundLimit"] = 256;
    backend->setProperty("goal", done);
    QVERIFY(QMetaObject::invokeMethod(editor.get(), "open"));
    QTRY_VERIFY(editor->property("opened").toBool());
    QCOMPARE(tokens->property("text").toString(), "");
    QCOMPARE(rounds->property("text").toString(), "256");
    QVERIFY(QMetaObject::invokeMethod(editor.get(), "close"));
    QTRY_VERIFY(!editor->property("visible").toBool());
    done["status"] = "blocked";
    done["reviewLimitReached"] = true;
    done["reviewCount"] = 3;
    done["reviewLimit"] = 3;
    done["reviewNote"] = "<b>Need report B</b>";
    done["summary"] = QString("Status line\n\n").repeated(10);
    backend->setProperty("goal", done);
    QVERIFY(QMetaObject::invokeMethod(editor.get(), "open"));
    QTRY_VERIFY(editor->property("opened").toBool());
    // A review longer than the form must not scroll the objective away
    // during the opening focus change.
    auto *form = editor->property("contentItem").value<QQuickItem *>();
    QVERIFY(form);
    auto *scroll = form->property("contentItem").value<QQuickItem *>();
    QVERIFY(scroll);
    QVERIFY(waitForFrame(window));
    QVERIFY(scroll->property("contentHeight").toReal() > scroll->height());
    QTRY_COMPARE(scroll->property("contentY"), scroll->property("originY"));
    const auto *heading = editor->findChild<QQuickItem *>("goalReviewHeading");
    QVERIFY(heading && heading->isVisible());
    QCOMPARE(heading->property("text").toString(), "Completion review · 3/3");
    auto *note = editor->findChild<QQuickItem *>("goalReviewNote");
    QVERIFY(note && note->isVisible());
    QVERIFY(note->property("readOnly").toBool());
    QVERIFY(note->property("selectByMouse").toBool());
    QVERIFY(QMetaObject::invokeMethod(note, "selectAll"));
    QCOMPARE(note->property("selectedText").toString(),
             done["reviewNote"].toString());
    // Reaching the review limit must not hide the actual final failure
    // or repeat the introductory limit message.
    auto *reason = editor->findChild<QQuickItem *>("goalError");
    QVERIFY(reason);
    done["reviewNote"] = "";
    done["error"] = "Review truncated.";
    backend->setProperty("goal", done);
    QVERIFY(reason->isVisible());
    QCOMPARE(reason->property("text").toString(), "Review truncated.");
    done["error"] = "Review limit reached. Start a new goal to continue.";
    backend->setProperty("goal", done);
    QVERIFY(!reason->isVisible());
    QCOMPARE(submit->property("text").toString(), "Start new goal");
    QVERIFY(!editor->property("editing").toBool());
  }

  void pausedGoalResumesWithoutACumulativeLimit() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/GoalStrip.qml");
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
GoalStrip {
    property bool resumed: false
    backend: QtObject {
        property bool running: false
        property var goal: ({status:"paused", tokenBudget:0, usedTokens:300,
                             rounds:1, roundLimit:5})
        function resumeGoal() { resumed = true }
    }
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("GoalStripTest.qml")));
    std::unique_ptr<QObject> strip(component.create());
    QVERIFY2(strip, qPrintable(component.errorString()));
    auto *toggle = strip->findChild<QQuickItem *>("toggleGoal");
    QVERIFY(toggle);
    QSignalSpy edit(strip.get(), SIGNAL(editRequested()));
    QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
    QVERIFY(strip->property("resumed").toBool());
    QCOMPARE(edit.count(), 0);
    // A reservation can exhaust a finite budget before the counter reaches it.
    auto *backend = strip->property("backend").value<QObject *>();
    QVERIFY(backend);
    backend->setProperty("goal", QVariantMap{{"status", "budget_exhausted"},
                                             {"tokenBudget", 400},
                                             {"usedTokens", 300},
                                             {"rounds", 1},
                                             {"roundLimit", 5}});
    QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
    QCOMPARE(edit.count(), 1);
    backend->setProperty("goal", QVariantMap{{"status", "active"},
                                             {"reviewing", true},
                                             {"reviewCount", 1},
                                             {"reviewLimit", 3},
                                             {"rounds", 1},
                                             {"roundLimit", 256}});
    QCOMPARE(strip->property("stateText").toString(), "Reviewing completion");
    QVERIFY(toggle->isEnabled());

    // A worker can stop without invoking a reviewer. Show its reason, even
    // for a multi-line objective, without growing the strip over the chat.
    auto goal = backend->property("goal").toMap();
    goal["reviewing"] = false;
    goal["status"] = "blocked";
    goal["summary"] = "Missing quantity.\nSupply the green card.";
    goal["objective"] = "Check quantities";
    backend->setProperty("goal", goal);
    auto *reason = strip->findChild<QQuickItem *>("goalStopReason");
    QVERIFY(reason && reason->isVisible());
    QCOMPARE(reason->property("text").toString(),
             "Missing quantity. Supply the green card.");
    const auto height = strip->property("implicitHeight").toReal();
    goal["objective"] = "Check quantities\nCheck dates\nCheck totals";
    goal["reviewNote"] = "Need more\ncontext.";
    backend->setProperty("goal", goal);
    QCOMPARE(reason->property("text").toString(), "Need more context.");
    QCOMPARE(strip->property("implicitHeight").toReal(), height);
    goal["error"] = "No new evidence.";
    backend->setProperty("goal", goal);
    QCOMPARE(reason->property("text").toString(), "No new evidence.");
    goal["status"] = "failed";
    goal["error"] = "Duplicate report.";
    backend->setProperty("goal", goal);
    QCOMPARE(reason->property("text").toString(), "Duplicate report.");
    goal["status"] = "budget_exhausted";
    goal["estimated"] = true;
    backend->setProperty("goal", goal);
    QVERIFY(reason->property("text").toString().contains("estimates"));
    goal["estimated"] = false;
    backend->setProperty("goal", goal);
    QVERIFY(!reason->isVisible());
  }

  void publicDraftConfirmation() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
ContextMeter {
    id: meter
    property int reads: 0
    property int writes: 0
    usage: ({textOnlyHistory:true})
    sideContext: true
    sessionBackend: QtObject {
        property var sideChat: ({id:"source", running:false})
        function previewPublicDraft(side) {
            if (!side) return {}
            ++meter.reads
            return {total:3, revision:"v", choices:[
                {id:"q", role:"user", quote:"> /compact"},
                {id:"a", role:"assistant", quote:"> <b>答</b>\n> \n> Second line\n> > Quoted line"}]}
        }
        function createPublicDraft(side, selection) {
            if (side && selection.revision === "v" && selection.ids.join() === "a,q")
                ++meter.writes
            return true
        }
    }
}
)",
        QUrl::fromLocalFile(QFINDTESTDATA("../ui/ContextMeter.qml"))
            .resolved(QUrl("DraftTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *meter = qobject_cast<QQuickItem *>(root.get());
    QQuickWindow window;
    window.resize(410, 590);
    meter->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const auto find = [&](const char *name) {
      return visibleItem(window.contentItem(), name);
    };
    QVERIFY(QMetaObject::invokeMethod(meter, "click"));
    QTRY_VERIFY(find("previewPublicDraft"));
    QCOMPARE(meter->property("reads").toInt(), 0);
    QVERIFY(QMetaObject::invokeMethod(find("previewPublicDraft"), "click"));
    QTRY_VERIFY(find("publicText1"));
    QCOMPARE(meter->property("reads").toInt(), 1);
    QVERIFY(find("confirmPublicDraft"));
    QVERIFY(!find("confirmPublicDraft")->isEnabled());
    // Only the list condenses the quotation. Newlines or markup must
    // neither expand a row nor disappear from the read-only draft.
    QVERIFY(find("publicText0"));
    QCOMPARE(find("publicText1")->height(), find("publicText0")->height());
    const auto before = find("publicText0")->mapToScene(QPointF());
    QCOMPARE(find("publicText1")->property("excerpt").toString(),
             "<b>答</b> Second line > Quoted line");
    QVERIFY(QMetaObject::invokeMethod(find("publicText1"), "click"));
    QVERIFY(waitForFrame(window));
    QCOMPARE(find("publicText0")->mapToScene(QPointF()), before);
    QVERIFY(QMetaObject::invokeMethod(find("publicText0"), "click"));
    QVERIFY(find("publicDraftPreview"));
    QCOMPARE(find("publicDraftPreview")->property("text").toString(),
             "> /compact\n\n> <b>答</b>\n> \n> Second line\n> > Quoted line");
    QCOMPARE(meter->property("writes").toInt(), 0);
    QVERIFY(QMetaObject::invokeMethod(find("confirmPublicDraft"), "click"));
    QCOMPARE(meter->property("writes").toInt(), 1);
  }

  void contextReviewIsOnDemand() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    const auto path = QFINDTESTDATA("../ui/ContextMeter.qml");
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
ContextMeter {
    id: meter
    property int reads: 0
    property string selected: ""
    property string located: ""
    property string quoted: ""
    onQuoteRequested: text => quoted = text
    onSourceRequested: id => located = id
    sideContext: true
    sessionBackend: QtObject {
        property var sideChat: ({running: false, messages: [
            {id:"first", role:"user", text:"/task\n<b>MAPLE</b>"}]})
        function previewNextContext(side) {
            ++meter.reads
            return {through:4, summary:true, stopReason:"stream", manualRetry:true,
                    origin:{kind:"fork", sessionId:"root", messageId:"first"},
                    retainedRanges:[{first:1,last:1},{first:5,last:8}],
                    lastAnswer:8, projection:{tokens:800,mayCompact:true},
                    contextAttempts:[{ranges:[{first:5,last:7}], omissions:[
                        {number:6, reason:"capacity", omittedCharacters:42}]}],
                    recoveries:[{number:2,answerRetriesLeft:0,serverWaitMs:5000}],
                    entries:[{kind:"record",number:2,excerpt:"<b>hello</b>"}],
                    sources:meter.reads > 1 ? [{id:"first", number:1, role:"user", edited:true,
                        branchable:true, kind:"excerpt", excerpt:"<b>MAPLE</b>"}] : null,
                    branchId:side ? "side" : "main"}
        }
    }
    onBranchRequested: id => selected = id
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("ReviewTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *meter = qobject_cast<QQuickItem *>(root.get());
    QQuickWindow window;
    window.resize(380, 550);
    meter->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QVERIFY(QMetaObject::invokeMethod(meter, "click"));
    QTRY_VERIFY(visibleItem(window.contentItem(), "reviewNextContext"));
    QCOMPARE(root->property("reads").toInt(), 0);
    QVERIFY(QMetaObject::invokeMethod(
        visibleItem(window.contentItem(), "reviewNextContext"), "click"));
    QTRY_VERIFY(visibleItem(window.contentItem(), "previewContextBranch"));
    QCOMPARE(root->property("reads").toInt(), 1);
    QCOMPARE(root->property("selected").toString(), QString{});
    auto *boundary = visibleItem(window.contentItem(), "contextBoundary");
    QVERIFY(boundary);
    QCOMPARE(boundary->property("text").toString(),
             "Summary through message 4");
    auto *stop = visibleItem(window.contentItem(), "lastChatStop");
    QVERIFY(stop);
    QVERIFY(stop->property("text").toString().contains("Send a message"));
    auto *origin = visibleItem(window.contentItem(), "contextOrigin");
    QVERIFY(origin);
    QVERIFY(origin->property("text").toString().contains("Parent: root"));
    QVERIFY(origin->property("text").toString().contains("#1, #5–8"));
    QVERIFY(origin->property("text").toString().contains(
        "Next input estimate: 800"));
    QVERIFY(origin->property("text").toString().contains(
        "Sent for #8 · Attempt 1: #5–7"));
    QVERIFY(
        origin->property("text").toString().contains("42 characters omitted"));
    auto *item = visibleItem(window.contentItem(), "contextSource2");
    QVERIFY(item);
    // A mirrored scrollbar must not paint over a left-to-right excerpt.
    auto *sources = visibleItem(window.contentItem(), "contextSources");
    QVERIFY(sources);
    QCOMPARE(item->mapToItem(sources, QPointF()).x(), 0);
    QVERIFY(QQmlProperty(window.contentItem(), "LayoutMirroring.enabled",
                         qmlContext(meter))
                .write(true));
    QVERIFY(QQmlProperty(window.contentItem(),
                         "LayoutMirroring.childrenInherit", qmlContext(meter))
                .write(true));
    // Changing direction recreates ListView delegates.
    QVERIFY(waitForFrame(window));
    item = visibleItem(window.contentItem(), "contextSource2");
    origin = visibleItem(window.contentItem(), "contextOrigin");
    QVERIFY(item && origin);
    QVERIFY(item->property("mirrored").toBool());
    const auto gutter = sources->width() - item->width();
    QVERIFY(gutter > 0);
    QCOMPARE(item->mapToItem(sources, QPointF()).x(), gutter);
    QCOMPARE(origin->mapToItem(sources, QPointF()).x(), gutter);
    QVERIFY(item->property("text").toString().contains("0 / — / —"));
    QVERIFY(item->property("text").toString().contains("5000 ms"));
    QVERIFY(QMetaObject::invokeMethod(
        visibleItem(window.contentItem(), "previewContextBranch"), "click"));
    QCOMPARE(root->property("selected").toString(), "side");
    for (const auto *action : {"locateContextSource", "quoteContextSource",
                               "previewContextBranch"}) {
      QTRY_VERIFY(!visibleItem(window.contentItem(), "previewContextBranch"));
      QVERIFY(QMetaObject::invokeMethod(meter, "click"));
      QTRY_VERIFY(visibleItem(window.contentItem(), "reviewNextContext"));
      QVERIFY(QMetaObject::invokeMethod(
          visibleItem(window.contentItem(), "reviewNextContext"), "click"));
      QTRY_VERIFY(visibleItem(window.contentItem(), "contextSource1"));
      auto *source = visibleItem(window.contentItem(), "contextSource1");
      if (QByteArrayView(action) == "locateContextSource") {
        const auto *theme =
            engine.singletonInstance<QObject *>("NeverD.Harness", "Theme");
        auto *face = source->property("background").value<QQuickItem *>();
        QVERIFY(theme && face);
        source->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY(source->property("visualFocus").toBool());
        QCOMPARE(QQmlProperty(face, "border.width").read().toInt(), 1);
        QCOMPARE(QQmlProperty(face, "border.color").read().value<QColor>(),
                 theme->property("quietFocus").value<QColor>());
      }
      const auto label = source->property("text").toString();
      QVERIFY(label.contains("Partial request") && label.contains("<b>MAPLE"));
      QVERIFY(label.contains("Replaces previous version"));
      QVERIFY(QMetaObject::invokeMethod(source, "click"));
      QTRY_VERIFY(visibleItem(window.contentItem(), action));
      QCOMPARE(root->property("selected").toString(), "side");
      QVERIFY(QMetaObject::invokeMethod(
          visibleItem(window.contentItem(), action), "click"));
      QCOMPARE(root->property("located").toString(), "first");
    }
    QCOMPARE(root->property("quoted").toString(), "> /task\n> <b>MAPLE</b>");
    QCOMPARE(root->property("selected").toString(), "first");
  }

  void resumeWorkReceipts() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    const auto path = QFINDTESTDATA("../ui/ContextMeter.qml");
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
ContextMeter {
    id: meter
    property int reads: 0
    property string located: ""
    property string session: "one"
    onSourceRequested: id => located = id
    sideContext: true
    sessionBackend: QtObject {
        property var sideChat: ({id: meter.session, running: false})
        property var goal: ({objective: "parent-only"})
        function researchPlan(side) {
            return {steps:[{title: side ? "pending-task" : "parent-only", status:"pending"}],
                    questions:["open-question"]}
        }
        function previewNextContext(side) {
            ++meter.reads
            return {entries:[], resume:{pending:["queued-text"],paused:true,review:true,
                     verified:1,needsOriginal:2,protectedCount:3},
                    sources:[{id:"answer", number:4, role:"assistant", delivery:"verified",
                     kind:"full", excerpt:"<b>answer</b>", timeline:[
                     {before:0,ranges:[{first:1,last:2}],omissions:[]},
                     {ranges:[{first:3,last:3}],summary:true,omissions:[]}]}]}
        }
    }
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("ResumeTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *meter = qobject_cast<QQuickItem *>(root.get());
    QQuickWindow window;
    window.resize(380, 550);
    meter->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    for (int i = 0; i < 2; ++i) {
      QVERIFY(QMetaObject::invokeMethod(meter, "click"));
      QTRY_VERIFY(visibleItem(window.contentItem(), "resumeWork"));
      QCOMPARE(meter->property("reads").toInt(), i);
      QVERIFY(QMetaObject::invokeMethod(
          visibleItem(window.contentItem(), "resumeWork"), "click"));
      QTRY_VERIFY(visibleItem(window.contentItem(), "contextOrigin"));
      auto *origin = visibleItem(window.contentItem(), "contextOrigin");
      const auto heading = origin->property("text").toString();
      for (auto text :
           {"pending-task", "open-question", "Queued: 1 · Paused",
            "queued-text", "Approval request pending", "Verified outputs: 1"})
        QVERIFY2(heading.contains(text), qPrintable(heading));
      QVERIFY(!heading.contains("parent-only"));
      QTRY_VERIFY(visibleItem(window.contentItem(), "contextSource4"));
      auto *row = visibleItem(window.contentItem(), "contextSource4");
      const auto text = row->property("text").toString();
      QVERIFY(text.contains("Sent to summarizer: #1–2"));
      QVERIFY(text.contains("Sent for #4 · Attempt 1: #3 + Summary"));
      QVERIFY(text.endsWith("Output constraints verified"));
      QVERIFY(QMetaObject::invokeMethod(row, "click"));
      QTRY_VERIFY(visibleItem(window.contentItem(), "locateContextSource"));
      if (!i) {
        meter->setProperty("session", "two");
        QVERIFY(meter->property("located").toString().isEmpty());
      } else {
        QVERIFY(QMetaObject::invokeMethod(
            visibleItem(window.contentItem(), "locateContextSource"), "click"));
        QCOMPARE(meter->property("located").toString(), "answer");
      }
      QTRY_VERIFY(!visibleItem(window.contentItem(), "locateContextSource"));
    }
  }

  void compactSelectionsAreReversible() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
CompactSelection {
    width: 400
    property string protectedSample: ""
    transcript: ({messages:[{id:"q",text:"April 19 at the park."}], sideContext:true,
        backend:{
            setContextProtection: function(side, value) {
                if (!side || value.id !== "q" || value.session !== "root") return false
                protectedSample = value.text
                return true
            },
            previewNextContext: function(side) {
                return {session:"root", revision:"new", sources:[{id:"q", role:"user", number:1,
                    kind:"full", pinKey:"turn", excerpt:"April", protectedText:protectedSample}]}
            }
        }})
    Component.onCompleted: reset({revision:"saved", session:"root", focusLimit:100,
        bytesPerToken:3, sources:[{role:"user", id:"q", number:1, kind:"full",
            pinKey:"turn", excerpt:"April"}]})
}
)",
        QUrl::fromLocalFile(QFINDTESTDATA("../ui/CompactSelection.qml"))
            .resolved(QUrl("PickerTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *passage = root->findChild<QObject *>("compactPassage");
    auto *keep = root->findChild<QObject *>("keepPassage");
    QVERIFY(passage && keep);
    auto *menu =
        QQmlExpression(qmlContext(passage), passage, "ContextMenu.menu")
            .evaluate()
            .value<QObject *>();
    QVERIFY(menu);
    QCOMPARE(menu->property("editor").value<QObject *>(), passage);
    QVERIFY(!menu->property("writable").toBool());
    QCOMPARE(passage->property("text").toString(), "April 19 at the park.");
    QVERIFY(QMetaObject::invokeMethod(passage, "select", Q_ARG(int, 0),
                                      Q_ARG(int, 8)));
    QVERIFY(menu->property("selection").toBool());
    QVERIFY(QMetaObject::invokeMethod(keep, "click"));
    QCOMPARE(passage->property("text").toString(), "April 19");
    QVERIFY(root->property("customized").toBool());
    QVERIFY(QMetaObject::invokeMethod(keep, "click"));
    QVERIFY(!root->property("customized").toBool());
    QCOMPARE(passage->property("text").toString(), "April 19 at the park.");
    auto *protect = root->findChild<QObject *>("protectPassage");
    QVERIFY(protect);
    QVERIFY(QMetaObject::invokeMethod(passage, "select", Q_ARG(int, 0),
                                      Q_ARG(int, 8)));
    QVERIFY(QMetaObject::invokeMethod(protect, "click"));
    QCOMPARE(passage->property("text").toString(), "April 19");
    QCOMPARE(protect->property("text").toString(), "Remove protection");
    QVERIFY(!root->property("customized").toBool());
    QVERIFY(QMetaObject::invokeMethod(protect, "click"));
    QCOMPARE(passage->property("text").toString(), "April 19 at the park.");
  }

  void receiptAlertUsesReportedSessionTokens() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
ContextMeter {
    sessionBackend: QtObject {
        property string activeId: "p"
        property var activeProject: ({sessionId:"one"})
        function usageReport(side, tariff) {
            return {active:{provider:"fixture",model:"test",route:"r"},
                    session:{requests:1,unknown:1},turns:[],posts:[]}
        }
    }
    usage: ({tokens:3000,sessionTotals:{input:80,output:19}})
}
)",
        QUrl::fromLocalFile(QFINDTESTDATA("../ui/ContextMeter.qml"))
            .resolved(QUrl("AlertTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *meter = qobject_cast<QQuickItem *>(root.get());
    QQuickWindow window;
    window.resize(500, 640);
    meter->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QVERIFY(QMetaObject::invokeMethod(meter, "click"));
    QTRY_VERIFY(visibleItem(window.contentItem(), "reviewCosts"));
    QVERIFY(QMetaObject::invokeMethod(
        visibleItem(window.contentItem(), "reviewCosts"), "click"));
    QTRY_VERIFY(visibleItem(window.contentItem(), "tokenThreshold"));
    visibleItem(window.contentItem(), "tokenThreshold")
        ->setProperty("text", "100");
    auto *refresh = visibleItem(window.contentItem(), "priceReceipts");
    QVERIFY(refresh && QMetaObject::invokeMethod(refresh, "click"));
    QCOMPARE(meter->property("threshold").toInt(), 100);
    QVERIFY(!meter->property("reached").toBool());
    meter->setProperty(
        "usage", QVariantMap{{"sessionTotals",
                              QVariantMap{{"input", 80}, {"output", 20}}}});
    QVERIFY(meter->property("reached").toBool());
    auto *backend = qvariant_cast<QObject *>(meter->property("sessionBackend"));
    QVERIFY(backend);
    backend->setProperty("activeProject", QVariantMap{{"sessionId", "two"}});
    QVERIFY(!meter->property("reached").toBool());
  }

  void costReportKeepsItsFieldsAndActionsWithinReach() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    QQmlComponent component(&engine);
    component.setData(R"(
import QtQuick
Item {
    id: host
    property bool unavailable: false
    property int calls: 0
    CostReport {
        backend: QtObject {
            function usageReport(side, tariff) {
                ++host.calls
                if (host.unavailable) return {unavailable:true}
                if (tariff.hit && !tariff.output) return {invalidTariff:true}
                const receipt = {hit:0, miss:100, output:20, unknown:tariff.hit ? 0 : 1, requests:1}
                if (tariff.hit) receipt.lowerUSD = 0
                return {active:{provider:"Studio",model:"<b>test</b>",route:"r"},
                        session:receipt,turns:Array.from({length:24}, (_, i) =>
                            Object.assign({},receipt,{
                                utc:"2026-12-" + String(i+1).padStart(2,"0") + "T08:23:16.003Z",
                                hit:2330*(i+2), miss:1067*(i+1), output:163*(i+1)
                            }))}
            }
        }
        onSetThreshold: amount => threshold = amount
    }
}
)",
                      QUrl::fromLocalFile(QFINDTESTDATA("../ui/CostReport.qml"))
                          .resolved(QUrl("ReceiptsTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    QQuickWindow window;
    window.resize(720, 690);
    qobject_cast<QQuickItem *>(root.get())->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *sheet = root->findChild<QObject *>("costReport");
    QVERIFY(sheet && QMetaObject::invokeMethod(sheet, "inspect"));
    const auto find = [&](const QString &name) {
      return visibleItem(window.contentItem(), name);
    };
    const auto rect = [](QQuickItem *item) {
      return item ? item->mapRectToScene(
                        QRectF(0, 0, item->width(), item->height()))
                  : QRectF();
    };
    QTRY_VERIFY(find("priceReceipts"));
    QTRY_VERIFY(find("rateHit") && find("rateHit")->width() > 0 &&
                rect(find("rateHit")).top() > 0);
    auto *hit = find("rateHit");
    auto *miss = find("rateMiss");
    auto *output = find("rateOutput");
    auto *alarm = find("tokenThreshold");
    auto *refresh = find("priceReceipts");
    auto *copy = find("copyUsageReport");
    QVERIFY(hit && miss && output && alarm && copy);
    hit->setProperty("text", "0");
    miss->setProperty("text", "0");
    alarm->setProperty("text", "900");
    QVERIFY(QMetaObject::invokeMethod(refresh, "click"));
    QCOMPARE(sheet->property("threshold").toInt(), 0);
    QVERIFY(find("costError"));
    output->setProperty("text", "0");
    QVERIFY(QMetaObject::invokeMethod(refresh, "click"));
    QCOMPARE(sheet->property("threshold").toInt(), 900);
    QVERIFY(!find("costError"));
    auto *price = find("sessionPrice");
    QVERIFY(price);
    // Blank rates were unknown. An explicit zero must remain a price.
    QVERIFY(price->property("text").toString().contains(
        QLocale().toString(0.0, 'f', 8)));
    auto *label = find("rateHitLabel");
    QVERIFY(label && label->property("text").toString() == "Hit");
    QTRY_VERIFY(rect(label).bottom() <= rect(hit).top());
    QTRY_COMPARE(rect(hit).top(), rect(output).top());
    window.resize(390, 390);
    auto *list = find("costTurns");
    QVERIFY(list);
    QTRY_VERIFY(rect(output).top() > rect(hit).bottom());
    QTRY_VERIFY(qAbs(hit->width() - output->width()) <= 1);
    alarm->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(rect(list).contains(rect(alarm)));
    QVERIFY(rect(copy).top() >= rect(list).bottom());
    QVERIFY(!rect(copy).intersects(rect(refresh)));
    QTRY_COMPARE(rect(copy).top(), rect(refresh).top());
    refresh->forceActiveFocus(Qt::TabFocusReason);
    const auto top = list->property("contentY").toReal();
    QTest::keyClick(&window, Qt::Key_PageDown);
    QTRY_VERIFY(list->property("contentY").toReal() > top);
    QVERIFY(refresh->hasActiveFocus());
    QTest::keyClick(&window, Qt::Key_Home);
    QTRY_VERIFY(list->property("atYBeginning").toBool());
    QTest::keyClick(&window, Qt::Key_End);
    QTRY_VERIFY(list->property("atYEnd").toBool());
    QTRY_VERIFY(find("costTurn24"));
    // End must reach the bottom even when the last, previously
    // unmeasured receipt needs another line in a narrow viewport.
    QTRY_VERIFY(rect(list).contains(rect(find("costTurn24"))));
    QTest::keyClick(&window, Qt::Key_Home);
    QTRY_VERIFY(rect(list).contains(rect(label)));
    QVERIFY(refresh->hasActiveFocus());
    if (hasIsolatedClipboard()) {
      const auto before = rect(copy);
      QVERIFY(QMetaObject::invokeMethod(copy, "click"));
      QCOMPARE(copy->property("glyph").toString(), "check");
      QCOMPARE(rect(copy), before);
      QVERIFY(
          QGuiApplication::clipboard()->text().contains("2026-12-24T08:23:16"));
    }
    QCOMPARE(root->property("calls").toInt(), 3);
    hit->forceActiveFocus(Qt::BacktabFocusReason);
    QTRY_VERIFY(rect(list).contains(rect(hit)));
    QTRY_VERIFY(rect(list).contains(rect(label)));
    QVERIFY(QMetaObject::invokeMethod(sheet, "close"));
    QTRY_VERIFY(!sheet->property("visible").toBool());
    root->setProperty("unavailable", true);
    QVERIFY(QMetaObject::invokeMethod(sheet, "inspect"));
    QTRY_VERIFY(find("closeCostReport"));
    QVERIFY(!find("priceReceipts") && !find("copyUsageReport") &&
            !find("costError"));
    QVERIFY(QMetaObject::invokeMethod(find("closeCostReport"), "click"));
    QTRY_VERIFY(!sheet->property("visible").toBool());
  }

  void usageCardStaysBesideTheMeter() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
ContextMeter {
    sessionBackend: QtObject {
        readonly property bool running: false
        function previewNextContext(side) { return {} }
        function usageReport(side, options) { return {} }
    }
    usage: ({tokens: 2187, trigger: 8192})
}
)",
        QUrl::fromLocalFile(QFINDTESTDATA("../ui/ContextMeter.qml"))
            .resolved(QUrl("UsageCard.qml")));
    QQuickWindow window;
    window.resize(560, 460);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *meter = qobject_cast<QQuickItem *>(root.get());
    meter->setParentItem(window.contentItem());
    meter->setPosition({490, 388});
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const auto click = [&] {
      QTest::mouseClick(
          &window, Qt::LeftButton, {},
          meter->mapToScene(meter->boundingRect().center()).toPoint());
    };
    const auto button = [&] {
      return visibleItem(window.contentItem(), "reviewCosts");
    };
    click();
    QTRY_VERIFY(button());
    QVariantMap totals{{"input", 6512},
                       {"output", 718},
                       {"requests", 12},
                       {"titles", 1},
                       {"unknown", 2}};
    meter->setProperty(
        "usage",
        QVariantMap{
            {"tokens", 4173},
            {"trigger", 8192},
            {"sessionTotals", totals},
            {"run", QVariantMap{{"tokens", 7931}, {"limit", 18000}}},
            {"compactions", 3},
            {"before", 8574},
            {"after", 1412},
            {"previewTotals", QVariantMap{{"used", 3},
                                          {"unused", 1},
                                          {"pending", 1},
                                          {"failed", 0},
                                          {"cancelled", 0}}},
            {"checkpointPreview",
             QStringLiteral("Notes from a long session. ").repeated(10)}});
    QVERIFY(waitForFrame(window));
    auto *totalsLabel = visibleItem(window.contentItem(), "sessionTotals");
    QVERIFY(totalsLabel);
    auto *scroll = visibleItem(window.contentItem(), "usageDetailsScroll");
    QVERIFY(scroll);
    const auto fits = [&] {
      if (!button())
        return false;
      const QRectF area(0, 0, window.width(), meter->y());
      return (!scroll->isVisible() ||
              area.contains(scroll->mapRectToScene(scroll->boundingRect()))) &&
             area.contains(button()->mapRectToScene(button()->boundingRect()));
    };
    QTRY_VERIFY(fits());
    QTRY_VERIFY(scroll->property("contentHeight").toReal() > scroll->height());
    // A resize can also move a pinned side chat to the other edge.
    window.resize(480, 400);
    meter->setPosition({28, 340});
    QTRY_VERIFY(fits());
    QTRY_VERIFY(button()->mapToScene({0, 0}).x() < meter->x() + meter->width());
    click();
    QTRY_VERIFY(!button());
    QVERIFY(!meter->property("pinned").toBool());
    click();
    QTRY_VERIFY(button());
    meter->setProperty("usage", QVariantMap{{"tokens", 10}, {"trigger", 500}});
    QTRY_VERIFY(!scroll->isVisible());
    QTRY_VERIFY(fits());
    QTest::keyClick(&window, Qt::Key_Escape);
    QTRY_VERIFY(!button());
    click();
    QTRY_VERIFY(button());
    QTest::mouseClick(&window, Qt::LeftButton, {}, QPoint(440, 375));
    QTRY_VERIFY(!button());
  }

  void sessionTotalsDoNotInventUsage() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(
        &engine, QUrl::fromLocalFile(QFINDTESTDATA("../ui/ContextMeter.qml")));
    std::unique_ptr<QObject> meter(component.create());
    QVERIFY2(meter, qPrintable(component.errorString()));
    auto *label = meter->findChild<QObject *>("sessionTotals");
    QVERIFY(label);
    auto text = [&] { return label->property("text").toString(); };
    QCOMPARE(text(), QString{});
    QVariantMap totals{{"requests", 2}, {"titles", 1}, {"unknown", 2}};
    meter->setProperty("usage", QVariantMap{{"sessionTotals", totals}});
    QCOMPARE(text(), "Session requests: 2 · For titles: 1\nUnknown usage: 2");
    totals["input"] = 224;
    totals["output"] = 60;
    totals["unknown"] = 0;
    meter->setProperty("usage",
                       QVariantMap{{"sessionTotals", totals}, {"output", 30}});
    QCOMPARE(text(),
             "Session requests: 2 · For titles: 1\nReported: 224 in / 60 out");
    meter->setProperty(
        "usage",
        QVariantMap{{"sessionTotals", QVariantMap{{"unavailable", true}}}});
    QCOMPARE(text(), "Session usage unavailable");
  }

  void turnUsageDistinguishesEstimatesAndUnreportedCalls() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/TurnUsageLabel.qml");
    QQmlComponent component(&engine, QUrl::fromLocalFile(path));
    std::unique_ptr<QObject> label(component.create());
    QVERIFY2(label, qPrintable(component.errorString()));
    const auto text = [&] { return label->property("text").toString(); };
    QVERIFY(text().isEmpty());
    label->setProperty("lineWidth", 1200);
    QVariantMap usage{{"input", 123}, {"output", 14}, {"elapsedMs", 5030}};
    label->setProperty("usage", usage);
    QCOMPARE(text(), "123 in / 14 out · 5s elapsed");
    usage["elapsedMs"] = 3661000;
    usage["estimated"] = true;
    label->setProperty("usage", usage);
    QCOMPARE(text(), "≈123 in / ≈14 out · 1h 1m 1s elapsed");
    usage = {
        {"input", 0}, {"output", 0}, {"elapsedMs", 75}, {"incomplete", true}};
    label->setProperty("usage", usage);
    QCOMPARE(text(), "— in / — out · <1s elapsed");
    usage = {{"input", 200},
             {"output", 14},
             {"elapsedMs", 5030},
             {"cacheIncomplete", true}};
    label->setProperty("usage", usage);
    QCOMPARE(text(), "200 in / 14 out · 5s elapsed · Cache unavailable");
    usage["cached"] = 125;
    label->setProperty("usage", usage);
    QCOMPARE(text(), "200 in / 14 out · 5s elapsed · Cache hits 125 (partial)");
    usage["cacheIncomplete"] = false;
    label->setProperty("usage", usage);
    QCOMPARE(text(),
             QString("200 in / 14 out · 5s elapsed · Cache hits 125 (%1%)")
                 .arg(QLocale().toString(62.5, 'f', 1)));
    label->setProperty("compact", true);
    usage["cached"] = 0;
    label->setProperty("usage", usage);
    QCOMPARE(text(), "200 in / 14 out · 5s elapsed\nCache hits 0 (0%)");
    label->setProperty("compact", false);
    QCOMPARE(text(), "200 in / 14 out · 5s elapsed · Cache hits 0 (0%)");
    label->setProperty("lineWidth", 120);
    QCOMPARE(text(), "200 in / 14 out · 5s elapsed\nCache hits 0 (0%)");
    const QVariantMap answer{{"requests", 1}, {"queueMs", 120}, {"ms", 400},
                             {"bodyMs", 180}, {"input", 200},   {"output", 14}};
    const QVariantMap retry{
        {"requests", 1}, {"queueMs", 10}, {"ms", 10}, {"incomplete", true}};
    usage["phases"] = QVariantMap{{"answer", answer},
                                  {"retry", retry},
                                  {"firstTextMs", 220},
                                  {"retryWaitMs", 2000}};
    label->setProperty("usage", usage);
    QVERIFY(text().contains("Timing and usage"));
    QVERIFY(!text().contains("First text"));
    label->setProperty("expanded", true);
    QVERIFY(text().contains("Queue 130 ms"));
    QVERIFY(text().contains("First text 220 ms"));
    QVERIFY(text().contains("Body 180 ms"));
    QVERIFY(text().contains("Retry wait 2s"));
    QVERIFY(text().contains("Retry ×1 · — in / — out"));
    auto phases = usage["phases"].toMap();
    phases["judge"] = QVariantMap{{"requests", 1},
                                  {"queueMs", 30},
                                  {"input", 90},
                                  {"output", 1},
                                  {"ms", 48}};
    usage["phases"] = phases;
    label->setProperty("usage", usage);
    label->setProperty("expanded", true);
    QVERIFY(text().contains("Queue 160 ms"));
    QVERIFY(text().contains("Effort check ×1 · 90 in / 1 out · 48 ms elapsed"));
    label->setProperty("usage", QVariantMap{});
    QVERIFY(text().isEmpty());
  }

  void composerSpeedTracksTheCurrentConversation() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/OutputRateLabel.qml");
    QQmlComponent component(&engine, QUrl::fromLocalFile(path));
    std::unique_ptr<QObject> label(component.create());
    QVERIFY2(label, qPrintable(component.errorString()));
    const auto text = [&] { return label->property("text").toString(); };
    QVERIFY(text().isEmpty());
    QVariantMap usage{{"output", 125}, {"modelMs", 2000}, {"elapsedMs", 15000}};
    QVariantMap answer{
        {"role", "assistant"}, {"status", "succeeded"}, {"turnUsage", usage}};
    QVariantMap session{{"running", false},
                        {"messages", QVariantList{answer}},
                        {"activeId", "project"},
                        {"activeProject", QVariantMap{{"sessionId", "one"}}}};
    label->setProperty("session", session);
    QCOMPARE(text(), QLocale().toString(62.5, 'f', 1) + " TPS");
    const auto hint = [&] { return label->property("hint").toString(); };
    QVERIFY(hint().startsWith("Average output"));
    session["running"] = true;
    session["contextUsage"] = QVariantMap{};
    label->setProperty("session", session);
    QCOMPARE(text(), QLocale().toString(62.5, 'f', 1) + " TPS");
    session["contextUsage"] =
        QVariantMap{{"run", QVariantMap{{"liveTps", 28.7}}}};
    label->setProperty("session", session);
    QCOMPARE(text(), "≈" + QLocale().toString(28.7, 'f', 1) + " TPS");
    const auto live = text();
    QVERIFY(hint().startsWith("Estimated output"));
    session["contextUsage"] = QVariantMap{{"run", QVariantMap{{"liveTps", 0}}}};
    label->setProperty("session", session);
    QCOMPARE(text(), live);
    session["contextUsage"] = QVariantMap{};
    label->setProperty("session", session);
    QCOMPARE(text(), live);
    session["running"] = false;
    const auto earlier = answer;
    answer["status"] = "cancelled";
    session["messages"] = QVariantList{earlier, answer};
    label->setProperty("session", session);
    QCOMPARE(text(), live);
    answer["status"] = "succeeded";
    answer["turnUsage"] = QVariantMap{{"elapsedMs", 2000}, {"output", 123}};
    session["messages"] = QVariantList{answer};
    label->setProperty("session", session);
    QCOMPARE(text(), live);
    session["activeProject"] = QVariantMap{{"sessionId", "two"}};
    label->setProperty("session", session);
    QVERIFY(text().isEmpty());
    answer["turnUsage"] = usage;
    session["messages"] = QVariantList{answer};
    label->setProperty("session", session);
    QCOMPARE(text(), QLocale().toString(62.5, 'f', 1) + " TPS");
    label->setProperty("session", QVariantMap{{"id", "side"},
                                              {"running", false},
                                              {"messages", QVariantList{}}});
    QVERIFY(text().isEmpty());
    QVariantMap side{
        {"id", "side"},
        {"running", true},
        {"contextUsage", QVariantMap{{"run", QVariantMap{{"liveTps", 28.7}}}}}};
    label->setProperty("session", side);
    QCOMPARE(text(), live);
    side["contextUsage"] = QVariantMap{};
    label->setProperty("session", side);
    QCOMPARE(text(), live);
    side["id"] = "other";
    label->setProperty("session", side);
    QVERIFY(text().isEmpty());

    // Reopening a conversation loses the in-memory sample. Its most recent
    // recorded rate still counts if a later reply has no usable timing.
    QVariantMap cancelled = answer;
    cancelled["status"] = "cancelled";
    QVariantMap incomplete = answer;
    incomplete["turnUsage"] =
        QVariantMap{{"output", 42}, {"modelMs", 500}, {"incomplete", true}};
    QVariantMap inherited = answer;
    inherited["inherited"] = true;
    inherited["turnUsage"] = QVariantMap{{"output", 64}, {"modelMs", 500}};
    session["messages"] =
        QVariantList{answer, cancelled, incomplete, inherited};
    label->setProperty("session", session);
    QCOMPARE(text(), QLocale().toString(62.5, 'f', 1) + " TPS");
    QCOMPARE(hint(), "Last available output rate for this conversation.");
    side["messages"] = session["messages"];
    label->setProperty("session", side);
    QCOMPARE(text(), QLocale().toString(62.5, 'f', 1) + " TPS");
    QCOMPARE(hint(), "Last available output rate for this conversation.");
  }

  void contextPresetsKeepExactCustomLimits() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    const auto path = QFINDTESTDATA("../ui/ContextWindowField.qml");
    QVERIFY(!path.isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine, QUrl::fromLocalFile(path));
    std::unique_ptr<QObject> field(component.createWithInitialProperties(
        {{"label", "Context window"}, {"text", "128000"}}));
    QVERIFY2(field, qPrintable(component.errorString()));
    QCOMPARE(field->property("text").toString(), "128000");
    const auto children = qobject_cast<QQuickItem *>(field.get())->childItems();
    QMap<int, QQuickItem *> presets;
    for (auto *row : children)
      for (auto *button : row->childItems())
        if (button->objectName().startsWith("contextPreset"))
          presets.insert(button->property("tokens").toInt(), button);
    QCOMPARE(presets.keys(),
             QList<int>({65536, 131072, 262144, 524288, 1048576}));
    for (auto *button : presets) {
      QVERIFY(QMetaObject::invokeMethod(button, "click"));
      QCOMPARE(field->property("text").toString(),
               button->property("tokens").toString());
      QVERIFY(button->property("checked").toBool());
    }
    QCOMPARE(presets[1048576]->property("text").toString(), "1M");
    field->setProperty("text", "1000000");
    QCOMPARE(field->property("text").toString(), "1000000");
    for (auto *button : presets)
      QVERIFY(!button->property("checked").toBool());

    field->setProperty("text", "32000");
    field->setProperty("contextTokens", 65536);
    field->setProperty("output", true);
    presets.clear();
    for (auto *row : children)
      for (auto *button : row->childItems())
        if (button->objectName().startsWith("outputPreset"))
          presets.insert(button->property("tokens").toInt(), button);
    QCOMPARE(presets.keys(), QList<int>({4096, 8192, 16384, 32768, 65536}));
    QVERIFY(!presets[65536]->isEnabled());
    QVERIFY(!presets[32768]->property("checked").toBool());
    QCOMPARE(field->property("text").toString(), "32000");
    QVERIFY(QMetaObject::invokeMethod(presets[32768], "click"));
    QCOMPARE(field->property("text").toString(), "32768");
  }

  void commandTrigger_data() {
    QTest::addColumn<QString>("draft");
    QTest::addColumn<QString>("commit");
    QTest::addColumn<bool>("select");
    QTest::newRow("blank lines") << QString(" \n\t") << QString("/") << false;
    QTest::newRow("wide punctuation") << QString() << QString("／") << false;
    QTest::newRow("retry") << QString("/") << QString("/") << false;
    QTest::newRow("replace") << QString("/") << QString("/") << true;
    QTest::newRow("retry wide") << QString("/") << QString("／") << false;
  }

  void commandTrigger() {
    QFETCH(QString, draft);
    QFETCH(QString, commit);
    QFETCH(bool, select);
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine);
    const auto path = QFINDTESTDATA("../ui/ChatComposer.qml");
    component.setData(
        R"(
import QtQuick
ChatComposer {
    width: 340; height: 80; y: 340
    commands: [renameCommand, copyCommand]
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("CommandTrigger.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *editor = qobject_cast<QQuickItem *>(root.get());
    QQuickWindow window;
    window.resize(340, 440);
    editor->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    editor->forceActiveFocus();
    QTRY_VERIFY(editor->hasActiveFocus());
    QSignalSpy sends(editor, SIGNAL(submitRequested()));
    auto *menu = editor->findChild<QObject *>("commandMenu");
    QVERIFY(menu);
    editor->setProperty("text", draft);
    editor->setProperty("cursorPosition", draft.size());
    if (draft == "/") {
      QTRY_VERIFY(menu->property("opened").toBool());
      QTest::keyClick(&window, Qt::Key_Down);
      QTest::keyClick(&window, Qt::Key_Escape);
      if (select)
        QTest::keyClick(&window, Qt::Key_A, Qt::ControlModifier);
    }
    // An input method can commit punctuation without a slash key press.
    QInputMethodEvent input;
    input.setCommitString(commit);
    QCoreApplication::sendEvent(editor, &input);
    QVERIFY2(menu->property("visible").toBool(),
             qPrintable(editor->property("text").toString()));
    QVERIFY(!editor->property("canSubmit").toBool());
    QTest::keyClick(&window, Qt::Key_Tab);
    QCOMPARE(editor->property("text").toString(), "/rename ");
    QCOMPARE(sends.count(), 0);
  }

  void slashCommandsKeepFocusAndStayOutOfTheSendQueue() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    auto prefs = appearance.preferences();
    prefs["interfacePx"] = 14;
    QCOMPARE(appearance.save(prefs), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    const auto path = QFINDTESTDATA("../ui/ChatComposer.qml");
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness
ChatComposer {
    readonly property color currentFill: Theme.pickerRow
    readonly property color listFill: Theme.pickerPaper
    readonly property color matchInk: Theme.filterMatch
    width: 340; height: 80; y: 340
    property string action: ""
    commands: [
        {key: "model", label: "Configure model", icon: "options", run: () => action = "model"},
        {key: "memory", label: "Review the current project · Notes and decisions from earlier conversations",
         icon: "file", run: () => action = "memory"},
        {key: "goal", label: "Objective", icon: "bookmark", acceptsText: true,
         run: value => action = "goal:" + value}
    ].concat(chatRunning ? [{key:"stop", label:"Stop", icon:"stop",
                             run: () => action = "stop"}] : [])
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("CommandsTest.qml")));
    QQuickWindow window;
    window.resize(340, 440);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *editor = qobject_cast<QQuickItem *>(root.get());
    QVERIFY(editor);
    editor->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    editor->forceActiveFocus();
    QTRY_VERIFY(editor->hasActiveFocus());
    QSignalSpy sends(editor, SIGNAL(submitRequested()));
    const auto key = [&](Qt::Key k) { QTest::keyClick(&window, k); };
    const auto text = [&] { return editor->property("text").toString(); };
    const auto set = [&](const char *value) {
      editor->setProperty("text", QString::fromLatin1(value));
      editor->setProperty("cursorPosition", text().size());
    };
    key(Qt::Key_Slash);
    auto *menu = editor->findChild<QObject *>("commandMenu");
    QVERIFY(menu);
    QTRY_VERIFY(menu->property("visible").toBool());
    QVERIFY(editor->hasActiveFocus());
    QVERIFY(!editor->property("canSubmit").toBool());
    key(Qt::Key_M);
    key(Qt::Key_Down);
    key(Qt::Key_Tab);
    QCOMPARE(text(), "/memory");
    key(Qt::Key_Return);
    QCOMPARE(editor->property("action").toString(), "memory");
    QVERIFY(text().isEmpty());
    // Adding Stop must not steal the selection. Removing it must not arm
    // another command for Enter or Tab.
    set("/");
    key(Qt::Key_Down);
    editor->setProperty("chatRunning", true);
    key(Qt::Key_Tab);
    QCOMPARE(text(), "/memory");
    set("/");
    key(Qt::Key_Up);
    editor->setProperty("chatRunning", false);
    key(Qt::Key_Return);
    key(Qt::Key_Tab);
    QCOMPARE(text(), "/");
    QCOMPARE(editor->property("action").toString(), "memory");
    QVERIFY(editor->hasActiveFocus());
    key(Qt::Key_Down);
    key(Qt::Key_Tab);
    QCOMPARE(text(), "/model");
    // Moving the composer up leaves room for fewer rows. Keep the last
    // command visible, and keep the menu above the input.
    set("/");
    key(Qt::Key_Up);
    auto *list = menu->property("contentItem").value<QQuickItem *>();
    QVERIFY(list);
    // Replacing the input can rebuild the delegates at the next polish.
    // Measure a laid-out row, and never hold one through a model change.
    QVERIFY(waitForFrame(window));
    const auto current = [&] {
      return list->property("currentItem").value<QQuickItem *>();
    };
    const auto selection = [&] {
      return list->property("highlightItem").value<QQuickItem *>();
    };
    QVERIFY(current() && selection());
    auto *face = current()->property("background").value<QQuickItem *>();
    QVERIFY(face);
    // Move only the selection paper. The new command is active even
    // while the highlight is catching up, with no second fill over it.
    auto *paper = menu->property("background").value<QQuickItem *>();
    QVERIFY(paper);
    QCOMPARE(paper->property("color").value<QColor>(),
             editor->property("listFill").value<QColor>());
    QCOMPARE(selection()->property("color").value<QColor>(),
             editor->property("currentFill").value<QColor>());
    QVERIFY(paper->property("color") != selection()->property("color"));
    QCOMPARE(face->property("color").value<QColor>().alpha(), 0);
    QVERIFY(!list->property("singleStep").toBool()); // Wrapped to the end.
    auto *column = visibleItem(current(), "pickerDetail");
    QVERIFY(column);
    QVERIFY(column->width() > 0);
    const auto columnWidth = column->width();
    key(Qt::Key_Up);
    QCOMPARE(list->property("currentIndex").toInt(), 1);
    QVERIFY(list->property("singleStep").toBool());
    key(Qt::Key_Down);
    QCOMPARE(list->property("currentIndex").toInt(), 2);
    QTRY_VERIFY(current() && selection() && selection()->y() == current()->y());
    const auto tall = list->height();
    editor->setY(130);
    QTRY_VERIFY(list->height() < tall);
    QTRY_VERIFY(menu->property("height").toReal() <= editor->y());
    QCOMPARE(list->property("currentIndex").toInt(), 2);
    QTRY_VERIFY(list->property("atYEnd").toBool());
    editor->setY(340);
    set("/NOTES");
    // A narrow popup must say why this command matched a label. Neither
    // the accessible command nor Tab should use the shortened spelling.
    QVERIFY(waitForFrame(window));
    QCOMPARE(list->property("count").toInt(), 1);
    QVERIFY(current());
    auto *detail = visibleItem(current(), "pickerDetail");
    QVERIFY(detail);
    QVERIFY(!list->property("singleStep").toBool());
    QVERIFY(detail->property("text").toString().contains("Notes"));
    // A single result gives the spare token width to the description.
    QVERIFY(detail->width() > columnWidth);
    QVERIFY(detail->property("text").toString().contains(QChar(0x2026)));
    QCOMPARE(detail->property("color"), editor->property("matchInk"));
    QVERIFY(current()->property("text").toString().endsWith(
        "earlier conversations"));
    key(Qt::Key_Tab);
    QCOMPARE(text(), "/memory");
    key(Qt::Key_Escape);
    QVERIFY(!menu->property("visible").toBool());
    QCOMPARE(text(), "/memory");
    key(Qt::Key_Return);
    QCOMPARE(text(), "/memory");
    set("/unknown");
    key(Qt::Key_Return);
    QCOMPARE(text(), "/unknown");
    set("/goal Read the notes");
    key(Qt::Key_Return);
    QCOMPARE(editor->property("action").toString(), "goal:Read the notes");
    // Preedit belongs to the input method; it cannot choose an action.
    set("/m");
    QInputMethodEvent preedit("mo", {});
    QCoreApplication::sendEvent(editor, &preedit);
    QVERIFY(editor->property("inputMethodComposing").toBool());
    QVERIFY(!menu->property("visible").toBool());
    QVERIFY(!editor->property("canSubmit").toBool());
    QInputMethodEvent finished;
    QCoreApplication::sendEvent(editor, &finished);
    set("/mo");
    QTRY_VERIFY(menu->property("visible").toBool());
    QTRY_VERIFY(list->property("currentItem").value<QQuickItem *>());
    auto *item = list->property("currentItem").value<QQuickItem *>();
    QTest::mouseClick(
        &window, Qt::LeftButton, {},
        item->mapToScene(item->boundingRect().center()).toPoint());
    QCOMPARE(editor->property("action").toString(), "model");
    QVERIFY(text().isEmpty());
    QCOMPARE(sends.count(), 0);
    for (auto literal : {"/tmp/file", "//server", "Ask /model", "a\n/goal"}) {
      set(literal);
      QVERIFY(!menu->property("visible").toBool());
      key(Qt::Key_Return);
    }
    QCOMPARE(sends.count(), 4);

    // The command search is independent of the draft, even for arguments.
    set("Keep this draft");
    QVERIFY(QMetaObject::invokeMethod(editor, "select", Q_ARG(int, 5),
                                      Q_ARG(int, 9)));
    const auto palette = [&] {
      QTest::keyClick(&window, Qt::Key_P,
                      Qt::ControlModifier | Qt::ShiftModifier);
      return visibleItem(window.contentItem(), "commandQuery");
    };
    auto *query = palette();
    QVERIFY(query);
    QTRY_VERIFY(query->hasActiveFocus());
    query->setProperty("text", "unmatched");
    key(Qt::Key_Return);
    QVERIFY(query->hasActiveFocus());
    query->setProperty("text", "configure mo");
    key(Qt::Key_Tab);
    QCOMPARE(query->property("text").toString(), "/model");
    key(Qt::Key_Escape);
    QTRY_VERIFY(editor->hasActiveFocus());
    QCOMPARE(editor->property("selectedText").toString(), "this");
    query = palette();
    QVERIFY(query);
    QVERIFY(query->property("text").toString().isEmpty());
    query->setProperty("text", "goal Read the notes");
    key(Qt::Key_Return);
    QCOMPARE(editor->property("action").toString(), "goal:Read the notes");
    QVERIFY(!menu->property("visible").toBool());
    QCOMPARE(text(), "Keep this draft");
    auto *edit = QQmlExpression(qmlContext(editor), editor, "ContextMenu.menu")
                     .evaluate()
                     .value<QObject *>();
    QVERIFY(edit);
    QVERIFY(QMetaObject::invokeMethod(edit, "open"));
    auto *searchAction = visibleItem(window.contentItem(), "searchCommands");
    QVERIFY(searchAction);
    // The view positions its delegates on polish, not when open() returns.
    QTRY_VERIFY(searchAction->y() > 0 && searchAction->height() > 0 &&
                edit->property("height").toReal() >=
                    searchAction->y() + searchAction->height());
    QTest::mouseClick(
        &window, Qt::LeftButton, {},
        searchAction->mapToScene(searchAction->boundingRect().center())
            .toPoint());
    QTRY_VERIFY(query->hasActiveFocus());
    key(Qt::Key_Escape);
    QCOMPARE(text(), "Keep this draft");
    QCOMPARE(sends.count(), 4);

    auto *dialog = editor->findChild<QObject *>("compactConversationDialog");
    QVERIFY(dialog);
    auto *heading = dialog->property("moveHandle").value<QQuickItem *>();
    QVERIFY(heading);
    QCOMPARE(heading->property("glyph").toString(), "archive");
    QVERIFY(!heading->property("text").toString().isEmpty());
    QSignalSpy actions(editor, SIGNAL(compactionAction(QString, QString)));
    QVariantMap context{{"run", QVariantMap{{"id", "first"}}}};
    editor->setProperty("chatRunning", true);
    editor->setProperty("contextUsage", context);
    QQmlExpression(qmlContext(editor), editor, "compactCommand.run()")
        .evaluate();
    QCOMPARE(actions.count(), 1);
    QCOMPARE(actions.takeFirst(), QVariantList({"first", "defer"}));
    context["compactionIntent"] = "waiting";
    editor->setProperty("contextUsage", context);
    QVERIFY(!dialog->property("visible").toBool());
    editor->setProperty("chatRunning", false);
    context["compactionIntent"] = "confirm";
    editor->setProperty("contextUsage", context);
    QTRY_VERIFY(dialog->property("opened").toBool());
    QVERIFY(actions.isEmpty());
    key(Qt::Key_Escape);
    QTRY_COMPARE(actions.size(), 1);
    QCOMPARE(actions.first(), QVariantList({"first", "cancel"}));
    context.remove("compactionIntent");
    editor->setProperty("contextUsage", context);
    context["run"] = QVariantMap{{"id", "second"}};
    context["compactionIntent"] = "confirm";
    editor->setProperty("contextUsage", context);
    QTRY_VERIFY(dialog->property("opened").toBool());
    QVERIFY(QMetaObject::invokeMethod(dialog, "accept"));
    QTRY_COMPARE(actions.size(), 2);
    QCOMPARE(actions.last(), QVariantList({"second", "confirm"}));
    QSignalSpy branches(editor, SIGNAL(branchBeforeRequested()));
    context.remove("compactionIntent");
    context["beforeTurnId"] = "previous";
    editor->setProperty("contextUsage", context);
    QQmlExpression(qmlContext(editor), editor, "compactCommand.run()")
        .evaluate();
    QTRY_VERIFY(dialog->property("opened").toBool());
    auto *before = visibleItem(window.contentItem(), "branchBeforeCompaction");
    QVERIFY(before);
    QVERIFY(QMetaObject::invokeMethod(before, "click"));
    QTRY_COMPARE(branches.size(), 1);
    QCOMPARE(actions.size(), 2);
    QCOMPARE(sends.count(), 4);
  }

  void modelFormKeepsToolsVisible() { checkMainWindow(WindowCheck::ModelForm); }
  void settingsIconsFollowTheTheme() {
    checkMainWindow(WindowCheck::SettingsIcons);
  }
  void updateSheetFollowsTheTransferAndKeepsItsActionsInside() {
    checkMainWindow(WindowCheck::Updates);
  }
  void emptyWorkspaceHasOneWayToStart() {
    checkMainWindow(WindowCheck::Welcome);
  }
  void unavailableProjectsStayReachableOnStartup() {
    checkMainWindow(WindowCheck::Unavailable);
  }
  void projectSidebarCanBeResized() { checkMainWindow(WindowCheck::Resize); }
  void compactCaptionAndProjectToggle() {
    checkMainWindow(WindowCheck::Caption);
  }
  void cycleProjectChatsWithTheSidebarHidden() {
    checkMainWindow(WindowCheck::CycleChats);
  }
  void advisorAndRewindStayLocalUntilConfirmed() {
    checkMainWindow(WindowCheck::AdvisorAndRewind);
  }
  void nameChatsAndResumeByTitle() { checkMainWindow(WindowCheck::Names); }
  void editPromptsWithoutSwitchingChats() {
    checkMainWindow(WindowCheck::PromptTargets);
  }
  void coordinationStaysWithTheParticipatingMainChats() {
    checkMainWindow(WindowCheck::Coordination);
  }
  void switchChatsAcrossProjects() {
    checkMainWindow(WindowCheck::SwitchChats);
  }
  void commandSelectionSurvivesProgress_data() {
    QTest::addColumn<QString>("language");
    QTest::addColumn<QString>("theme");
    for (const auto *name : {"dark", "light", "hc-dark", "hc-light"})
      QTest::newRow(name) << QString("zh-CN") << QString(name);
    QTest::newRow("system") << QString("en") << QString("system");
  }
  void commandSelectionSurvivesProgress() {
    checkMainWindow(WindowCheck::Commands);
  }
  void shortcutGuidePreservesTheFocusedDraft() {
    checkMainWindow(WindowCheck::Shortcuts);
  }
  void projectGitHunks() {
    if (QStandardPaths::findExecutable("git").isEmpty())
      QSKIP("Git not installed");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QDir root(directory.path());
    const GitFixture git{root};
    git.init();
    QVERIFY(!QTest::currentTestFailed());
    const QString name = "-notes [1] #一.txt";
    const auto write = [&](const QByteArray &bytes) {
      QFile file(root.filePath(name));
      return file.open(QIODevice::WriteOnly) &&
             file.write(bytes) == bytes.size();
    };
    const auto disk = [&] {
      QFile file(root.filePath(name));
      return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
    };
    QByteArray original;
    for (int n = 1; n <= 52; ++n)
      original += "line " + QByteArray::number(n) + "\n";
    QVERIFY(write(original));
    QCOMPARE(git({"add", "--", name}), "");
    QCOMPARE(git({"commit", "-qm", "Baseline"}), "");
    // Applying the middle block must not include the insertion before
    // it or the deleted final newline after it.
    auto middle = original;
    middle.replace("line 25\n", "small change\n");
    auto work = middle;
    work.replace("line 2\n", "line 2\nextra\n");
    work.chop(1);
    QVERIFY(write(work));
    ProjectGit scm;
    const auto ready = [&] {
      QTRY_VERIFY_WITH_TIMEOUT(!scm.busy(), 15000);
      QVERIFY2(scm.problem().isEmpty(), qPrintable(scm.problem()));
    };
    scm.trust(root.path());
    ready();
    scm.showDiff(name, false);
    ready();
    QVERIFY(scm.canStageHunk());
    QCOMPARE(scm.hunkCount(), 3);
    const auto second = scm.nextHunk(scm.nextHunk(1, false), false);
    QCOMPARE(scm.hunkAt(1), 0);
    QCOMPARE(scm.hunkAt(second + 3), 2);
    const auto outline = scm.changeOutline({});
    QCOMPARE(outline.size(), 3);
    QCOMPARE(outline[0].toMap()["title"].toString(), "extra");
    QCOMPARE(outline[1].toMap()["title"].toString(), "small change");
    QCOMPARE(outline[1].toMap()["line"].toInt(), 26);
    QCOMPARE(outline[1].toMap()["added"].toInt(), 1);
    QCOMPARE(outline[1].toMap()["removed"].toInt(), 1);
    const auto previous = scm.changeOutline("LINE 25");
    QCOMPARE(previous.size(), 1);
    QCOMPARE(previous.first().toMap()["title"].toString(), "line 25");
    const auto hit = previous.first().toMap()["row"].toInt();
    QCOMPARE(scm.lineNumbers(hit), QPoint(25, 0));
    QCOMPARE(previous.first().toMap()["line"].toInt(), 25);
    QCOMPARE(scm.workingLine(hit), 26);
    QCOMPARE(outline[1].toMap()["row"].toInt(), second);
    QCOMPARE(previous.first().toMap()["block"].toInt(), 2);
    QVERIFY(scm.changeOutline("line 24").isEmpty()); // context
    QVERIFY(scm.changeOutline("No newline").isEmpty());
    QCOMPARE(scm.changeAt(3).y(), 1);
    QCOMPARE(scm.changeAt(26).y(), 0);
    QVERIFY(scm.changeAt(26).x() > second);
    QCOMPARE(scm.changeAt(12), QPoint());
    const QString raw = scm.diff();
    const int first = scm.nextHunk(0, false);
    const int third = scm.nextHunk(second, false);
    QCOMPARE(scm.workingHunk(1, true), third);
    QCOMPARE(scm.workingHunk(12, true), first);
    QCOMPARE(scm.workingHunk(12, false), second);
    QCOMPARE(scm.workingHunk(26, false), second);
    QCOMPARE(scm.workingHunk(26, true), second);
    QCOMPARE(scm.workingHunk(54, false), first);
    QVERIFY(scm.hunkText(0).isEmpty());
    QVERIFY(scm.hunkText(4).isEmpty());
    QVERIFY(scm.hunkText(2).startsWith("@@ "));
    QVERIFY(scm.hunkText(2).contains("-line 25\n+small change\n"));
    QCOMPARE(scm.hunkText(1) + scm.hunkText(2) + scm.hunkText(3),
             raw.sliced(raw.indexOf("@@ ")));
    const auto columns = scm.splitText();
    QCOMPARE(columns.size(), 2);
    const auto oldLines = columns.first().split('\n');
    const auto newLines = columns.last().split('\n');
    QCOMPARE(oldLines.size(), newLines.size());
    QVERIFY(oldLines.first().startsWith("@@ "));
    const int insertion = newLines.indexOf("extra");
    QVERIFY(insertion > 0);
    QVERIFY(oldLines[insertion].isEmpty());
    const auto right = scm.splitRows(insertion + 1);
    QCOMPARE(right, QPoint(0, scm.changeAt(3).x()));
    QCOMPARE(scm.splitLine(right.y()), insertion + 1);
    const int edited = oldLines.indexOf("line 25");
    QVERIFY(edited > insertion);
    QCOMPARE(newLines[edited], "small change");
    const auto paired = scm.splitRows(edited + 1);
    QCOMPARE(scm.lineNumbers(paired.x()), QPoint(25, 0));
    QCOMPARE(scm.lineNumbers(paired.y()), QPoint(0, 26));
    QCOMPARE(scm.splitLine(paired.x()), scm.splitLine(paired.y()));
    QCOMPARE(scm.hunkAt(paired.x()), 2);
    QCOMPARE(scm.hunkAt(paired.y()), 2);
    QCOMPARE(scm.workingLine(1), 0);
    QCOMPARE(scm.workingLine(scm.nextHunk(1, false)), 3);
    QCOMPARE(scm.workingLine(second), 26);
    QCOMPARE(scm.workingLine(paired.x()), 26);
    QCOMPARE(scm.workingLine(paired.y()), 26);
    QCOMPARE(scm.splitSpan(paired.x()), QPoint()); // Entire line changed.
    QCOMPARE(oldLines.last(), "");
    QVERIFY(newLines.last().startsWith("\\ "));
    QCOMPARE(oldLines[oldLines.size() - 2], "line 52");
    QCOMPARE(newLines[newLines.size() - 2], "line 52");
    QCOMPARE(scm.splitLine(1), 0);
    QCOMPARE(scm.splitRows(0), QPoint());
    QCOMPARE(scm.splitRows(oldLines.size() + 1), QPoint());
    QCOMPARE(scm.splitText(), columns);
    QCOMPARE(scm.diff(), raw);
    scm.stageHunk(1); // File metadata is not a change.
    QVERIFY(!scm.busy());
    scm.stageHunk(paired.y());
    ready();
    QCOMPARE(git({"show", ":" + name}), middle);
    QCOMPARE(disk(), work);
    QCOMPARE(scm.diffPath(), name);
    QCOMPARE(scm.hunkCount(), 2);
    QVERIFY(!scm.diff().contains("small change"));
    scm.stageHunk(scm.nextHunk(1, true));
    ready();
    middle.chop(1);
    QCOMPARE(git({"show", ":" + name}), middle);
    QCOMPARE(disk(), work);
    scm.showDiff(name, true);
    ready();
    QVERIFY(scm.canStageHunk());
    QCOMPARE(scm.hunkCount(), 2);
    QCOMPARE(scm.splitRows(1), QPoint()); // Projection invalidated on refresh.
    const auto stagedColumns = scm.splitText();
    QVERIFY(!stagedColumns.last().contains("extra"));
    QCOMPARE(scm.workingLine(scm.nextHunk(1, false)), 0);
    QCOMPARE(scm.changeAt(25),
             QPoint()); // Never map index rows onto a working file.
    QCOMPARE(scm.workingHunk(25, false), 0);
    scm.stageHunk(scm.nextHunk(1, false));
    ready();
    auto expected = original;
    expected.chop(1);
    QCOMPARE(git({"show", ":" + name}), expected);
    QCOMPARE(disk(), work);
    // Neither a stale working diff nor a stale staged diff may write.
    scm.showDiff(name, false);
    ready();
    QVERIFY(write(work + "\noutside\n"));
    scm.stageHunk(scm.nextHunk(1, false));
    QTRY_VERIFY_WITH_TIMEOUT(!scm.busy(), 15000);
    QVERIFY(!scm.problem().isEmpty());
    QCOMPARE(git({"show", ":" + name}), expected);
    scm.showDiff(name, true);
    ready();
    QCOMPARE(git({"add", "--", name}), "");
    scm.stageHunk(scm.nextHunk(1, false));
    QTRY_VERIFY_WITH_TIMEOUT(!scm.busy(), 15000);
    QVERIFY(!scm.problem().isEmpty());
    QCOMPARE(git({"show", ":" + name}), work + "\noutside\n");
    QVERIFY(QFile::remove(root.filePath(name)));
    scm.showDiff(name, false);
    ready();
    QVERIFY(!scm.canStageHunk());
    const auto removal = scm.changeOutline("outside");
    QCOMPARE(removal.size(), 1);
    QCOMPARE(removal.first().toMap()["title"].toString(), "outside");
    QCOMPARE(removal.first().toMap()["added"].toInt(), 0);
    const auto deleted = scm.splitText();
    QVERIFY(deleted.first().contains("outside"));
    QVERIFY(!deleted.last().contains("outside"));
    QCOMPARE(scm.splitRows(2).y(), 0);

    // Unequal runs, CRLF and a final newline marker on both sides.
    QCOMPARE(git({"reset", "-q", "HEAD", "--", name}), "");
    QVERIFY(write("one\r\ntwo\r\nthree"));
    QCOMPARE(git({"add", "--", name}), "");
    QVERIFY(write("first\r\nsecond"));
    scm.showDiff(name, false);
    ready();
    const auto edits = scm.changeOutline("second");
    QCOMPARE(edits.size(), 1);
    QCOMPARE(edits.first().toMap()["title"].toString(), "second");
    QCOMPARE(edits.first().toMap()["line"].toInt(), 2);
    QCOMPARE(scm.lineNumbers(edits.first().toMap()["row"].toInt()),
             QPoint(0, 2));
    QCOMPARE(edits.first().toMap()["added"].toInt(), 2);
    QCOMPARE(edits.first().toMap()["removed"].toInt(), 3);
    const auto unequal = scm.splitText();
    QCOMPARE(unequal.size(), 2);
    QCOMPARE(unequal[0].section('\n', 1, 3), "one\ntwo\nthree");
    QCOMPARE(unequal[1].section('\n', 1, 3), "first\nsecond\n");
    QVERIFY(unequal[0].section('\n', -1).startsWith("\\ "));
    QCOMPARE(unequal[0].section('\n', -1), unequal[1].section('\n', -1));
    QCOMPARE(scm.splitRows(4).y(), 0);
    const auto markers = scm.splitRows(5);
    QVERIFY(markers.x() && markers.y());
    QCOMPARE(scm.splitLine(markers.x()), 5);
    QCOMPARE(scm.splitLine(markers.y()), 5);
    QCOMPARE(scm.workingLine(scm.nextHunk(1, false)), 1);
    // Changes inside a combining sequence or emoji must mark the full glyph.
    QVERIFY(write("a = blue\ncaf"
                  "e\xcc\x81\n"
                  "tags: 😊 end\n"));
    QCOMPARE(git({"add", "--", name}), "");
    QVERIFY(write("a = blush\ncaf"
                  "e\xcc\x82\n"
                  "tags: 😉 end\n"));
    scm.showDiff(name, false);
    ready();
    const auto visual = scm.splitText();
    QCOMPARE(visual.size(), 2);
    QCOMPARE(scm.splitSpan(scm.splitRows(2).x()), QPoint(7, 8));
    QCOMPARE(scm.splitSpan(scm.splitRows(2).y()), QPoint(7, 9));
    QCOMPARE(scm.splitSpan(scm.splitRows(3).x()), QPoint(3, 5));
    QCOMPARE(scm.splitSpan(scm.splitRows(3).y()), QPoint(3, 5));
    QCOMPARE(scm.splitSpan(scm.splitRows(4).x()), QPoint(6, 8));
    QCOMPARE(scm.splitSpan(scm.splitRows(4).y()), QPoint(6, 8));
  }

  void projectGitSelectedLines() {
    if (QStandardPaths::findExecutable("git").isEmpty())
      QSKIP("Git not installed");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QDir root(directory.path());
    const GitFixture git{root};
    git.init();
    QVERIFY(!QTest::currentTestFailed());
    const QString name = "draft [1] #一.txt";
    const auto write = [&](const QByteArray &text) {
      QFile file(root.filePath(name));
      return file.open(QIODevice::WriteOnly) && file.write(text) == text.size();
    };
    const auto index = [&] { return git({"show", ":" + name}); };
    ProjectGit scm;
    const auto ready = [&] {
      QTRY_VERIFY_WITH_TIMEOUT(!scm.busy(), 15000);
      QVERIFY2(scm.problem().isEmpty(), qPrintable(scm.problem()));
    };
    const auto row = [&](const QString &text) {
      return int(scm.diff().split('\n').indexOf(text)) + 1;
    };
    const auto gap = QByteArray("repeated context\r\n").repeated(12);
    const QByteArray original = "head\r\nA\r\nB\r\n" + gap + "tail\r\nlast";
    const QByteArray work =
        "head\r\nalpha\r\nbeta\r\nextra\r\n" + gap + "TAIL\r\nEND";
    QVERIFY(write(original));
    QCOMPARE(git({"add", "--", name}), "");
    QCOMPARE(git({"commit", "-qm", "Baseline"}), "");
    QVERIFY(write(work));
    scm.trust(root.path());
    ready();
    scm.showDiff(name, false);
    ready();
    QCOMPARE(scm.hunkCount(), 2);
    const auto context = row(" head\r");
    QVERIFY(context > 0);
    QCOMPARE(scm.selectionCounts(context, context, false), QPoint());
    scm.stageSelection(context, context, false);
    QVERIFY(!scm.busy()); // Empty selection must not stage its block.
    QCOMPARE(index(), original);
    const int first = row("+alpha\r");
    QVERIFY(first > context);
    QCOMPARE(scm.selectionCounts(row("-A\r"), first, false), QPoint(2, 2));
    QCOMPARE(scm.selectionCounts(first, first, false), QPoint(1, 1));
    QVERIFY(scm.inSelection(row("-A\r"), first, first, false));
    QVERIFY(!scm.inSelection(row("-B\r"), first, first, false));
    scm.stageSelection(first, first, false);
    ready();
    auto edited = original;
    edited.replace("A\r\n", "alpha\r\n");
    QCOMPARE(index(), edited);

    // A cross-hunk selection starts inside the first replacement run.
    // Its insertion shifts the destination of the second block.
    const auto insert = row("+extra\r"), last = row("-tail\r");
    QVERIFY(insert > 0 && last > insert);
    QCOMPARE(scm.selectionCounts(insert, last, false), QPoint(2, 1));
    scm.stageSelection(insert, last, false);
    ready();
    auto partial = edited;
    partial.replace("B\r\n", "B\r\nextra\r\n").replace("tail", "TAIL");
    QCOMPARE(index(), partial);
    scm.showDiff(name, true);
    ready();
    QCOMPARE(scm.splitText().size(), 2);
    const int start = scm.splitLine(row("+extra\r"));
    const int end = scm.splitLine(row("+TAIL\r"));
    QVERIFY(start > 0 && end > start);
    QCOMPARE(scm.selectionCounts(start, end, true), QPoint(2, 1));
    scm.stageSelection(start, end, true);
    ready();
    QCOMPARE(index(), edited);
    scm.showDiff(name, false);
    ready();
    const int eof = row("+END");
    QVERIFY(eof > 0);
    scm.stageSelection(eof, eof, false);
    ready();
    edited.replace("last", "END");
    QCOMPARE(index(), edited); // Keep both the CRLFs and the missing final LF.
    QFile file(root.filePath(name));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), work);
    file.close();
    const int stale = row("+beta\r");
    QVERIFY(stale > 0);
    QVERIFY(write(work + "\r\noutside\r\n"));
    scm.stageSelection(stale, stale, false);
    QTRY_VERIFY_WITH_TIMEOUT(!scm.busy(), 15000);
    QVERIFY(!scm.problem().isEmpty());
    QCOMPARE(index(), edited);

    // The source ends without a newline. Staging just the insertion
    // would silently join it to "END"; include the newline edit as well.
    const auto extended = edited + "\r\none more";
    QVERIFY(write(extended));
    scm.showDiff(name, false);
    ready();
    const auto extra = row("+one more");
    QVERIFY(extra > 0);
    scm.stageSelection(extra, extra, false);
    QTRY_VERIFY_WITH_TIMEOUT(!scm.busy(), 15000);
    QVERIFY(!scm.problem().isEmpty());
    QCOMPARE(index(), edited);
    scm.showDiff(name, false);
    ready();
    const auto finalEdit = row("+END\r");
    QVERIFY(finalEdit > 0);
    scm.stageSelection(finalEdit, row("+one more"), false);
    ready();
    QCOMPARE(index(), extended);

    // Separators inside one Git line must not shift the selected row in
    // either view. Even the visually escaped context must apply byte-for-byte.
    const QByteArray prefix = QString("a\rb\u2029c\u2028d\r\n").toUtf8();
    QVERIFY(write(prefix + "first\nsecond\n"));
    QCOMPARE(git({"add", "--", name}), "");
    QVERIFY(write(prefix + "1\n2\n"));
    scm.showDiff(name, false);
    ready();
    const auto lastChange = row("+2");
    const auto display = scm.displayPatch().split('\n');
    QCOMPARE(display.indexOf("+2") + 1, lastChange);
    QVERIFY(display.contains(" a␍b¶c↵d"));
    const auto sides = scm.splitText();
    QCOMPARE(sides.size(), 2);
    QCOMPARE(sides.last().split('\n').indexOf("2") + 1,
             scm.splitLine(lastChange));
    scm.stageSelection(lastChange, lastChange, false);
    ready();
    QCOMPARE(index(), prefix + "first\n2\n");
  }

  void projectGitTeam() {
    if (QStandardPaths::findExecutable("git").isEmpty())
      QSKIP("Git not installed");
    QTemporaryDir sandbox;
    QVERIFY(sandbox.isValid());
    const QDir base(sandbox.path());
    QVERIFY(base.mkdir("notes"));
    QVERIFY(base.mkdir("shared.git"));
    const QDir root(base.filePath("notes"));
    const QString remote = base.filePath("shared.git");
    const GitFixture git{root}, server{QDir(remote)};
    QCOMPARE(server({"init", "--bare", "-q", "--initial-branch=main"}), "");
    const auto write = [&](const QString &name, const QByteArray &text) {
      QFile file(root.filePath(name));
      return file.open(QIODevice::WriteOnly) && file.write(text) == text.size();
    };
    const QString path = "book 一 [1].txt";
    QVERIFY(write(path, "chapter 1\n"));
    QVERIFY(root.mkdir(".nd-harness"));
    QVERIFY(write(".nd-harness/private.txt", "local only\n"));

    ProjectGit repo;
    const auto wait = [&] { QTRY_VERIFY_WITH_TIMEOUT(!repo.busy(), 30000); };
    const auto ok = [&] {
      wait();
      QVERIFY2(repo.problem().isEmpty(), qPrintable(repo.problem()));
    };
    repo.trust(root.path());
    ok();
    QVERIFY(repo.canInitialize());
    QVERIFY(!root.exists(".git"));
    for (const auto *bad : {"not a branch", "HEAD", "-option", "@{-1}"}) {
      repo.initialize(bad);
      wait();
      QVERIFY(!repo.problem().isEmpty());
      QVERIFY(!root.exists(".git"));
    }
    repo.initialize("main");
    ok();
    QVERIFY(!repo.canInitialize());
    QCOMPARE(repo.branch(), "main");
    QVERIFY(repo.head().isEmpty());
    QCOMPARE(repo.changes().size(), 1);
    QVERIFY(repo.staged().isEmpty());
    git.configure();
    repo.stage(path, true);
    ok();
    repo.commit("First chapter");
    ok();
    const QString first = repo.head();
    QVERIFY(!first.isEmpty());
    QVERIFY(write(path, "chapter 2\n"));
    repo.stage(path, true);
    ok();
    repo.commit("Second chapter · 二");
    ok();
    const auto second = repo.head();
    QVERIFY(first != second);
    repo.logPage(0);
    ok();
    QCOMPARE(repo.history().size(), 2);
    QVERIFY(!repo.moreHistory());
    QCOMPARE(repo.history().front().toMap().value("subject").toString(),
             "Second chapter · 二");
    QCOMPARE(repo.history().last().toMap().value("id").toString(), first);
    repo.inspectCommit(first);
    ok();
    QCOMPARE(repo.commitFiles().size(), 1);
    QCOMPARE(repo.commitFiles().front().toMap().value("path").toString(), path);
    repo.showCommitFile(path);
    ok();
    QCOMPARE(repo.diffCommit(), first);
    QVERIFY(repo.diff().contains("+chapter 1"));
    QVERIFY(!repo.canStageHunk());
    QCOMPARE(repo.workingLine(repo.nextHunk(1, false)), 0);
    repo.inspectCommit(second);
    ok();
    repo.showCommitFile(path);
    ok();
    QVERIFY(repo.diff().contains("-chapter 1\n+chapter 2"));
    QVERIFY(!repo.canStageHunk());

    // A publish needs explicit local remote configuration and a separate
    // send. Never pick up another remote, a tag, or a new HEAD on retry.
    repo.prepareRemote({});
    ok();
    QVERIFY(repo.remotes().isEmpty() && repo.target().isEmpty());
    repo.addRemote("origin", remote);
    ok();
    QCOMPARE(repo.remotes(), QStringList{"origin"});
    QCOMPARE(repo.target().value("branch").toString(), "main");
    QCOMPARE(repo.target().value("id").toString(), second);
    QCOMPARE(server({"for-each-ref"}), "");
    QCOMPARE(git({"tag", "note"}), "");
    QCOMPARE(git({"config", "push.followTags", "true"}), "");
    QCOMPARE(git({"branch", "unrelated"}), "");
    repo.push();
    ok();
    QCOMPARE(server({"rev-parse", "main"}).trimmed(), second.toUtf8());
    QCOMPARE(server({"for-each-ref", "--format=%(refname)"}),
             "refs/heads/main\n");
    QCOMPARE(repo.upstream(), "origin/main");
    QCOMPARE(git({"rev-parse", "--abbrev-ref", "@{upstream}"}),
             "origin/main\n");
    QCOMPARE(server({"ls-tree", "--name-only", "-rz", "main"}),
             path.toUtf8() + '\0');

    // Verify the user-visible result from a second checkout. A teammate
    // can advance the branch. Fetch must never overwrite the open file.
    const GitFixture home{base};
    QCOMPARE(home({"clone", "-q", remote, "reader"}), "");
    const GitFixture reader{QDir(base.filePath("reader"))};
    reader.configure();
    QCOMPARE(reader({"show", "HEAD:" + path}), "chapter 2\n");
    QCOMPARE(reader({"commit", "-q", "--allow-empty", "-m", "Teammate"}), "");
    QCOMPARE(reader({"push", "-q", "origin", "main"}), "");
    repo.prepareRemote("origin");
    ok();
    repo.fetch();
    ok();
    QCOMPARE(git({"rev-parse", "origin/main"}), reader({"rev-parse", "HEAD"}));
    QCOMPARE(git({"rev-parse", "HEAD"}).trimmed(), second.toUtf8());
    QCOMPARE(repo.behind(), 1);
    repo.prepareRemote("origin");
    ok();
    repo.push();
    wait();
    QCOMPARE(
        repo.problem(),
        ProjectGit::tr(
            "Push rejected. Fetch and integrate the remote changes first."));
    QCOMPARE(server({"rev-parse", "main"}), reader({"rev-parse", "HEAD"}));
    QCOMPARE(git({"status", "--porcelain", "--untracked-files=no"}), "");
  }

  void projectGitFileHistory() {
    if (QStandardPaths::findExecutable("git").isEmpty())
      QSKIP("Git not installed");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QDir root(directory.path());
    const GitFixture git{root};
    git.init();
    QVERIFY(!QTest::currentTestFailed());
    const QString path = "Study [1].txt";
    const auto write = [&](const QString &name, const QByteArray &text) {
      QFile file(root.filePath(name));
      QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
      QCOMPARE(file.write(text), text.size());
    };
    const auto head = [&] {
      return QString::fromLatin1(git({"rev-parse", "HEAD"}).trimmed());
    };
    write(path, "first\n");
    write("Study 1.txt", "another file\n");
    QCOMPARE(git({"add", "."}), "");
    QCOMPARE(git({"commit", "-qm", "One"}), "");
    const auto first = head();
    write("Study 1.txt", "not a match\n");
    QCOMPARE(git({"commit", "-qam", "Unrelated"}), "");
    const auto unrelated = head();
    write(path, "second\n");
    QCOMPARE(git({"commit", "-qam", "Two"}), "");
    const auto second = head();
    write(path, "third\n");
    QCOMPARE(git({"commit", "-qam", "Three"}), "");
    const auto third = head();
    write(path, "staged\n");
    QCOMPARE(git({"add", "."}), "");
    write(path, "working copy\n");
    const auto status = [&] { return git({"status", "--porcelain=v2", "-z"}); };
    const auto before = status();
    ProjectGit repo;
    const auto ok = [&] {
      QTRY_VERIFY_WITH_TIMEOUT(!repo.busy(), 30000);
      QVERIFY2(repo.problem().isEmpty(), qPrintable(repo.problem()));
    };
    repo.trust(root.path());
    ok();
    repo.logPage(0, path);
    ok();
    QCOMPARE(repo.historyPath(), path);
    QCOMPARE(repo.history().size(), 3);
    QVERIFY(repo.commitFiles().isEmpty());
    QCOMPARE(repo.history().at(1).toMap().value("id").toString(), second);
    repo.pinRevision(unrelated);
    QVERIFY(repo.comparisonBase().isEmpty());
    repo.inspectCommit(unrelated);
    QVERIFY(!repo.busy());
    repo.inspectCommit(second);
    ok();
    QCOMPARE(repo.diffCommit(), second);
    QVERIFY(repo.diffBase().isEmpty());
    QVERIFY(repo.diff().contains("-first\n+second"));
    repo.pinRevision(first);
    QCOMPARE(repo.comparisonBase(), first);
    repo.inspectCommit(third);
    ok();
    QCOMPARE(repo.diffPath(), path);
    QCOMPARE(repo.diffBase(), first);
    QCOMPARE(repo.diffCommit(), third);
    QVERIFY(repo.diff().contains("-first\n+third"));
    QVERIFY(!repo.canStageHunk());
    repo.stageHunk(6);
    QVERIFY(!repo.busy());
    repo.pinRevision(third);
    repo.inspectCommit(first);
    ok();
    QVERIFY(repo.diff().contains("-third\n+first"));
    QCOMPARE(status(), before);
    QCOMPARE(git({"show", ":" + path}), "staged\n");
    QFile file(root.filePath(path));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), "working copy\n");
    file.close();
    repo.logPage(0);
    ok();
    QVERIFY(repo.historyPath().isEmpty());
    QVERIFY(repo.comparisonBase().isEmpty());
    QCOMPARE(repo.history().size(), 4);
    write("draft.txt", "not committed\n");
    repo.logPage(0, "draft.txt");
    ok();
    QCOMPARE(repo.historyPath(), "draft.txt");
    QVERIFY(repo.history().isEmpty() && repo.commitFiles().isEmpty());
    QVERIFY(repo.selectedCommit().isEmpty() && !repo.moreHistory());
    // A removed file still has a timeline. Do not recreate it.
    QCOMPARE(git({"--literal-pathspecs", "rm", "-qf", "--", path}), "");
    QCOMPARE(git({"commit", "-qm", "Remove"}), "");
    repo.logPage(0, path);
    ok();
    QCOMPARE(repo.history().size(), 4);
    repo.inspectCommit(head());
    ok();
    QVERIFY(repo.diff().contains("-third"));
    QVERIFY(!file.exists());
    // A reviewed origin cannot follow another HEAD or protected path.
    repo.pinRevision(first);
    QCOMPARE(git({"commit", "--allow-empty", "-qm", "New head"}), "");
    repo.inspectCommit(third);
    QTRY_VERIFY_WITH_TIMEOUT(!repo.busy(), 30000);
    QVERIFY(!repo.problem().isEmpty());
    QVERIFY(repo.comparisonBase().isEmpty());
    QVERIFY(repo.history().isEmpty());
    // The user's Git configuration must not substitute a former path,
    // which the patch reader would then show as an empty change.
    QCOMPARE(git({"config", "log.follow", "true"}), "");
    QCOMPARE(git({"mv", "--", "Study 1.txt", "Edition.txt"}), "");
    QCOMPARE(git({"commit", "-qm", "Rename"}), "");
    repo.logPage(0, "Edition.txt");
    ok();
    QCOMPARE(repo.history().size(), 1);
    QCOMPARE(repo.history().front().toMap().value("id").toString(), head());
    repo.inspectCommit(head());
    ok();
    QVERIFY(repo.diff().contains("+not a match"));
    repo.logPage(0, "Study 1.txt");
    ok();
    repo.pinRevision(unrelated);
    QCOMPARE(repo.comparisonBase(), unrelated);
    QVERIFY(
        repo.setProperty("objects", QStringList{root.filePath("Study 1.txt")}));
    repo.inspectCommit(first);
    QTRY_VERIFY_WITH_TIMEOUT(!repo.busy(), 30000);
    QVERIFY(!repo.problem().isEmpty());
    QVERIFY(repo.diffCommit().isEmpty());
    for (const auto *blocked :
         {"Study 1.txt", "../outside", ".git/config", ".nd-harness/private"}) {
      repo.logPage(0, blocked);
      QTRY_VERIFY_WITH_TIMEOUT(!repo.busy(), 30000);
      QVERIFY(!repo.problem().isEmpty());
      QVERIFY(repo.history().isEmpty());
    }
  }

  void projectGitHistoryPages() {
    if (QStandardPaths::findExecutable("git").isEmpty())
      QSKIP("Git not installed");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QDir root(directory.path());
    const GitFixture git{root};
    git.init();
    QVERIFY(!QTest::currentTestFailed());
    // The first page ends at #1. Keep the oldest commit and its deleted
    // file on the next page; the extra row must not consume that commit.
    QFile original(root.filePath("notes.txt"));
    QVERIFY(original.open(QIODevice::WriteOnly));
    original.write("first page\n");
    original.close();
    QCOMPARE(git({"add", "--", "notes.txt"}), "");
    QCOMPARE(
        git({"commit", "-qm", "<b>Original</b>", "-m", "--Title [v2] · 目录"}),
        "");
    const auto first =
        QString::fromLatin1(git({"rev-parse", "HEAD"}).trimmed());
    QCOMPARE(git({"rm", "-q", "--", "notes.txt"}), "");
    for (int i = 1; i <= kGitHistoryPageSize; ++i)
      QCOMPARE(
          git({"commit", "--allow-empty", "-qm", "#" + QString::number(i)}),
          "");

    ProjectGit repo;
    const auto ok = [&] {
      QTRY_VERIFY_WITH_TIMEOUT(!repo.busy(), 30000);
      QVERIFY2(repo.problem().isEmpty(), qPrintable(repo.problem()));
    };
    repo.trust(root.path());
    ok();
    repo.logPage(0);
    ok();
    QCOMPARE(repo.history().size(), kGitHistoryPageSize);
    QVERIFY(repo.moreHistory());
    const auto last = repo.history().last().toMap();
    QCOMPARE(last.value("subject").toString(), "#1");
    QSignalSpy reset(&repo, &ProjectGit::historyChanged);
    repo.inspectCommit(last.value("id").toString());
    ok();
    QVERIFY(reset.isEmpty());
    QCOMPARE(repo.commitFiles().size(), 1);
    QCOMPARE(repo.commitFiles().front().toMap().value("status").toString(),
             "D");
    repo.logPage(1);
    ok();
    QCOMPARE(reset.size(), 1);
    QVERIFY(!repo.moreHistory());
    QCOMPARE(repo.historyPage(), 1);
    QCOMPARE(repo.history().size(), 1);
    QCOMPARE(repo.history().front().toMap().value("subject").toString(),
             "<b>Original</b>");
    QCOMPARE(repo.selectedCommit(), first);
    repo.showCommitFile("notes.txt");
    ok();
    QCOMPARE(repo.diffCommit(), first);
    QVERIFY(repo.diff().contains("+first page"));
    QVERIFY(!original.exists());
    // More than a whole page of branch history, but the creation and
    // deletion must both appear on the first page for this exact path.
    repo.logPage(0, "notes.txt");
    ok();
    QCOMPARE(repo.history().size(), 2);
    QCOMPARE(repo.history().last().toMap().value("id").toString(), first);
    QVERIFY(!repo.moreHistory());

    // Search the body of a commit beyond the unfiltered first page. A
    // bracket, a leading dash and a non-ASCII phrase are literal text.
    repo.logPage(0, {}, "--title [v2] · 目录");
    ok();
    QCOMPARE(repo.history().size(), 1);
    QCOMPARE(repo.selectedCommit(), first);
    QCOMPARE(repo.commitFiles().size(), 1);
    repo.logPage(0, {}, "EDITOR TEST", true);
    ok();
    QVERIFY(repo.moreHistory());
    repo.logPage(1, {}, "EDITOR TEST", false);
    QVERIFY(!repo.busy());
    QCOMPARE(repo.historyPage(), 0);
    repo.logPage(1, {}, "EDITOR TEST", true);
    ok();
    QCOMPARE(repo.historyPage(), 1);
    QCOMPARE(repo.selectedCommit(), first);
    repo.logPage(0, "notes.txt", "#2");
    ok();
    QVERIFY(repo.history().isEmpty());
    QVERIFY(repo.commitFiles().isEmpty());
    QVERIFY(repo.selectedCommit().isEmpty());
    repo.logPage(0, "notes.txt", "[v2]");
    ok();
    QCOMPARE(repo.history().size(), 1);
    QCOMPARE(repo.history().first().toMap().value("id").toString(), first);
    repo.logPage(0, {}, "title\n#2");
    QTRY_VERIFY_WITH_TIMEOUT(!repo.busy(), 30000);
    QVERIFY(!repo.problem().isEmpty());
    repo.logPage(0);
    ok();
    QCOMPARE(repo.selectedCommit(), repo.head());
    QVERIFY(repo.commitFiles().isEmpty());
    // A new external commit invalidates the selected revision and page.
    QCOMPARE(git({"commit", "--allow-empty", "-qm", "Elsewhere"}), "");
    repo.inspectCommit(last.value("id").toString());
    QTRY_VERIFY_WITH_TIMEOUT(!repo.busy(), 30000);
    QVERIFY(!repo.problem().isEmpty());
    QVERIFY(repo.selectedCommit().isEmpty() && repo.commitFiles().isEmpty());
  }

  void projectGitReviewDestination() {
    if (QStandardPaths::findExecutable("git").isEmpty())
      QSKIP("Git not installed");
    QTemporaryDir sandbox;
    QVERIFY(sandbox.isValid());
    const QDir base(sandbox.path());
    QVERIFY(base.mkdir("team notes"));
    QVERIFY(base.mkdir("one.git"));
    QVERIFY(base.mkdir("two.git"));
    const GitFixture git{QDir(base.filePath("team notes"))};
    const GitFixture a{QDir(base.filePath("one.git"))};
    const GitFixture b{QDir(base.filePath("two.git"))};
    QCOMPARE(a({"init", "--bare", "-q"}), "");
    QCOMPARE(b({"init", "--bare", "-q"}), "");
    git.init();
    QCOMPARE(git({"commit", "--allow-empty", "-q", "-m", "Start"}), "");
    ProjectGit repo;
    const auto wait = [&] { QTRY_VERIFY_WITH_TIMEOUT(!repo.busy(), 30000); };
    repo.trust(git.root.path());
    wait();
    repo.addRemote("team", a.root.path());
    wait();
    QVERIFY2(!repo.target().isEmpty(), qPrintable(repo.problem()));
    QCOMPARE(git({"remote", "set-url", "team", b.root.path()}), "");
    repo.push();
    wait();
    QVERIFY(!repo.problem().isEmpty());
    QVERIFY(repo.target().isEmpty());
    QCOMPARE(b({"for-each-ref"}), "");
    repo.prepareRemote("team");
    wait();
    QCOMPARE(git({"commit", "--allow-empty", "-q", "-m", "Not reviewed"}), "");
    repo.push();
    wait();
    QVERIFY(!repo.problem().isEmpty());
    QCOMPARE(b({"for-each-ref"}), "");
    QCOMPARE(git({"remote", "set-url", "--add", "team", a.root.path()}), "");
    repo.prepareRemote("team");
    wait();
    QVERIFY(!repo.problem().isEmpty());
    QVERIFY(repo.target().isEmpty());
    QCOMPARE(a({"for-each-ref"}), "");
    QCOMPARE(b({"for-each-ref"}), "");
    // A configured remote must describe a single safe destination.
    // No network command runs during this check.
    QCOMPARE(git({"remote", "add", "invalid",
                  "https://user:example@example.invalid/team.git"}),
             "");
    repo.prepareRemote("invalid");
    wait();
    QVERIFY(repo.target().isEmpty());
    QVERIFY(!repo.problem().contains("user:example"));
    // An older local commit can still contain protected state even if
    // the current tip is clean. No automatic retry or stale transfer.
    QCOMPARE(git({"remote", "add", "single", a.root.path()}), "");
    QVERIFY(git.root.mkdir(".nd-harness"));
    QFile local(git.root.filePath(".nd-harness/private.txt"));
    QVERIFY(local.open(QIODevice::WriteOnly));
    local.write("sample");
    local.close();
    QCOMPARE(git({"add", "-f", "--", ".nd-harness/private.txt"}), "");
    QCOMPARE(git({"commit", "-q", "-m", "Private"}), "");
    QCOMPARE(git({"rm", "-q", "--", ".nd-harness/private.txt"}), "");
    QCOMPARE(git({"commit", "-q", "-m", "Removed"}), "");
    repo.prepareRemote("single");
    wait();
    QVERIFY2(!repo.target().isEmpty(), qPrintable(repo.problem()));
    repo.push();
    wait();
    QVERIFY(!repo.problem().isEmpty());
    QCOMPARE(a({"for-each-ref"}), "");
  }

  void projectGitNestedRepository() {
    if (QStandardPaths::findExecutable("git").isEmpty())
      QSKIP("Git not installed");
    QTemporaryDir sandbox;
    QVERIFY(sandbox.isValid());
    const GitFixture outer{QDir(sandbox.path())};
    outer.init();
    QVERIFY(outer.root.mkpath("team/notes"));
    const GitFixture child{QDir(outer.root.filePath("team/notes"))};
    ProjectGit nested;
    nested.trust(child.root.path());
    QTRY_VERIFY(!nested.busy());
    QVERIFY(nested.canInitialize());
    QCOMPARE(nested.directory(), child.root.canonicalPath());
    QVERIFY2(nested.problem().isEmpty(), qPrintable(nested.problem()));
    const QString reviewed = outer.root.canonicalPath();
    QCOMPARE(nested.parentRepository(), reviewed);
    QVERIFY(nested.branch().isEmpty());
    QVERIFY(nested.changes().isEmpty());
    // The one-click command is only valid outside a repository.
    nested.initialize("main");
    QTRY_VERIFY(!nested.busy());
    QVERIFY(!child.root.exists(".git"));

    // Another checkout appeared between the review and the click.
    const GitFixture nearer{QDir(outer.root.filePath("team"))};
    nearer.init();
    nested.initialize("main", reviewed);
    QTRY_VERIFY(!nested.busy());
    QVERIFY(!nested.problem().isEmpty());
    QCOMPARE(nested.parentRepository(), nearer.root.canonicalPath());
    QVERIFY(!child.root.exists(".git"));

    // A new local repository wins, too. Never reinitialize or relabel it.
    QCOMPARE(child({"init", "-q", "--initial-branch=existing"}), "");
    nested.initialize("main", nearer.root.canonicalPath());
    QTRY_VERIFY(!nested.busy());
    QVERIFY(!nested.canInitialize());
    QVERIFY(nested.parentRepository().isEmpty());
    QCOMPARE(nested.branch(), "existing");
    QCOMPARE(child({"symbolic-ref", "--short", "HEAD"}), "existing\n");
  }

  void projectGitRejectsDifferentWorktreeRoot() {
    if (QStandardPaths::findExecutable("git").isEmpty())
      QSKIP("Git not installed");
    QTemporaryDir sandbox;
    QVERIFY(sandbox.isValid());
    QDir parent(sandbox.path());
    QVERIFY(parent.mkdir("sibling"));
    // A working tree above the project gives a nonempty prefix. A sibling
    // can have an empty prefix even though the project is outside the tree.
    for (const auto &tree : {parent.path(), parent.filePath("sibling")}) {
      QTemporaryDir project(parent.filePath("project-XXXXXX"));
      QVERIFY(project.isValid());
      const GitFixture git{QDir(project.path())};
      git.init();
      QCOMPARE(git({"config", "core.worktree", tree}), "");
      ProjectGit repo;
      repo.trust(git.root.path());
      QTRY_VERIFY(!repo.busy());
      QVERIFY(!repo.problem().isEmpty());
      QVERIFY(repo.branch().isEmpty());
      QVERIFY(!repo.canInitialize());
    }
  }

  void projectGitRejectsAdministrativeFolders() {
    if (QStandardPaths::findExecutable("git").isEmpty())
      QSKIP("Git not installed");
    QTemporaryDir sandbox;
    const GitFixture git{QDir(sandbox.path())};
    QVERIFY(sandbox.isValid());
    git.init();
    QVERIFY(git.root.mkpath("unfinished/.git"));
    QVERIFY(git.root.mkdir("archive.git"));
    const GitFixture bare{QDir(git.root.filePath("archive.git"))};
    QCOMPARE(bare({"init", "--bare", "-q"}), "");
    for (const auto *path : {".git/objects", "archive.git", "unfinished"}) {
      ProjectGit repo;
      repo.trust(git.root.filePath(path));
      QTRY_VERIFY(!repo.busy());
      QVERIFY(!repo.canInitialize());
      QVERIFY(!repo.problem().isEmpty());
      QVERIFY(repo.branch().isEmpty());
    }
  }

  void projectGitReview() {
    if (QStandardPaths::findExecutable("git").isEmpty())
      QSKIP("Git not installed");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QDir root(directory.path());
    const GitFixture git{root};
    git.init();
    QVERIFY(!QTest::currentTestFailed());
    const auto write = [&](const QString &path, const QByteArray &bytes) {
      QFile file(root.filePath(path));
      return file.open(QIODevice::WriteOnly) &&
             file.write(bytes) == bytes.size();
    };
    const QString name = "-notes [1] #一.txt";
    const QString other = "-notes 1 #一.txt";
    QVERIFY(write(name, "line one\n"));
    QVERIFY(write(other, "not selected\n"));
    QVERIFY(root.mkdir(".nd-harness"));
    QVERIFY(write(".nd-harness/private.txt", "not part of the project\n"));
    ProjectGit scm;
    QSignalSpy commits(&scm, &ProjectGit::committed);
    const auto ready = [&] {
      QTRY_VERIFY_WITH_TIMEOUT(!scm.busy(), 15000);
      QVERIFY2(scm.problem().isEmpty(), qPrintable(scm.problem()));
    };
    scm.trust(root.path());
    ready();
    QVERIFY(!scm.branch().isEmpty());
    QCOMPARE(scm.changes().size(), 2);
    QVERIFY(scm.staged().isEmpty() && !scm.canCommit());
    scm.showDiff(name, false);
    ready();
    QVERIFY(scm.diff().contains("+line one"));
    QVERIFY(!scm.canStageHunk());
    QCOMPARE(scm.additions(), 1);
    QCOMPARE(scm.deletions(), 0);
    QCOMPARE(scm.hunkCount(), 1);
    QCOMPARE(scm.lineNumbers(scm.nextHunk(1, false) + 1), QPoint(0, 1));
    scm.stage(name, true);
    ready();
    QCOMPARE(scm.staged().size(), 1);
    QCOMPARE(scm.staged().first().toMap().value("path").toString(), name);
    scm.stage(name, false);
    ready();
    QVERIFY(scm.staged().isEmpty());
    QVERIFY(QFile::exists(root.filePath(name)));
    scm.stage(name, true);
    ready();
    QVERIFY(write(name, "line two\n"));
    scm.showDiff(name, true);
    ready();
    QVERIFY(scm.diff().contains("+line one"));
    QVERIFY(!scm.diff().contains("line two"));
    QCOMPARE(scm.changes().size(), 2);
    scm.commit("Initial review");
    ready();
    QCOMPARE(commits.size(), 1);
    QCOMPARE(git({"show", "HEAD:" + name}), "line one\n");
    QCOMPARE(git({"ls-files", "-z"}), name.toUtf8() + '\0');
    scm.showDiff(name, false);
    ready();
    QVERIFY(scm.diff().contains("-line one") &&
            scm.diff().contains("+line two"));
    QCOMPARE(scm.lineNumbers(scm.nextHunk(1, false)), QPoint());
    QCOMPARE(scm.lineNumbers(scm.nextHunk(1, false) + 1), QPoint(1, 0));
    QCOMPARE(scm.lineNumbers(scm.nextHunk(1, false) + 2), QPoint(0, 1));
    scm.stage(name, true);
    ready();
    scm.stage(name, false);
    ready();
    QVERIFY(scm.staged().isEmpty());
    QVERIFY(scm.changes().size() == 2);
    scm.stage(name, true);
    ready();
    // Even if the list of names is identical, an external re-stage is
    // a different index. Never commit the new bytes on the old review.
    QVERIFY(write(name, "line 333\n"));
    QCOMPARE(git({"--literal-pathspecs", "add", "--", name}), "");
    scm.commit("Out of date");
    QTRY_VERIFY(!scm.busy());
    QVERIFY(!scm.problem().isEmpty());
    QCOMPARE(commits.size(), 1);
    QCOMPARE(git({"show", "HEAD:" + name}), "line one\n");
    scm.showDiff(name, true);
    ready();
    QVERIFY(scm.diff().contains("+line 333"));
    scm.commit("Reviewed");
    ready();
    QCOMPARE(commits.size(), 2);

    // Index two distant changes. File headers and the missing-newline
    // marker must not count towards either column.
    QByteArray longText;
    for (int n = 1; n <= 40; ++n)
      longText += QByteArray::number(n) + '\n';
    QVERIFY(write(other, longText));
    scm.stage(other, true);
    ready();
    longText.replace("1\n2\n", "1\nextra\n2\n");
    longText.chop(3);
    longText += "last";
    // The working file has been deleted but it is still in the index.
    QVERIFY(QFile::remove(root.filePath(other)));
    scm.refresh();
    ready();
    QCOMPARE(scm.staged().size(), 1);
    QCOMPARE(scm.changes().size(), 1);
    for (const auto &file : {scm.staged().first(), scm.changes().first()}) {
      const auto entry = file.toMap();
      QVERIFY(entry.value("available").toBool());
      QCOMPARE(entry.value("canOpen"), QVariant(false));
    }
    QVERIFY(write(other, longText));
    scm.showDiff(other, false);
    ready();
    QVERIFY(scm.staged().first().toMap().value("canOpen").toBool());
    QVERIFY(scm.changes().first().toMap().value("canOpen").toBool());
    QCOMPARE(scm.hunkCount(), 2);
    QCOMPARE(scm.additions(), 2);
    QCOMPARE(scm.deletions(), 1);
    const auto first = scm.nextHunk(1, false);
    const auto last = scm.nextHunk(first, false);
    QVERIFY(first > 1 && last > first);
    QCOMPARE(scm.nextHunk(last, false), first);
    QCOMPARE(scm.nextHunk(first, true), last);
    QCOMPARE(scm.lineNumbers(first + 1), QPoint(1, 1));
    QCOMPARE(scm.lineNumbers(first + 2), QPoint(0, 2));
    QCOMPARE(scm.lineNumbers(first + 3), QPoint(2, 3));
    QCOMPARE(scm.lastLine(), 41);
    scm.stage(other, false);
    ready();
    QCOMPARE(scm.hunkCount(), 0);
    QVERIFY(QFile::remove(root.filePath(name)));
    scm.refresh();
    ready();
    scm.stage(name, true);
    ready();
    QCOMPARE(scm.staged().first().toMap().value("status").toString(), "D");
    QCOMPARE(scm.staged().first().toMap().value("canOpen").toBool(), false);
    scm.stage(name, false);
    ready();
    QVERIFY(!QFile::exists(root.filePath(name)));
    // A directory may have been removed along with its last file.
    const QString nested = "gone/nested.txt";
    QVERIFY(root.mkdir("gone"));
    QVERIFY(write(nested, "nested\n"));
    QCOMPARE(git({"add", "--", nested}), "");
    QCOMPARE(git({"commit", "-qm", "Folder"}), "");
    QVERIFY(QFile::remove(root.filePath(nested)));
    QVERIFY(root.rmdir("gone"));
    scm.showDiff(nested, false);
    ready();
    QVERIFY(scm.diff().contains("-nested"));
    scm.stage(nested, true);
    ready();
    QCOMPARE(scm.staged().first().toMap().value("status").toString(), "D");
    scm.stage(nested, false);
    ready();
    QVERIFY(!QFile::exists(root.filePath(nested)));
    scm.stage("../outside", true);
    QTRY_VERIFY(!scm.busy());
    QVERIFY(!scm.problem().isEmpty());
    QCOMPARE(git({"add", "--", ".nd-harness/private.txt"}), "");
    scm.refresh();
    ready();
    QVERIFY(!scm.canCommit());
    scm.commit("Blocked");
    QTRY_VERIFY(!scm.busy());
    QCOMPARE(commits.size(), 2);
    QVERIFY(!scm.problem().isEmpty());
  }

  void splitReviewAlignsDifferentFonts() {
    QTextDocument left, right;
    ProjectDocument before, after;
    before.attachText(&left);
    after.attachText(&right);
    const QString original = "first\nold\nlast";
    const QString revised = QStringLiteral("first\n笔记 🙂\nlast");
    left.setPlainText(original);
    right.setPlainText(revised);
    // Simulate a taller fallback even on CI without a CJK font.
    QTextCursor cursor(&right);
    cursor.setPosition(6);
    cursor.select(QTextCursor::BlockUnderCursor);
    QTextCharFormat taller;
    taller.setFontPointSize(32);
    cursor.mergeCharFormat(taller);
    const auto lastTop = [](QTextDocument &doc) {
      doc.size();
      return doc.lastBlock().layout()->position().y();
    };
    QVERIFY(lastTop(right) > lastTop(left));
    for (int pass = 0; pass < 2; ++pass) {
      before.alignReviewRows(&after);
      QCOMPARE(lastTop(left), lastTop(right));
      QCOMPARE(left.toPlainText(), original);
      QCOMPARE(right.toPlainText(), revised);
    }
  }

  void editorSearchScopes() {
    QTextDocument text;
    ProjectDocument doc;
    doc.attachText(&text);
    const QString words = QStringLiteral(
        "foo foo_bar _foo foo2 Foo 🙂foo foo字 foo\u0301 𠮷foo\nfoo");
    text.setPlainText(words);
    const int last = words.lastIndexOf("foo");
    QCOMPARE(doc.matchCount("foo", last, false, true), QPoint(4, 4));
    QCOMPARE(doc.matchCount("foo", last, true, true), QPoint(3, 3));
    QCOMPARE(doc.matchCount("foo", 3, false, false), QPoint(0, 10));
    QCOMPARE(doc.findText("foo", 0, true, true, true), last);
    QCOMPARE(doc.findText("foo", last + 3, false, true, true), 0);
    // A range cutting through a name never creates a word boundary.
    QVERIFY(doc.limitFind(0, 7));
    QCOMPARE(doc.matchCount("foo", 0, false, true), QPoint(1, 1));
    QCOMPARE(doc.matchCount("foo", 4, false, false), QPoint(2, 2));
    QVERIFY(!doc.limitFind(-1, 0));
    QCOMPARE(doc.replaceAll("foo", "chapter", false, true), 1);
    QCOMPARE(text.toPlainText(), "chapter" + words.mid(3));
    doc.clearFind();
    const auto book = QStringLiteral("item\nitem\u00a0+ item\nitem");
    text.setPlainText(book);
    QVERIFY(doc.limitFind(5, 16));
    QCOMPARE(doc.replaceAll("item", "longer", true), 2);
    QCOMPARE(text.toRawText(),
             QStringLiteral("item\u2029longer\u00a0+ longer\u2029item"));
    QCOMPARE(doc.matchCount("longer", 5, true, false), QPoint(1, 2));
    QCOMPARE(doc.replaceAll("item", "bad", true), 0);
    text.undo();
    QCOMPARE(doc.matchCount("item", 5, true, false), QPoint(1, 2));
    QCOMPARE(doc.replaceAll("item", "i", true), 2);
    text.undo();
    doc.clearFind();
    QCOMPARE(doc.replaceAll("item", "entry", true), 4);
    QCOMPARE(text.blockCount(), 3);
    text.undo();
    QCOMPARE(text.toRawText(),
             QString(book).replace('\n', QChar::ParagraphSeparator));
    // Deleting all matches in a locked span must not expand to the file.
    QVERIFY(doc.limitFind(0, 4));
    QCOMPARE(doc.replaceAll("item", "", true), 1);
    QCOMPARE(doc.findText("item", 0, false, true), -1);
    QCOMPARE(doc.replaceAll("item", "bad", true), 0);
    doc.clearFind();
    QCOMPARE(doc.matchCount("item", 1, false, false), QPoint(1, 3));
    QCOMPARE(doc.findText("", 0, false, true), -1);
    text.setPlainText(QString(4096, 'a'));
    QCOMPARE(doc.replaceAll("a", QString(4096, 'b'), true), -1);
    QCOMPARE(text.toPlainText(), QString(4096, 'a'));
  }

  void editTextFile() {
    QTemporaryDir root;
    const auto path = root.filePath("note # 25% [一].py");
    QFile file(path);
    const auto write = [&](const QByteArray &bytes) {
      const bool written =
          file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
      file.close();
      return written;
    };
    const auto read = [&] {
      if (!file.open(QIODevice::ReadOnly))
        return QByteArray{};
      const auto bytes = file.readAll();
      file.close();
      return bytes;
    };

    const QByteArray sample =
        "\xef\xbb\xbf# 示例\xc2\xa0\xe2\x98\x95\r\nvalue = 24\r\nprint(value)";
    QVERIFY(write(sample));
    QTextDocument text;
    ProjectDocument doc;
    doc.attachText(&text);
    QVERIFY2(doc.open(root.path(), path, {}, false), qPrintable(doc.problem()));
    QVERIFY(!doc.modified());
    QCOMPARE(doc.language(), "python");
    QCOMPARE(doc.indentation(), "    ");
    QVERIFY(doc.encoding().contains("BOM") && doc.encoding().endsWith("CRLF"));
    QCOMPARE(doc.lineAt(doc.lineStart(2)), 2);
    QCOMPARE(doc.restorePosition(2, 4), doc.lineStart(2) + 3);
    QCOMPARE(doc.restorePosition(90, 100), text.characterCount() - 1);
    QCOMPARE(doc.findText("VALUE", 0, false, false), doc.lineStart(2));
    QCOMPARE(doc.findText("VALUE", 0, false, true), -1);
    QCOMPARE(doc.findText("value", 0, true, true), doc.lineStart(3) + 6);
    QCOMPARE(doc.replaceAll("value", "price", true), 2);
    QVERIFY(doc.modified());
    text.undo();
    QVERIFY(!doc.modified());
    text.redo();
    QVERIFY2(doc.save({}), qPrintable(doc.problem()));
    QCOMPARE(read(), QByteArray(sample).replace("value", "price"));
    QVERIFY(!doc.modified());
    text.undo();
    QVERIFY(doc.modified());

    // A same-size external edit is still a conflict. No automatic retries.
    const auto external = QByteArray(sample).replace("value", "other");
    QVERIFY(write(external));
    QVERIFY(!doc.save({}));
    QVERIFY(doc.conflict() && doc.modified());
    QCOMPARE(read(), external);
    QVERIFY2(doc.reload({}), qPrintable(doc.problem()));
    QVERIFY(!doc.conflict() && !doc.modified());
    QVERIFY(!text.isUndoAvailable());
    QCOMPARE(doc.replace(doc.lineStart(2), doc.lineStart(2) + 5, "total"),
             doc.lineStart(2) + 5);
    QVERIFY(!doc.save({path}));
    QCOMPARE(read(), external);
    QVERIFY(file.remove());
    QVERIFY(!doc.save({}));
    QVERIFY(!file.exists());
    QVERIFY(!doc.reload({}));
    QVERIFY(doc.modified());
    QVERIFY(text.toPlainText().contains("total"));

    QVERIFY(write("if ok:\n  pass\n"));
    QVERIFY(doc.open(root.path(), path, {}, false));
    QCOMPARE(doc.indentation(), "  ");
    QVERIFY(write("if ok:\n\tpass\n"));
    QVERIFY(doc.open(root.path(), path, {}, false));
    QCOMPARE(doc.indentation(), "\t");

    // An old column inside a combining sequence or a surrogate pair must
    // not split the new grapheme when a closed file has changed on disk.
    QVERIFY(write(QStringLiteral("ae\u0301\U0001F680").toUtf8()));
    QVERIFY(doc.open(root.path(), path, {}, false));
    QCOMPARE(doc.sourcePosition(0, 1), -1);
    QCOMPARE(doc.sourcePosition(1, 0), -1);
    QCOMPARE(doc.sourcePosition(1, 3), 1);
    QCOMPARE(doc.sourcePosition(1, 5), 3);
    QCOMPARE(doc.sourcePosition(1, 1000), -1);
    QCOMPARE(doc.restorePosition(1, 3), 1);
    QCOMPARE(doc.restorePosition(1, 5), 3);
    for (const auto &bad :
         {QByteArray("a\0b", 3), QByteArray("\xff"), QByteArray("a\nb\r\n")}) {
      QVERIFY(write(bad));
      QVERIFY(!doc.open(root.path(), path, {}, false));
      QCOMPARE(read(), bad);
    }
  }

  void createProjectTextFile() {
    QTemporaryDir root;
    QTemporaryDir outside;
    QVERIFY(root.isValid() && outside.isValid());
    QTextDocument text;
    ProjectDocument doc;
    doc.attachText(&text);
    for (const auto *name : {"../else", ".nd-agent/a", ".ND-HARNESS/record",
                             ".git", "app.neverd/data"})
      QVERIFY(!doc.open(root.path(), root.filePath(name), {}, true));
    const auto path = root.filePath("A + B.py");
    QVERIFY(!doc.open(root.path(), outside.filePath("else"), {}, true));
    QVERIFY(doc.open(root.path(), path, {}, true));
    QVERIFY(doc.modified());
    QVERIFY(doc.newFile());
    QVERIFY(!QFile::exists(path));
    doc.replace(0, 0, "print(1)\n");
    QVERIFY(doc.save({}));
    QVERIFY(!doc.modified());
    QVERIFY(!doc.newFile());
    QVERIFY(!doc.open(root.path(), path, {}, true));
    QVERIFY(!doc.open(root.path(), path, {path}, false));
    const auto second = root.filePath("other.txt");
    QVERIFY(doc.open(root.path(), second, {}, true));
    QFile concurrent(second);
    QVERIFY(concurrent.open(QIODevice::WriteOnly));
    QCOMPARE(concurrent.write("other"), 5);
    concurrent.close();
    QVERIFY(!doc.save({}));
    QVERIFY(concurrent.open(QIODevice::ReadOnly));
    QCOMPARE(concurrent.readAll(), "other");
#ifndef Q_OS_WIN
    const auto alias = root.filePath("link");
    QVERIFY(QFile::link(path, alias));
    QVERIFY(!doc.open(root.path(), alias, {}, false));
    const auto sub = root.filePath("linked");
    QVERIFY(QFile::link(outside.path(), sub));
    QVERIFY(!doc.open(root.path(), sub + "/other", {}, true));
#endif
  }

  void editSyntaxDoesNotModifyText() {
    QTextDocument document;
    // Like the live editor, install the layout that drives contentsChange.
    document.documentLayout();
    document.setPlainText("'''open\ninside\n'''\nvalue = True");
    document.setModified(false);
    syntax::EditorHighlighter highlighter(&document);
    const QColor stringColor("#db8432");
    highlighter.setStyle("python", {{"string", stringColor}});
    const auto colored = [&](int line) {
      const auto colors = document.findBlockByNumber(line).layout()->formats();
      return !colors.isEmpty() &&
             colors.first().format.foreground().color() == stringColor;
    };
    QVERIFY(colored(1));
    QVERIFY(!colored(3));
    QVERIFY(!document.isModified() && !document.isUndoAvailable());
    QTextCursor cursor(&document);
    cursor.setPosition(3, QTextCursor::KeepAnchor);
    cursor.removeSelectedText();
    QVERIFY(!colored(1));
    QVERIFY(colored(3));
    document.undo();
    QVERIFY(colored(1));
    QVERIFY(!document.isModified());
  }

  void pathDirectory() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    QDir dir(root.path());
    QVERIFY(dir.mkdir("notes"));
    for (const auto *name : {"10.md", "02.txt", ".hidden", "note #23 %20.md"}) {
      QFile file(dir.filePath(name));
      QVERIFY(file.open(QIODevice::WriteOnly));
      if (QString(name) == "10.md")
        QCOMPARE(file.write("larger file"), 11);
    }
    PathDirectory listing;
    QVERIFY(listing.enter(dir.filePath("notes"), true, false));
    const auto trail = listing.ancestors();
    QVERIFY(trail.size() >= 2);
    QCOMPARE(trail.constLast().toMap()["title"].toString(), "notes");
    QCOMPARE(trail.constLast().toMap()["path"].toString(), listing.location());
    QCOMPARE(trail[trail.size() - 2].toMap()["path"].toString(),
             QDir::toNativeSeparators(root.path()));
    QVERIFY(listing.enter(root.path(), false, false));
    QTRY_VERIFY(!listing.loading());
    QCOMPARE(listing.rowCount(), 4);
    QVERIFY(listing.folderAt(0));
    listing.order(true, true);
    QVERIFY(listing.folderAt(0));
    QCOMPARE(listing.nameAt(1), "10.md");
    listing.order(true, false);
    QCOMPARE(listing.nameAt(3), "10.md");
    listing.order(false, false);
    listing.filter("no", "Markdown (*.md *.markdown)");
    QCOMPARE(listing.rowCount(), 2);
    QCOMPARE(listing.nameAt(1), "note #23 %20.md");
    const auto file = listing.inspect(listing.nameAt(1), "", "");
    QCOMPARE(file.value("url").toUrl().toLocalFile(),
             dir.filePath(listing.nameAt(1)));
    QVERIFY(
        listing.inspect("02.txt", "", "Markdown (*.md *.markdown)").isEmpty());
    QCOMPARE(
        listing.inspect("memo", "ndmemory.json", "Memory (*.ndmemory.json)")
            .value("url")
            .toUrl()
            .toLocalFile(),
        dir.filePath("memo.ndmemory.json"));
    QVERIFY(!listing.enter("missing", true, true));
    QVERIFY(!listing.createFolder("new/child"));
    QVERIFY(listing.createFolder("New folder"));
    QVERIFY(listing.enter(".", true, false));
    listing.filter("", "");
    QTRY_VERIFY(!listing.loading());
    QCOMPARE(listing.rowCount(), 2);
    QVERIFY(listing.enter(".", false, true));
    QTRY_VERIFY(!listing.loading());
    QCOMPARE(listing.rowCount(), 6);
  }

  void reviewChangedFiles_data() {
    QTest::addColumn<QString>("action");
    for (const auto *name :
         {"filter", "diff", "scroll", "history", "historyDetails", "review",
          "tabs", "open", "blocks"})
      QTest::newRow(name) << QString::fromLatin1(name);
  }
  void reviewChangedFiles() {
    if (QStandardPaths::findExecutable("git").isEmpty())
      QSKIP("Git not installed");
    checkMainWindow(WindowCheck::ChangedFiles);
  }
  void reviewStagedAndSavedFilesInWorkspace() {
    if (QStandardPaths::findExecutable("git").isEmpty())
      QSKIP("Git not installed");
    checkMainWindow(WindowCheck::SourceControl);
  }
  void initializeGitInSubfolder() {
    if (QStandardPaths::findExecutable("git").isEmpty())
      QSKIP("Git not installed");
    checkMainWindow(WindowCheck::NestedRepository);
  }
  void editInWorkspace() { checkMainWindow(WindowCheck::Editor); }
  void reviewUnsavedFiles() { checkMainWindow(WindowCheck::UnsavedFiles); }
  void pickPathsInWindow() { checkMainWindow(WindowCheck::Paths); }
  void dropAnalysisObjects() {
    QTest::failOnWarning(
        QRegularExpression("EvidenceView[.]qml:.*Binding loop"));
    checkMainWindow(WindowCheck::ObjectDrop);
  }
  void pasteAndDropImages() {
    if (QGuiApplication::platformName() != "offscreen")
      QSKIP("Do not replace the desktop clipboard");
    checkMainWindow(WindowCheck::Images);
  }
  void archivedChatConfirmationStaysAboveSettings() {
    checkMainWindow(WindowCheck::ArchivedChat);
  }
  void longProjectPathLeavesTheRemovalChoiceVisible() {
    checkMainWindow(WindowCheck::RemoveLocation);
  }
  void navigateSourceFile_data() {
    QTest::addColumn<QString>("language");
    QTest::addColumn<QString>("theme");
    QTest::newRow("CJK") << QString("zh-CN") << QString("dark");
    QTest::newRow("RTL") << QString("ar") << QString("light");
    QTest::newRow("long labels") << QString("de") << QString("hc-dark");
    QTest::newRow("English") << QString("en") << QString("hc-light");
  }
  void navigateSourceFile() { checkMainWindow(WindowCheck::Source); }
  void openAndFindInProjectFile() { checkMainWindow(WindowCheck::Files); }
  void addContextWithNoObjects() { checkMainWindow(WindowCheck::Context); }
  void memoryEditorStartsInTheNote() { checkMainWindow(WindowCheck::Memory); }
  void composerMouseSelection() { checkMainWindow(WindowCheck::Selection); }
  void objectApprovalFollowsTheRequestingChat() {
    checkMainWindow(WindowCheck::ObjectApproval);
  }
  void replyVersionsStayInPlace() {
    checkMainWindow(WindowCheck::ReplyVersions);
  }
  void independentPassageFollowUp() { checkMainWindow(WindowCheck::Passage); }
  void queueFromBothComposers() { checkMainWindow(WindowCheck::Queue); }
  void steerFromBothComposers() { checkMainWindow(WindowCheck::Steering); }
  void commandKeyRepeat() { checkMainWindow(WindowCheck::Repeat); }
  void exportCommandsUseTheFocusedConversation() {
    checkMainWindow(WindowCheck::Export);
  }
  void findShortcutUsesTheFocusedConversation() {
    checkMainWindow(WindowCheck::Find);
  }

  void shortcutOpensAndRefocusesSideChat() {
    checkMainWindow(WindowCheck::SideChat);
  }

  void readingZoomPreservesDraftAndPreferences() {
    checkMainWindow(WindowCheck::Zoom);
  }

private:
  enum class WindowCheck {
    Welcome,
    Unavailable,
    ModelForm,
    SettingsIcons,
    Updates,
    Resize,
    Caption,
    CycleChats,
    SwitchChats,
    PromptTargets,
    Coordination,
    Names,
    AdvisorAndRewind,
    Commands,
    Shortcuts,
    Export,
    Find,
    Zoom,
    SideChat,
    Memory,
    Context,
    Files,
    Paths,
    ObjectDrop,
    Images,
    ArchivedChat,
    RemoveLocation,
    Editor,
    UnsavedFiles,
    SourceControl,
    ChangedFiles,
    NestedRepository,
    Source,
    Selection,
    ObjectApproval,
    ReplyVersions,
    Passage,
    Queue,
    Steering,
    Repeat
  };
  static void checkObjectDrop(QQuickWindow *window, WorkspaceClient &workspace,
                              QQmlEngine &engine, HarnessAppearance &appearance,
                              const QDir &root) {
    QList<QUrl> files;
    for (const auto *name : {"sample #1%.bin", "check.py", "notes.xyz"}) {
      QFile file(root.filePath(name));
      QVERIFY(file.open(QIODevice::WriteOnly));
      QVERIFY(file.write(files.isEmpty() ? QByteArray("A\0B", 3)
                                         : QByteArray("example\n")) > 0);
      files.append(QUrl::fromLocalFile(file.fileName()));
    }
    const auto find = [&](const char *id) {
      return visibleItem(window->contentItem(), id);
    };
    // The shared workspace fixture already contains two saved messages.
    // Start a fresh conversation so the welcome actions are visible.
    QVERIFY(workspace.createSession(workspace.activeId()));
    workspace.setDraft("Keep this draft");
    QTRY_VERIFY(find("welcomeCreate"));
    QVERIFY(waitForFrame(*window));
    const auto *button = find("welcomeCreate");
    const auto point = button->mapToScene(button->boundingRect().center());
    QMimeData mime;
    const auto enter = [&](Qt::DropActions actions) {
      QDragEnterEvent event(point, actions, &mime, Qt::LeftButton,
                            Qt::ShiftModifier);
      QCoreApplication::sendEvent(window, &event);
      if (!event.isAccepted())
        return Qt::IgnoreAction;
      QDragMoveEvent move(point, actions, &mime, Qt::LeftButton,
                          Qt::ShiftModifier);
      QCoreApplication::sendEvent(window, &move);
      return move.isAccepted() ? move.dropAction() : Qt::IgnoreAction;
    };
    const auto leave = [&] {
      QDragLeaveEvent event;
      QCoreApplication::sendEvent(window, &event);
    };
    const auto actions = Qt::CopyAction | Qt::MoveAction;
    const auto drop = [&] {
      QDropEvent event(point, actions, &mime, Qt::LeftButton,
                       Qt::ShiftModifier);
      QCoreApplication::sendEvent(window, &event);
      return event.isAccepted() ? event.dropAction() : Qt::IgnoreAction;
    };
    const auto objects = [&] {
      return workspace.activeProject().value("objects").toList();
    };

    // A real click still takes the picker path. Nothing may land behind it.
    QTest::mouseClick(window, Qt::LeftButton, {}, point.toPoint());
    QTRY_VERIFY(find("pickerEntries"));
    mime.setUrls(files);
    QCOMPARE(enter(actions), Qt::IgnoreAction);
    leave();
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!find("pickerEntries"));

    // Reject the whole offer, not just the bad member. No plain text,
    // implicit working directory or transfer that could delete its source.
    mime.clear();
    mime.setText(files.first().toString());
    QCOMPARE(enter(actions), Qt::IgnoreAction);
    leave();
    for (const auto &bad :
         {QUrl("https://example.invalid/file"),
          QUrl("file://example.invalid/share/file"), QUrl("file:relative.bin"),
          QUrl::fromLocalFile(root.path()),
          QUrl::fromLocalFile(root.filePath("missing"))}) {
      mime.setUrls({files.first(), bad});
      QCOMPARE(enter(actions), Qt::IgnoreAction);
      leave();
    }
    mime.setUrls(files);
    QCOMPARE(enter(Qt::MoveAction), Qt::IgnoreAction);
    leave();
    QCOMPARE(enter(Qt::LinkAction), Qt::LinkAction);
    QTRY_VERIFY(find("analysisObjectDropTarget"));
    leave();
    QVERIFY(!find("analysisObjectDropTarget"));
    QVERIFY(objects().isEmpty());

    // A drag identifies one project. Switching before release cannot
    // add objects to either project.
    const auto first = workspace.activeId();
    QCOMPARE(enter(actions), Qt::CopyAction);
    QVERIFY(workspace.createProject("Other", root.filePath("other")));
    QCOMPARE(drop(), Qt::IgnoreAction);
    QVERIFY(objects().isEmpty());
    QVERIFY(workspace.selectProject(first));
    QTRY_VERIFY(find("welcomeCreate"));
    const auto draft = workspace.draft();
    QCOMPARE(enter(actions), Qt::CopyAction);
    QTRY_VERIFY(find("analysisObjectDropTarget"));
    QVERIFY(find("analysisObjectDropTarget")
                ->property("text")
                .toString()
                .contains("Notes"));
    captureSheet(*window, engine, appearance, "object-drop");
    QVERIFY(objects().isEmpty());
    QCOMPARE(drop(), Qt::CopyAction);
    QVERIFY(!find("analysisObjectDropTarget"));
    QTRY_COMPARE(objects().size(), files.size());
    QStringList paths;
    for (const auto &item : objects())
      paths.append(item.toMap()["path"].toString());
    for (const auto &url : files) {
      QVERIFY(paths.contains(url.toLocalFile()));
      QVERIFY(QFile::exists(url.toLocalFile()));
    }
    QCOMPARE(workspace.draft(), draft);
    QVERIFY(workspace.draftContext().isEmpty());
    QVERIFY(!workspace.running() && workspace.messages().isEmpty());

    // A hidden inspector already has a model. Opening evidence for an
    // explicitly selected object must not reuse the first row of that model.
    const auto openEvidence = [&](const QString &object) {
      return QMetaObject::invokeMethod(
          window, "openSide", Q_ARG(QVariant, QStringLiteral("evidence")),
          Q_ARG(QVariant, object));
    };
    QString binary;
    for (const auto &item : objects())
      if (item.toMap()["path"] == files.first().toLocalFile())
        binary = item.toMap()["id"].toString();
    QVERIFY(!binary.isEmpty());
    QVERIFY(openEvidence(binary));
    QTRY_VERIFY(find("evidenceObjects"));
    auto *picker = find("evidenceObjects");
    QTRY_COMPARE(picker->property("currentValue").toString(), binary);
    QVERIFY(find("evidenceQuery"));
    QVERIFY(find("evidenceQuery")->setProperty("text", "main"));
    const auto nativeTab = window->property("sideIndex");

    // Dropping a new object selects it in the project, not in a user's
    // existing tab. The next explicit Evidence command targets the new one.
    QFile script(root.filePath("selected.js"));
    QVERIFY(script.open(QIODevice::WriteOnly));
    QVERIFY(script.write("function square(n) { return n * n; }\n") > 0);
    script.close();
    mime.setUrls({QUrl::fromLocalFile(script.fileName())});
    QCOMPARE(enter(actions), Qt::CopyAction);
    QCOMPARE(drop(), Qt::CopyAction);
    QTRY_COMPARE(objects().size(), files.size() + 1);
    QTRY_COMPARE(workspace.selectedObject()["name"].toString(), "selected.js");
    const auto selected = workspace.selectedObjectId();
    QCOMPARE(picker->property("currentValue").toString(), binary);
    QVERIFY(openEvidence(selected));
    QTRY_COMPARE(picker->property("currentValue").toString(), selected);
    QTRY_VERIFY(find("scriptFunction") && find("inspect_source") &&
                !find("evidenceQuery"));
    QVERIFY(find("scriptFunction")->setProperty("text", "2"));
    QVERIFY(find("scriptFilter") && find("scriptScope"));
    QVERIFY(find("scriptScope")->setProperty("currentIndex", 1));
    QVERIFY(find("scriptFilter")->setProperty("text", "square"));
    const auto scriptTab = window->property("sideIndex");
    QVERIFY(scriptTab != nativeTab);
    QVERIFY(QMetaObject::invokeMethod(window, "selectSide",
                                      Q_ARG(QVariant, nativeTab)));
    QTRY_COMPARE(picker->property("currentValue").toString(), binary);
    QTRY_VERIFY(find("evidenceQuery") && !find("inspect_source") &&
                !find("scriptFilter"));
    QCOMPARE(find("evidenceQuery")->property("text").toString(), "main");
    QVERIFY(QMetaObject::invokeMethod(window, "selectSide",
                                      Q_ARG(QVariant, scriptTab)));
    QTRY_COMPARE(picker->property("currentValue").toString(), selected);
    QTRY_VERIFY(find("inspect_source") && find("scriptFunction"));
    QCOMPARE(find("scriptFunction")->property("text").toString(), "2");
    QCOMPARE(find("scriptFilter")->property("text").toString(), "square");
    QCOMPARE(find("scriptScope")->property("currentValue").toString(),
             "source");
    find("scriptFunction")->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
    QTRY_VERIFY(find("scriptFilter")->hasActiveFocus());
    QCOMPARE(find("scriptFilter")->property("selectedText").toString(),
             "square");
    QCOMPARE(workspace.draft(), draft);
    QVERIFY(!workspace.running() && workspace.messages().isEmpty());

    QVERIFY(workspace.removeProject(root.filePath("other"), false));
    QVERIFY(workspace.removeProject(root.filePath("project"), false));
    QVERIFY(workspace.activeId().isEmpty());
    QCOMPARE(enter(actions), Qt::IgnoreAction);
    leave();
    QCOMPARE(window->property("noticeText").toString(),
             "Open or create a project first.");
    QVERIFY(workspace.projects().isEmpty());
  }

  static void checkComposerMouseSelection(QQuickWindow *window,
                                          WorkspaceClient &workspace) {
    for (auto *name : {"requestComposer", "sideChatComposer"}) {
      auto *editor = visibleItem(window->contentItem(), name);
      QVERIFY(editor);
      const bool side = editor->objectName() == "sideChatComposer";
      const QString draft = side ? "My side draft" : "My main draft";
      editor->setProperty("text", draft);
      QCoreApplication::processEvents();
      const auto drag = [&](QPoint from, QPoint to) {
        QTest::mousePress(window, Qt::LeftButton, {}, from);
        QTest::mouseMove(window, (from + to) / 2);
        QTest::mouseMove(window, to);
        QTest::mouseRelease(window, Qt::LeftButton, {}, to);
      };
      const auto selection = [&] {
        return editor->property("selectedText").toString();
      };
      drag(textPoint(editor, 3), textPoint(editor, 7));
      QCOMPARE(selection(), draft.mid(3, 4));
      if (side)
        workspace.sideChat()->draftChanged();
      else
        workspace.conversationChanged();
      QCOMPARE(selection(), draft.mid(3, 4));
      if (hasIsolatedClipboard()) {
        QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(QGuiApplication::clipboard()->text(), draft.mid(3, 4));
      }
      drag(textPoint(editor, draft.size()) + QPoint(40, 0),
           textPoint(editor, 0));
      QCOMPARE(selection(), draft);
      QCOMPARE(editor->property("text").toString(), draft);
      editor->setProperty("text", draft + "\nSecond line");
      QCoreApplication::processEvents();
      drag(textPoint(editor, 3), textPoint(editor, draft.size() + 7));
      QCOMPARE(editor->property("selectionStart").toInt(), 3);
      QCOMPARE(editor->property("selectionEnd").toInt(), draft.size() + 7);

      // The rail used to reserve a fixed box and show the bottom of
      // another line above a long draft. Grow by lines, then scroll.
      auto *paper = editor->property("commandAnchor").value<QQuickItem *>();
      QVERIFY(paper);
      const auto height = paper->height();
      const auto pitch = editor->property("contentHeight").toReal() / 2;
      editor->setProperty("text", draft + "\nTwo\nThree\nFour");
      QTRY_COMPARE(editor->property("lineCount").toInt(), 4);
      QTRY_VERIFY(paper->height() >= height + 2 * pitch - 2);
      const auto four = paper->height();
      editor->setProperty("text", (draft + "\n").repeated(11) + draft);
      editor->setProperty("cursorPosition", editor->property("length"));
      QTRY_COMPARE(editor->property("lineCount").toInt(), 12);
      const auto last = [&] {
        return paper
            ->mapFromScene(
                textPoint(editor, editor->property("length").toInt()))
            .y();
      };
      QTRY_VERIFY(last() > 0 && last() < paper->height());
      if (side)
        QTRY_COMPARE(paper->height(), four);
      editor->setProperty("text", QString());
      QTRY_VERIFY(paper->height() <= height + 2);
    }
  }

  static void checkCommandRepeat(QQuickWindow *window,
                                 WorkspaceClient &workspace) {
    for (auto *name : {"requestComposer", "sideChatComposer"}) {
      auto *editor = visibleItem(window->contentItem(), name);
      QVERIFY(editor);
      editor->forceActiveFocus();
      QTRY_VERIFY(editor->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_Slash);
      auto *menu = editor->findChild<QObject *>("commandMenu");
      QVERIFY(menu);
      QTRY_VERIFY(menu->property("opened").toBool());
      auto *rows = menu->property("contentItem").value<QQuickItem *>();
      QVERIFY(rows);
      const int count = rows->property("count").toInt();
      QVERIFY(count > 1);
      const bool side = editor->objectName() == "sideChatComposer";
      if (!side) {
        // Hold and drag the thumb past the bottom of the popup.
        auto *bar = QQmlExpression(qmlContext(rows), rows, "ScrollBar.vertical")
                        .evaluate()
                        .value<QQuickItem *>();
        QVERIFY(bar);
        QTRY_VERIFY(bar->height() > 0 && bar->property("size").toReal() < 1);
        const auto p = bar->mapToScene({bar->width() / 2, 10}).toPoint();
        QTest::mousePress(window, Qt::LeftButton, {}, p);
        for (int dy = 5; dy < bar->height(); dy += 10) {
          QTest::mouseMove(window, p + QPoint(0, dy));
          QVERIFY(menu->property("opened").toBool());
        }
        QTest::mouseRelease(window, Qt::LeftButton, {},
                            p + QPoint(0, bar->height()));
        QVERIFY(menu->property("opened").toBool());
        QVERIFY(rows->property("contentY").toReal() > 0);
      }
      const auto preedit = [&] {
        QInputMethodEvent composing("mo", {});
        QCoreApplication::sendEvent(editor, &composing);
        QVERIFY(!menu->property("visible").toBool());
        QInputMethodEvent finished;
        QCoreApplication::sendEvent(editor, &finished);
      };
      QTest::keyPress(window, Qt::Key_Down);
      for (int i = 2; i < count * 5; ++i) {
        if (side)
          workspace.sideChat()->runChanged();
        else
          workspace.runChanged();
        if (i == count + 2)
          preedit();
        if (i == count * 2) {
          // The edit menu borrows focus, but doesn't dismiss the picker.
          auto *edit =
              QQmlExpression(qmlContext(editor), editor, "ContextMenu.menu")
                  .evaluate()
                  .value<QObject *>();
          QVERIFY(edit);
          QVERIFY(QMetaObject::invokeMethod(edit, "open"));
          QVERIFY(!menu->property("visible").toBool());
          QVERIFY(QMetaObject::invokeMethod(edit, "close"));
          QTRY_VERIFY(editor->hasActiveFocus());
        }
        QKeyEvent repeat(QEvent::KeyPress, Qt::Key_Down, Qt::KeypadModifier, {},
                         true);
        QCoreApplication::sendEvent(window, &repeat);
        QCoreApplication::processEvents();
        QVERIFY(menu->property("opened").toBool());
        QCOMPARE(rows->property("currentIndex").toInt(), i % count);
      }
      QTest::keyRelease(window, Qt::Key_Down);
      QCOMPARE(editor->property("text").toString(), "/");
      QVERIFY(menu->property("opened").toBool());
      QTest::keyClick(window, Qt::Key_Escape);
      preedit();
      editor->setFocus(false);
      editor->forceActiveFocus();
      QVERIFY(!menu->property("visible").toBool());
      QTest::keyClick(window, Qt::Key_M);
      QTRY_VERIFY(menu->property("opened").toBool());
      auto *other = visibleItem(window->contentItem(),
                                side ? "requestComposer" : "sideChatComposer");
      QVERIFY(other);
      QTest::mouseClick(window, Qt::LeftButton, {}, textPoint(other, 0));
      QVERIFY(!menu->property("visible").toBool());
      editor->forceActiveFocus();
      QVERIFY(!menu->property("visible").toBool());
    }
  }

  static void checkCommandSelection(QQuickWindow *window, QQmlEngine &engine,
                                    WorkspaceClient &workspace,
                                    const HarnessAppearance &appearance) {
    const auto *theme =
        engine.singletonInstance<QObject *>("NeverD.Harness", "Theme");
    QVERIFY(theme);
    const auto mark = [&](const char *role, bool selected = true) {
      return appearance.highContrast()
                 ? theme->property(selected ? "pickerTitle" : "menuText")
                       .value<QColor>()
                 : appearance.chromeColor(role, appearance.themeMode());
    };
    const auto captures = qEnvironmentVariable("NEVERD_HARNESS_UI_CAPTURES");
    QTest::mouseMove(window, {1, 1});
    for (auto *name : {"requestComposer", "sideChatComposer"}) {
      auto *editor = visibleItem(window->contentItem(), name);
      QVERIFY(editor);
      editor->forceActiveFocus();
      QTRY_VERIFY(editor->hasActiveFocus());
      QSignalSpy sends(editor, SIGNAL(submitRequested()));
      const auto key = [&](Qt::Key k) { QTest::keyClick(window, k); };
      key(Qt::Key_Slash);
      auto *menu = editor->findChild<QObject *>("commandMenu");
      QVERIFY(menu);
      QTRY_VERIFY(menu->property("opened").toBool());
      auto *rows = menu->property("contentItem").value<QQuickItem *>();
      QVERIFY(rows);
      const auto index = [&] { return rows->property("currentIndex").toInt(); };
      const auto offset = [&] { return rows->property("contentY").toReal(); };
      const bool side = editor->objectName() == "sideChatComposer";
      if (!captures.isEmpty()) {
        QVERIFY(waitForFrame(*window));
        const auto prefix = side ? "/side-slash-" : "/slash-";
        QVERIFY(window->grabWindow().save(captures + prefix +
                                          QTest::currentDataTag() + ".png"));
      }
      const auto currentGlyph = [&]() -> QQuickItem * {
        auto *row = rows->property("currentItem").value<QQuickItem *>();
        auto *body =
            row ? row->property("contentItem").value<QQuickItem *>() : nullptr;
        return body ? body->childItems().value(0) : nullptr;
      };
      QPointer<QQuickItem> first = currentGlyph();
      QVERIFY(first);
      QCOMPARE(first->property("paint").value<QColor>(),
               mark("IconNavigation"));
      // 'running' also notifies for progress and usage, between key presses.
      const auto progress = [&] {
        if (side)
          workspace.sideChat()->runChanged();
        else
          workspace.runChanged();
      };
      const auto target =
          side ? QStringLiteral("/prompts") : QStringLiteral("/progress");
      const int last = rows->property("count").toInt() - 1;
      for (int i = 1; i <= last; ++i) {
        key(Qt::Key_Down);
        QCOMPARE(index(), i);
        if (i == 1) {
          // Keep landmarks stable while the keyboard moves the highlight.
          QVERIFY(first);
          QCOMPARE(first->property("paint").value<QColor>(),
                   mark("IconNavigation", false));
          QVERIFY(currentGlyph());
          QCOMPARE(currentGlyph()->property("paint").value<QColor>(),
                   mark(side ? "RowIconLibrary" : "IconSettings"));
        }
        if (i == 2) {
          QVERIFY(currentGlyph());
          QCOMPARE(currentGlyph()->property("name").toString(),
                   side ? "edit" : "dashboard");
          QCOMPARE(currentGlyph()->property("paint"),
                   theme->property("pickerTitle"));
        }
        if (!side && i == 3) {
          QVERIFY(currentGlyph());
          QCOMPARE(currentGlyph()->property("paint").value<QColor>(),
                   mark("RowIconSearch"));
        }
        progress();
        QCOMPARE(index(), i);
        auto *row = rows->property("currentItem").value<QQuickItem *>();
        QVERIFY(row);
        if (row->property("text").toString().startsWith(target + " "))
          break;
      }
      if (!side)
        QTRY_VERIFY(offset() > 0);
      const auto y = offset();
      const auto popupY = menu->property("y");
      progress();
      QCOMPARE(offset(), y);
      QCOMPARE(menu->property("y"), popupY);
      auto *item = rows->property("currentItem").value<QQuickItem *>();
      QVERIFY(item);
      QVERIFY(item->y() >= y &&
              item->y() + item->height() <= y + rows->height());
      QCOMPARE(editor->property("text").toString(), "/");
      QVERIFY(editor->hasActiveFocus());
      key(Qt::Key_Tab);
      QCOMPARE(editor->property("text").toString(),
               side ? "/prompts " : "/progress");
      key(Qt::Key_Escape);
      QVERIFY(!menu->property("visible").toBool());
      // Switching conversations is not rewinding the current one. The
      // actions must also be distinct when all icons use the same ink.
      editor->setProperty("text", side ? "/history" : "/resume");
      QTRY_VERIFY(menu->property("opened").toBool() && currentGlyph());
      QCOMPARE(currentGlyph()->property("name").toString(), "chats");
      QCOMPARE(currentGlyph()->property("paint").value<QColor>(),
               mark("RowIconList"));
      editor->setProperty("text", "/rewind");
      QTRY_VERIFY(currentGlyph());
      QCOMPARE(currentGlyph()->property("name").toString(), "clock");
      editor->setProperty("text", "/");
      QTRY_VERIFY(menu->property("opened").toBool());
      QCOMPARE(index(), 0);
      key(Qt::Key_Up);
      QCOMPARE(index(), last);
      key(Qt::Key_Down);
      QCOMPARE(index(), 0);
      key(Qt::Key_PageDown);
      QVERIFY(index() > 1);
      key(Qt::Key_PageUp);
      QCOMPARE(index(), 0);
      key(Qt::Key_Escape);
      QCOMPARE(sends.count(), 0);
      QCOMPARE(editor->property("text").toString(), "/");
      // Escape leaves the trigger in the draft. Typing it again, with
      // or without selecting the old slash, must start a fresh menu.
      key(Qt::Key_Slash);
      QTRY_VERIFY(menu->property("opened").toBool());
      QCOMPARE(editor->property("text").toString(), "/");
      key(Qt::Key_Down);
      auto *other = visibleItem(window->contentItem(),
                                side ? "requestComposer" : "sideChatComposer");
      QVERIFY(other);
      QTest::mouseClick(window, Qt::LeftButton, {}, textPoint(other, 0));
      QTRY_VERIFY(!menu->property("visible").toBool());
      editor->forceActiveFocus();
      QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
      QCOMPARE(editor->property("selectedText").toString(), "/");
      key(Qt::Key_Slash);
      QTRY_VERIFY(menu->property("opened").toBool());
      QCOMPARE(index(), 0);
      QCOMPARE(editor->property("text").toString(), "/");
      // A second slash without a dismissal is a literal network path.
      key(Qt::Key_Slash);
      QCOMPARE(editor->property("text").toString(), "//");
      QVERIFY(!menu->property("visible").toBool());
      key(Qt::Key_Backspace);
      QTRY_VERIFY(menu->property("opened").toBool());
      key(Qt::Key_Escape);
      QInputMethodEvent input;
      input.setCommitString("／");
      QCoreApplication::sendEvent(editor, &input);
      QTRY_VERIFY(menu->property("opened").toBool());
      QCOMPARE(index(), 0);
      QCOMPARE(editor->property("text").toString(), "/");
      key(Qt::Key_Escape);

      editor->setProperty("text", "draft");
      QTest::keyClick(window, Qt::Key_P,
                      Qt::ControlModifier | Qt::ShiftModifier);
      auto *query = visibleItem(window->contentItem(), "commandQuery");
      QVERIFY(query);
      QTRY_VERIFY(query->hasActiveFocus());
      // Explicit command search shares the delegate, not the slash accents.
      QTRY_VERIFY(currentGlyph());
      QCOMPARE(currentGlyph()->property("name").toString(), "plus");
      QCOMPARE(currentGlyph()->property("paint"),
               theme->property("pickerTitle"));
      query->setProperty("text", target.mid(1));
      progress();
      key(Qt::Key_Tab);
      QCOMPARE(query->property("text").toString(),
               side ? "/prompts " : "/progress");
      key(Qt::Key_Escape);
      QTRY_VERIFY(editor->hasActiveFocus());
      QCOMPARE(editor->property("text").toString(), "draft");
      QCOMPARE(sends.count(), 0);
    }
  }

  static void checkSourceNavigation(QQuickWindow *window,
                                    WorkspaceClient &workspace,
                                    const QString &project) {
    const auto find = [&](const char *name) {
      return visibleItem(window->contentItem(), name);
    };
    auto *editor = find("requestComposer");
    auto *side = find("sideChatComposer");
    QVERIFY(editor && side);
    editor->setProperty("text", "Main notes");
    side->setProperty("text", "Side notes");
    editor->forceActiveFocus();

    const QDir root(project);
    QVERIFY(root.mkdir("notes"));
    const auto write = [&](const QString &name, const QByteArray &text) {
      QFile file(root.filePath(name));
      return file.open(QIODevice::WriteOnly) && file.write(text) == text.size();
    };
    const QByteArray chapter = "title = '春 🌱'\n\n";
    const QByteArray wide = "# " + QByteArray("pages ").repeated(48) + "finish";
    const QByteArray page = chapter + wide + "\n";
    const auto text = page.repeated(40);
    auto crlf = text;
    QVERIFY(write("notes/book.py", crlf.replace("\n", "\r\n")));
    QVERIFY(write("book.py", "different"));
    QVERIFY(write("notes/intro.md", "**Start**\n\n# Reading\n"));
    workspace.toggleDirectory(root.filePath("notes"));
    workspace.previewFile(root.filePath("notes/book.py"));
    QTRY_VERIFY(find("previewDocument") &&
                find("previewDocument")->hasActiveFocus());
    auto *body = find("previewDocument");
    auto *pane = body->property("viewport").value<QQuickItem *>();
    QVERIFY(pane);
    const auto doc = QString::fromUtf8(text);
    QTRY_COMPARE(body->property("length").toInt(), doc.size());
    QTRY_COMPARE(pane->property("contentHeight").toReal(), body->height());
    QCOMPARE(body->property("cursorPosition").toInt(), 0);
    const auto top = [&] { return pane->property("contentY").toReal(); };
    const auto left = [&] { return pane->property("contentX").toReal(); };
    const auto at = [&](int pos) {
      const auto p = pane->mapFromScene(textPoint(body, pos));
      return pane->contains(p) &&
             p.x() >= body->property("leftPadding").toReal() - 1;
    };
    const auto middle = QString::fromUtf8(page).size() * 20;
    const auto command = Qt::ControlModifier;
    const auto jump = [&](const QString &line) {
      QTest::keyClick(window, Qt::Key_L, command);
      QTRY_VERIFY(find("sourceLineInput") &&
                  find("sourceLineInput")->hasActiveFocus());
      find("sourceLineInput")->setProperty("text", line);
    };
    // Live preview never changes a backwards selection. Invalid input and
    // Escape restore both axes rather than silently clamping to another line.
    QVERIFY(QMetaObject::invokeMethod(body, "select", Q_ARG(int, 5),
                                      Q_ARG(int, 0)));
    pane->setProperty("contentY", 35);
    jump("61");
    QTRY_VERIFY(at(middle));
    auto *field = find("sourceLineInput");
    QVERIFY(field);
    for (const auto &bad :
         {"0", "122", "1.5", "-1", "2-1", "1e2", "61:", "61:0", "62:2",
          "61:5:2", "61-63:4", "61:4294967297"}) {
      field->setProperty("text", bad);
      QTest::keyClick(window, Qt::Key_Return);
      QVERIFY(field->hasActiveFocus());
      QTRY_COMPARE(top(), 35);
    }
    field->setProperty("text", "121");
    QTRY_VERIFY(at(doc.size()));
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(body->hasActiveFocus());
    QCOMPARE(body->property("selectedText").toString(), "title");
    QCOMPARE(body->property("cursorPosition").toInt(), 0);
    QCOMPARE(top(), 35);

    // Logical lines, including blank ones, survive wrapping and UTF-16.
    jump("62");
    QTest::keyClick(window, Qt::Key_Return);
    QTRY_VERIFY(body->hasActiveFocus());
    QCOMPARE(body->property("cursorPosition").toInt(),
             doc.indexOf("\n\n", middle) + 1);
    QTRY_VERIFY(at(middle));
    QVERIFY(find("sourceLineButton"));
    QVERIFY(QMetaObject::invokeMethod(find("sourceLineButton"), "click"));
    QTRY_VERIFY(find("sourceLineInput"));
    find("sourceLineInput")->setProperty("text", "61-63");
    QTest::keyClick(window, Qt::Key_Return);
    QTRY_VERIFY(body->hasActiveFocus());
    const auto begin = body->property("selectionStart").toInt();
    const auto end = body->property("selectionEnd").toInt();
    QCOMPARE(begin, middle);
    QCOMPARE(doc.mid(begin, end - begin), QString::fromUtf8(page.chopped(1)));
    if (hasIsolatedClipboard()) {
      QTest::keyClick(window, Qt::Key_C, command | Qt::ShiftModifier);
      QTRY_COMPARE(QGuiApplication::clipboard()->text(), "notes/book.py:61-63");
      QTest::keyClick(window, Qt::Key_C, command);
      QCOMPARE(QGuiApplication::clipboard()->text(),
               QString::fromUtf8(page.chopped(1)));
    }
    QVERIFY(workspace.draftContext().isEmpty());
    // Merely opening Go to Line must not move the selected range.
    const auto original = top();
#ifdef Q_OS_MACOS
    constexpr auto control = Qt::MetaModifier;
#else
    constexpr auto control = Qt::ControlModifier;
#endif
    QTest::keyClick(window, Qt::Key_G, control);
    QTRY_VERIFY(find("sourceLineInput") &&
                find("sourceLineInput")->hasActiveFocus());
    QCOMPARE(top(), original);
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(body->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Z, Qt::AltModifier);
    QTRY_VERIFY(pane->property("contentWidth").toReal() > pane->width() * 2);
    QTRY_VERIFY(at(middle));
    QCOMPARE(body->property("selectionStart").toInt(), begin);
    QCOMPARE(body->property("selectionEnd").toInt(), end);

    auto *gutter = find("sourceGutter");
    QVERIFY(gutter);
    const auto gutterX = [&] {
      return gutter->mapToScene(gutter->boundingRect().center()).x();
    };
    const auto x = gutterX();
    const auto point =
        pane->mapToScene(pane->boundingRect().center()).toPoint();
    const auto wheel = [&](QPoint pixels,
                           Qt::KeyboardModifiers modifiers = {}) {
      QWheelEvent event(point, window->mapToGlobal(point), pixels, {},
                        Qt::NoButton, modifiers, Qt::ScrollUpdate, false);
      QCoreApplication::sendEvent(window, &event);
    };
    const auto arrival = top();
    wheel({-36, 0});
    QTRY_COMPARE(left(), 36);
    wheel({0, -44}, Qt::ShiftModifier);
    QTRY_COMPARE(left(), 80);
    QCOMPARE(top(), arrival);
    wheel({0, -12});
    QTRY_COMPARE(top(), arrival + 12);
    QCOMPARE(left(), 80);
    wheel({0, 12});
    QTRY_COMPARE(top(), arrival);
    QTRY_COMPARE(gutterX(), x);
    QTest::mouseClick(window, Qt::LeftButton, {},
                      QPoint(qRound(x), textPoint(body, middle).y()));
    QTRY_COMPARE(body->property("selectedText").toString(), "title = '春 🌱'");
    QVERIFY(find("attachSourceSelection"));
    QVERIFY(QMetaObject::invokeMethod(find("attachSourceSelection"), "click"));
    QTRY_COMPARE(workspace.draftContext().size(), 1);
    const auto reference = workspace.draftContext().first().toMap();
    QCOMPARE(reference["title"].toString(), "notes/book.py:61");
    QCOMPARE(reference["text"].toString(), "title = '春 🌱'");
    workspace.removeContext(0);

    // The part of a long line beyond the initial item width is still a
    // text editor: dragging across it must select text, not pan the pane.
    QVERIFY(QMetaObject::invokeMethod(body, "deselect"));
    const auto tail = doc.indexOf("finish", middle);
    pane->setProperty("contentX",
                      pane->property("contentWidth").toReal() - pane->width());
    QTRY_VERIFY(at(tail));
    const auto from = textPoint(body, tail - 6);
    const auto to = textPoint(body, tail + 6);
    QTest::mousePress(window, Qt::LeftButton, {}, from);
    QTest::mouseMove(window, (from + to) / 2);
    QTest::mouseMove(window, to);
    QTest::mouseRelease(window, Qt::LeftButton, {}, to);
    QTRY_COMPARE(body->property("selectedText").toString(), "pages finish");
    pane->setProperty("contentX", 80);

    // A match to the right of the viewport must scroll into view without
    // moving the gutter. Next match retains its usual shortcut inside Find.
    QVERIFY(QMetaObject::invokeMethod(body, "deselect"));
    body->forceActiveFocus();
    const auto before = top();
    QTest::keyClick(window, Qt::Key_F, command);
    QTRY_VERIFY(find("findInFile"));
    find("findInFile")->setProperty("text", "finish");
    QTRY_VERIFY(at(doc.indexOf("finish")));
    QCOMPARE(gutterX(), x);
    QTest::keyClick(window, Qt::Key_G, command);
    QTRY_VERIFY(at(doc.indexOf("finish", doc.indexOf("finish") + 1)));
    QVERIFY(!find("sourceLineInput"));
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_COMPARE(top(), before);
    QCOMPARE(left(), 80);
    jump("1");
    QTRY_COMPARE(left(), 0);
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_COMPARE(left(), 80);
    QVERIFY(find("wrapSource"));
    QVERIFY(QMetaObject::invokeMethod(find("wrapSource"), "click"));
    QTRY_COMPARE(left(), 0);
    QTRY_COMPARE(pane->property("contentWidth").toReal(), pane->width());
    QTRY_COMPARE(pane->property("contentHeight").toReal(), body->height());
    QTRY_VERIFY(at(middle));
    QTest::keyClick(window, Qt::Key_E, command | Qt::ShiftModifier);
    QTRY_VERIFY(find("projectFileTree"));
    QTest::keyClick(window, Qt::Key_E, command | Qt::ShiftModifier);
    QTRY_VERIFY(!find("projectFileTree"));
    QTRY_VERIFY(body->hasActiveFocus());

    // Pasting a copied location only opens a listed file on confirmation.
    const auto open = [&](const QString &location) {
      QTest::keyClick(window, Qt::Key_P, command);
      QTRY_VERIFY(find("projectFileQuery"));
      const auto path = workspace.previewPath();
      find("projectFileQuery")->setProperty("text", location);
      QTRY_COMPARE(find("projectFileResults")->property("count").toInt(), 1);
      QCOMPARE(workspace.previewPath(), path);
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(!find("projectFileQuery"));
    };
    // Columns are one-based document positions, not bytes or wrap rows.
    open("notes/book.py:61:13");
    QTRY_COMPARE(body->property("cursorPosition").toInt(),
                 doc.indexOf(QString::fromUtf8("🌱"), middle));
    QTRY_VERIFY(at(middle + 11));
    // A file picker can close before the file pane has finished resizing.
    // Follow the logical destination across rewrap, but not after scrolling.
    const auto wideWindow = window->size();
    window->resize(900, wideWindow.height());
    QTRY_VERIFY(pane->width() < 900);
    QTRY_VERIFY(at(middle + 11));
    window->resize(wideWindow);
    QTRY_VERIFY(pane->width() >= 900);
    QTRY_VERIFY(at(middle + 11));
    pane->setProperty("contentY", 0);
    window->resize(900, wideWindow.height());
    QTRY_VERIFY(pane->width() < 900);
    QTRY_VERIFY(at(0));
    window->resize(wideWindow);
    QTRY_VERIFY(pane->width() >= 900);
    QVERIFY(!at(middle + 11));
    open("notes/book.py:122");
    QTRY_VERIFY(find("sourceLineInput") &&
                find("sourceLineInput")->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(body->hasActiveFocus());
    open("notes/intro.md:3");
    QTRY_COMPARE(body->property("cursorPosition").toInt(), 11);
    QVERIFY(find("sourceGutter"));
    open("notes/book.py:61-63");
    QTRY_COMPARE(body->property("selectionStart").toInt(), middle);
    QCOMPARE(body->property("selectionEnd").toInt(), end);
    QTRY_VERIFY(at(middle));
    open("notes/book.py:121");
    QTRY_COMPARE(body->property("cursorPosition").toInt(), doc.size());
    QTRY_VERIFY(at(doc.size()));
    jump("31");
    workspace.previewFile(root.filePath("notes/intro.md"));
    QTRY_VERIFY(!find("sourceLineInput") && !find("sourceGutter"));
    QVERIFY(!find("wrapSource"));
    QTest::keyClick(window, Qt::Key_L, command);
    QVERIFY(!find("sourceLineInput"));
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(editor->hasActiveFocus());
    QCOMPARE(editor->property("text").toString(), "Main notes");
    QCOMPARE(side->property("text").toString(), "Side notes");
    QVERIFY(workspace.draftContext().isEmpty());
  }

  static void checkProjectFiles(QQuickWindow *window,
                                HarnessAppearance &appearance,
                                WorkspaceClient &workspace,
                                const QString &project) {
    const auto find = [&](const char *name) {
      return visibleItem(window->contentItem(), name);
    };
    auto *composer = find("requestComposer");
    QVERIFY(composer);
    composer->setProperty("text", "Unsent draft");
    composer->forceActiveFocus();
    auto *side = find("sideChatComposer");
    QVERIFY(side);
    side->setProperty("text", "Side draft");
    const QDir root(project);
    QVERIFY(root.mkdir("notes"));
    const QByteArray text = QByteArray("# Reading\n\n") +
                            QByteArray("New paragraph.\n\n").repeated(100) +
                            "**A.b** lower a.b and axb\n";
    const auto write = [](const QString &path, const QByteArray &contents) {
      QFile f(path);
      return f.open(QIODevice::WriteOnly) &&
             f.write(contents) == contents.size();
    };
    QVERIFY(write(root.filePath("chapter.md"), "Root chapter"));
    QVERIFY(write(root.filePath("notes/chapter.md"), text));
    workspace.toggleDirectory(root.filePath("notes"));

    QTest::keyClick(window, Qt::Key_P, Qt::ControlModifier);
    QTRY_VERIFY(find("projectFileQuery") &&
                find("projectFileQuery")->hasActiveFocus());
    auto *filter = find("projectFileQuery");
    auto *rows = find("projectFileResults");
    QVERIFY(rows);
    filter->setProperty("text", "CHAPTER");
    QTRY_COMPARE(rows->property("count").toInt(), 2);
    QTest::keyClick(window, Qt::Key_Down);
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(composer->hasActiveFocus());
    QVERIFY(workspace.previewTitle().isEmpty());
    QTest::keyClick(window, Qt::Key_P, Qt::ControlModifier);
    QTRY_VERIFY(find("projectFileQuery") &&
                find("projectFileQuery")->hasActiveFocus());
    filter->setProperty("text", "notes chap");
    QTRY_COMPARE(rows->property("count").toInt(), 1);
    QTest::keyClick(window, Qt::Key_Return);
    QTRY_COMPARE(workspace.previewText().toUtf8(), text);
    QTRY_VERIFY(find("previewDocument") && find("previewLocation"));
    QCOMPARE(find("previewLocation")->property("text").toString(),
             "notes/chapter.md");
    auto *body = find("previewDocument");
    QTRY_VERIFY(body->hasActiveFocus());
    auto *pane = body->property("viewport").value<QObject *>();
    QVERIFY(pane);
    QTRY_VERIFY(pane->property("contentHeight").toReal() > window->height());
    pane->setProperty("contentY", 180);
    const auto departure = pane->property("contentY").toReal();
    QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
    QTRY_VERIFY(find("findInFile") && find("findInFile")->hasActiveFocus());
    auto *search = find("findInFile");
    search->setProperty("text", "a.b");
    QTRY_COMPARE(body->property("selectedText").toString(), "A.b");
    QTRY_VERIFY(pane->property("contentY").toReal() > window->height());
    QTest::keyClick(window, Qt::Key_Return);
    QTRY_COMPARE(body->property("selectedText").toString(), "a.b");
    QTest::keyClick(window, Qt::Key_F3);
    QTRY_COMPARE(body->property("selectedText").toString(), "A.b");
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!find("findInFile"));
    QTRY_COMPARE(pane->property("contentY").toReal(), departure);
    QCOMPARE(workspace.previewTitle(), "chapter.md");
    // Same basename, different contents. Never search or copy the old text.
    QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
    QTRY_VERIFY(find("findInFile"));
    workspace.previewFile(root.filePath("chapter.md"));
    QTRY_VERIFY(!find("findInFile"));
    QCOMPARE(workspace.previewText(), "Root chapter");
    QCOMPARE(find("previewLocation")->property("text").toString(),
             "chapter.md");
    QTRY_COMPARE(pane->property("contentY").toReal(), 0);
    // The directory is listed first. Reopening the picker on the root
    // file must not highlight the other chapter.md in that directory.
    QTRY_VERIFY(body->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_P, Qt::ControlModifier);
    QTRY_VERIFY(find("projectFileQuery"));
    QTRY_COMPARE(rows->property("count").toInt(), 2);
    QTRY_COMPARE(rows->property("currentIndex").toInt(), 1);
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(body->hasActiveFocus());
    QVERIFY(find("copyPreview"));
    QVERIFY(QMetaObject::invokeMethod(find("copyPreview"), "click"));
    QCOMPARE(QGuiApplication::clipboard()->text(), "Root chapter");
    QTRY_VERIFY(body->hasActiveFocus());

    // A source file is one selectable text document, not HTML or a
    // Markdown fence. Quoted comment markers are part of the string.
    const QByteArray python =
        "\"\"\"Reading list\n# chapter one\n\"\"\"\n"
        "def pages(count):\n    return count + 0x20  # total\n";
    QVERIFY(write(root.filePath("reading.py"), python));
    workspace.previewFile(root.filePath("reading.py"));
    QTRY_COMPARE(workspace.previewTitle(), "reading.py");
    auto *renderer = body->findChild<MarkdownDocument *>();
    QVERIFY(renderer);
    const auto &document = renderer->textDocument();
    QTRY_COMPARE(document.toPlainText().toUtf8(), python);
    const auto colorOf = [&](const char *part) {
      return document.find(part).charFormat().foreground().color();
    };
    QCOMPARE(colorOf("Reading list"), colorOf("# chapter"));
    QVERIFY(colorOf("return") != colorOf("0x20"));
    QVERIFY(colorOf("0x20") != colorOf("# total"));
    QVERIFY(colorOf("# chapter") != colorOf("# total"));
    QVERIFY(QMetaObject::invokeMethod(find("copyPreview"), "click"));
    QCOMPARE(QGuiApplication::clipboard()->text().toUtf8(), python);
    QTRY_VERIFY(body->hasActiveFocus());
    QVERIFY(find("sourceGutter"));
    auto *gutter = find("sourceGutter");
    QTRY_COMPARE(gutter->property("count").toInt(), 6);
    QTRY_VERIFY(gutter->width() > 0);
    const auto clickNumber = [&](int position,
                                 Qt::KeyboardModifiers modifiers) {
      // The document count precedes the viewport's deferred label layout.
      // Wait for the intended line at the actual hit point, not a child count.
      QPoint point;
      const auto lineAtClick = [&] {
        const auto x = gutter->mapToScene(gutter->boundingRect().center()).x();
        point = QPoint(qRound(x), textPoint(body, position).y());
        const auto local = gutter->mapFromScene(point);
        const auto *label = gutter->childAt(local.x(), local.y());
        return label ? label->property("text").toInt() : 0;
      };
      QTRY_COMPARE(lineAtClick(), renderer->sourceLineNumber(position));
      QTest::mouseClick(window, Qt::LeftButton, modifiers, point);
    };
    clickNumber(python.indexOf("return"), {});
    QTRY_COMPARE(body->property("selectedText").toString(),
                 "    return count + 0x20  # total");
    QVERIFY(body->hasActiveFocus());
    clickNumber(python.indexOf("def"), Qt::ShiftModifier);
    QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier);
    QCOMPARE(QGuiApplication::clipboard()->text(),
             "def pages(count):\n    return count + 0x20  # total");
    QVERIFY(workspace.draftContext().isEmpty());
    auto *language = find("previewLanguage");
    QVERIFY(language);
    QCOMPARE(language->property("glyph").toString(), "_python");
    QCOMPARE(body->property("sourceLanguage").toString(), "python");
    QVERIFY(QMetaObject::invokeMethod(language, "click"));
    QTRY_VERIFY(find("languageModeFilter") &&
                find("languageModeFilter")->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(body->hasActiveFocus());
    QCOMPARE(workspace.previewTitle(), "reading.py");

    // The scroll range must grow even when a short file was already
    // open. Changing the mode must not drop a selection or move the reader.
    const auto longText = python.repeated(70);
    QVERIFY(write(root.filePath("long.custom"), longText));
    workspace.previewFile(root.filePath("long.custom"));
    QTRY_COMPARE(document.toPlainText().toUtf8(), longText);
    QTRY_VERIFY(pane->property("contentHeight").toReal() > window->height());
    const int pos = longText.indexOf("pages", longText.size() / 2);
    QVERIFY(QMetaObject::invokeMethod(body, "select", Q_ARG(int, pos + 5),
                                      Q_ARG(int, pos)));
    pane->setProperty("contentY",
                      qRound(pane->property("contentHeight").toReal() * 0.60));
    const auto readingPosition = pane->property("contentY").toReal();
    const auto choose = [&](const char *query, const char *mode) {
      QVERIFY(QMetaObject::invokeMethod(language, "click"));
      QTRY_VERIFY(find("languageModeFilter") &&
                  find("languageModeFilter")->hasActiveFocus());
      find("languageModeFilter")->setProperty("text", query);
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(body->hasActiveFocus());
      QTRY_COMPARE(body->property("sourceLanguage").toString(), mode);
      QTRY_COMPARE(body->property("selectedText").toString(), "pages");
      QCOMPARE(body->property("cursorPosition").toInt(), pos);
      QCOMPARE(pane->property("contentY").toReal(), readingPosition);
    };
    choose("plain", "plain");
    QTRY_COMPARE(colorOf("return"), colorOf("0x20"));
    choose(".pyw", "python");
    QTRY_VERIFY(colorOf("return") != colorOf("0x20"));
    QCOMPARE(pane->property("contentY").toReal(), readingPosition);
    QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier);
    QCOMPARE(QGuiApplication::clipboard()->text(), "pages");
    const auto previousInk = colorOf("0x20");
    auto prefs = appearance.preferences();
    prefs["theme"] = appearance.light() ? "dark" : "light";
    QVERIFY(appearance.save(prefs).isEmpty());
    QTRY_VERIFY(colorOf("0x20") != previousInk);
    QCOMPARE(body->property("selectedText").toString(), "pages");
    QCOMPARE(body->property("cursorPosition").toInt(), pos);
    QCOMPARE(pane->property("contentY").toReal(), readingPosition);
    choose("auto", "python");
    QTRY_VERIFY(body->property("overrideId").toString().isEmpty());
    choose(".cpp", "cpp");
    // The override is scoped to the open file, even with identical text.
    QVERIFY(write(root.filePath("other.txt"), longText));
    workspace.previewFile(root.filePath("other.txt"));
    QTRY_COMPARE(workspace.previewTitle(), "other.txt");
    QTRY_VERIFY(body->property("overrideId").toString().isEmpty());
    QTRY_VERIFY(body->property("selectedText").toString().isEmpty());
    QTRY_COMPARE(pane->property("contentY").toReal(), 0);

    // Some minifiers produce a single run without word-break opportunities.
    // Keep selectable source and colors; never insert hard breaks for Qt.
    const QByteArray packed = "[" + QByteArray("42,").repeated(3000) + "1]";
    QVERIFY(write(root.filePath("packed.json"), packed));
    workspace.previewFile(root.filePath("packed.json"));
    QTRY_COMPARE(document.toPlainText().toUtf8(), packed);
    QCOMPARE(document.defaultTextOption().wrapMode(),
             QTextOption::WrapAnywhere);
    QCOMPARE(document.blockCount(), 1);
    QVERIFY(colorOf("42") != colorOf("]"));
    QTRY_VERIFY(pane->property("contentHeight").toReal() > window->height());
    QVERIFY(QMetaObject::invokeMethod(find("copyPreview"), "click"));
    QCOMPARE(QGuiApplication::clipboard()->text().toUtf8(), packed);
    workspace.previewFile(root.filePath("chapter.md"));
    QTRY_COMPARE(document.toPlainText(), "Root chapter");
    QCOMPARE(document.defaultTextOption().wrapMode(),
             QTextOption::WrapAtWordBoundaryOrAnywhere);
    QVERIFY(!find("sourceGutter"));
    QTRY_VERIFY(body->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(workspace.previewTitle().isEmpty() &&
                composer->hasActiveFocus());
    QCOMPARE(composer->property("text").toString(), "Unsent draft");
    QCOMPARE(side->property("text").toString(), "Side draft");
    QVERIFY(workspace.draftContext().isEmpty());

    // A keyboard choice can be well beyond the instantiated file rows.
    // Reveal it without moving focus or pinning the list to that row.
    for (int i = 0; i < 36; ++i)
      QVERIFY(write(root.filePath(QString("page%1.txt").arg(i)), "Page"));
    QVERIFY(write(root.filePath("z-last.py"), python));
    auto *files = find("projectFilesButton");
    QVERIFY(files && QMetaObject::invokeMethod(files, "click"));
    QTRY_VERIFY(find("projectFileTree"));
    auto *tree = find("projectFileTree");
    QTRY_VERIFY(tree->property("contentHeight").toReal() > tree->height());
    QVERIFY(!tree->property("atYEnd").toBool());
    composer->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_P, Qt::ControlModifier);
    QTRY_VERIFY(find("projectFileQuery") &&
                find("projectFileQuery")->hasActiveFocus());
    // Scroll the current file out of view, then retire its row by
    // filtering. Software Shapes must not paint into the query above it.
    QTRY_VERIFY(rows->property("contentHeight").toReal() > rows->height());
    auto *first = rows->property("currentItem").value<QQuickItem *>();
    QVERIFY(first);
    auto *line = first->property("contentItem").value<QQuickItem *>();
    QVERIFY(line && !line->childItems().isEmpty());
    QPointer<QQuickItem> glyph = line->childItems().first();
    QVERIFY(glyph->isVisible() && glyph->opacity() > 0);
    rows->setProperty("contentY", first->y() + first->height());
    QVERIFY(waitForFrame(*window));
    if (window->rendererInterface()->graphicsApi() ==
        QSGRendererInterface::Software) {
      QVERIFY(glyph && glyph->isVisible());
      QCOMPARE(glyph->opacity(), 0);
    }
    find("projectFileQuery")->setProperty("text", "z-last");
    QTRY_COMPARE(rows->property("count").toInt(), 1);
    QTest::keyClick(window, Qt::Key_Return);
    QTRY_COMPARE(workspace.previewTitle(), "z-last.py");
    QTRY_VERIFY(body->hasActiveFocus());
    QTRY_VERIFY(tree->property("atYEnd").toBool());
    tree->setProperty("contentY", tree->property("originY"));
    QTRY_VERIFY(tree->property("atYBeginning").toBool());
    workspace.refreshFiles();
    QTRY_VERIFY(tree->property("atYBeginning").toBool());
    QVERIFY(body->hasActiveFocus());
    QCOMPARE(composer->property("text").toString(), "Unsent draft");

    // Keep the two strips compact without shrinking their click targets.
    const auto checkStrip = [&](std::initializer_list<const char *> names) {
      QQuickItem *previousTool = nullptr;
      for (const auto *name : names) {
        auto *tool = find(name);
        QVERIFY2(tool, name);
        auto *content = tool->property("contentItem").value<QQuickItem *>();
        QVERIFY(content && !content->childItems().isEmpty());
        QCOMPARE(content->childItems().first()->size(), QSizeF(14, 14));
        QCOMPARE(tool->width(), 28);
        QVERIFY(tool->height() >= 32);
        if (previousTool) {
          const auto delta = tool->mapToItem(previousTool, QPointF());
          QCOMPARE(qAbs(delta.x()), tool->width());
          QCOMPARE(delta.y(), 0);
        }
        previousTool = tool;
      }
    };
    checkStrip({"openCodeEditor", "openSourceControl", "searchProjectFiles",
                "refreshProjectFiles"});
    checkStrip({"copyProjectDirectory", "openProjectDirectory"});

    // Opening source control with a mouse is not a shortcut.
    auto *git = find("openSourceControl");
    QTest::mouseClick(window, Qt::LeftButton, {},
                      git->mapToScene(git->boundingRect().center()).toPoint());
    QTRY_VERIFY(find("trustProjectGit"));
    auto *trust = find("trustProjectGit");
    QVERIFY(!trust->property("visualFocus").toBool());
    auto *mode = find("editorGit");
    QVERIFY(mode && mode->property("checked").toBool());
    auto *label = mode->property("contentItem").value<QQuickItem *>();
    QVERIFY(label && !label->childItems().isEmpty());
    if (!appearance.highContrast())
      QCOMPARE(label->childItems().first()->property("paint"),
               mode->property("glyphColor"));
    QTest::keyClick(window, Qt::Key_G, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY(trust->property("visualFocus").toBool());
    QVERIFY(!find("gitInitialize"));
  }

  static void checkChangedFiles(QQuickWindow *window, const QDir &root,
                                QQmlEngine &engine,
                                HarnessAppearance &appearance) {
    QFETCH(QString, action);
    const GitFixture git{root};
    git.init();
    const auto write = [&](const QString &path, const QByteArray &contents) {
      QFile file(root.filePath(path));
      QVERIFY(file.open(QIODevice::WriteOnly));
      QCOMPARE(file.write(contents), contents.size());
    };
    QVERIFY(root.mkpath("src/a"));
    QVERIFY(root.mkpath("src/b"));
    write("brief.md", "Draft\n");
    write("old.py", "removed\n");
    write("src/a/app.py", "original A\n");
    const auto gap = QByteArray("# unchanged\n").repeated(108) +
                     QByteArray(340, 'w') + "\n" +
                     QByteArray("# unchanged\n").repeated(11);
    write("src/b/app.py", action == "blocks"
                              ? "original B\n" + gap + "old title\n"
                              : QByteArray("original B\n"));
    QCOMPARE(git({"add", "--", "brief.md", "old.py", "src"}), "");
    QCOMPARE(git({"commit", "-qm", "Start"}), "");
    const QString folder =
        "/archive/2026-12/views/localized/resources/analysis/reference";
    if (action == "historyDetails") {
      write("brief.md", "Release notes\n");
      for (const auto *prefix : {"src/a", "src/b"}) {
        QVERIFY(root.mkpath(prefix + folder));
        write(prefix + folder + "/index.json", QByteArray(prefix) + "\n");
      }
      QCOMPARE(git({"add", "--", "brief.md", "src"}), "");
      QCOMPARE(git({"commit", "-qm",
                    "Refresh the release notes and regenerate both local "
                    "reference indexes for the project archive"}),
               "");
    }
    write("brief.md", "New brief\n");
    write("src/a/app.py", "index A\n");
    QCOMPARE(git({"add", "--", "brief.md", "src/a/app.py"}), "");
    write("src/a/app.py", "working A\n");
    write("src/b/app.py", action == "blocks"
                              ? "working B\n" + gap + "new title\n"
                              : QByteArray("working B\nline 2\n"));
    QVERIFY(QFile::remove(root.filePath("old.py")));
    if (action == "scroll") {
      for (int i = 0; i < 40; ++i) {
        const auto row =
            QString("src/a/row-%1.txt").arg(i, 2, 10, QLatin1Char('0'));
        write(row, row.toUtf8() + "\n");
      }
    }
    const auto head = git({"rev-parse", "HEAD"});
    const auto index = git({"ls-files", "--stage"});
    const auto find = [&](const char *id) {
      return visibleItem(window->contentItem(), id);
    };
    const auto click = [&](const char *id) {
      QTRY_VERIFY2_WITH_TIMEOUT(find(id) && find(id)->isEnabled(), id, 15000);
      QVERIFY(QMetaObject::invokeMethod(find(id), "click"));
    };
    const auto diff = [&] {
      auto *view = find("gitDiffText");
      return view ? view->property("text").toString() : QString{};
    };
    const auto search = [&](const QString &text, int total) {
      QTest::keyClick(window, Qt::Key_P, Qt::ControlModifier);
      QTRY_VERIFY(find("projectFileQuery") &&
                  find("projectFileQuery")->hasActiveFocus());
      find("projectFileQuery")->setProperty("text", text);
      QTRY_VERIFY(find("projectFileResults"));
      QTRY_COMPARE(find("projectFileResults")->property("count").toInt(),
                   total);
    };
    if (action == "open") {
      // No tree walk or discovery of a repository on Quick Open.
      search("app.py", 0);
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("projectFileQuery"));
    }
    click("editorGit");
    click("trustProjectGit");
    QTRY_VERIFY_WITH_TIMEOUT(find("workingDiff:src/b/app.py"), 15000);
    if (action == "filter") {
      click("gitFilterButton");
      auto *filter = find("gitFilter");
      QVERIFY(filter && filter->hasActiveFocus());
      filter->setProperty("text", "app.py");
      // Down must skip the intervening header, not open the index
      // entry with the same name. Moving never starts a diff.
      QTest::keyClick(window, Qt::Key_Down);
      QVERIFY(filter->hasActiveFocus());
      QTRY_VERIFY(
          find("workingDiff:src/a/app.py") &&
          find("workingDiff:src/a/app.py")->property("selected").toBool());
      QVERIFY(!find("stagedDiff:src/a/app.py")->property("selected").toBool());
      QVERIFY(!find("gitDiffPage"));
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY_WITH_TIMEOUT(!diff().isEmpty(), 15000);
      QVERIFY(diff().contains("+working A"));
      filter->forceActiveFocus();
      QTest::keyClick(window, Qt::Key_PageDown);
      QTRY_VERIFY(
          find("workingDiff:src/b/app.py")->property("selected").toBool());
      QTest::keyClick(window, Qt::Key_Down);
      QTRY_VERIFY(
          find("stagedDiff:src/a/app.py")->property("selected").toBool());
      QTest::keyClick(window, Qt::Key_Up);
      QTest::keyClick(window, Qt::Key_Return, Qt::ShiftModifier);
      QTRY_VERIFY(find("editorText"));
      QCOMPARE(find("editorText")->property("text").toString(),
               "working B\nline 2\n");
      // Removing the highlighted change during a refresh must not
      // silently redirect Enter to the other copy of app.py.
      write("src/b/app.py", "original B\n");
      click("refreshGit");
      QTRY_VERIFY_WITH_TIMEOUT(!find("workingDiff:src/b/app.py"), 15000);
      filter->forceActiveFocus();
      QTRY_COMPARE(filter->property("position").toInt(), -1);
      QTest::keyClick(window, Qt::Key_Return, Qt::ShiftModifier);
      QVERIFY(filter->hasActiveFocus());
      filter->setProperty("text", "old.py");
      QTest::keyClick(window, Qt::Key_Return, Qt::ShiftModifier);
      QVERIFY(filter->hasActiveFocus());
      QVERIFY(!find("editorError"));
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY_WITH_TIMEOUT(diff().contains("-removed"), 15000);
      QVERIFY(!find("gitEditFile"));
      QVERIFY(!find("gitNextFile"));
    } else if (action == "blocks") {
      click("workingDiff:src/b/app.py");
      QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+new title"), 15000);
      const auto *page = find("gitDiffPage");
      QVERIFY(page);
      QCOMPARE(page->property("currentHunk").toInt(), 0);
      // Opening the outline on the file preamble must not arm staging.
      QVERIFY(find("gitChangeList"));
      click("gitChangeList");
      QTRY_VERIFY(find("gitChangeQuery") &&
                  find("gitChangeQuery")->hasActiveFocus());
      auto *query = find("gitChangeQuery");
      auto *matches = find("gitChangeResults");
      QVERIFY(matches);
      QTRY_COMPARE(matches->property("count").toInt(), 2);
      query->setProperty("text", "unchanged");
      QTRY_COMPARE(matches->property("count").toInt(), 0);
      QTest::keyClick(window, Qt::Key_Return);
      QVERIFY(query->hasActiveFocus());
      const auto showsSide = [matches](const char *side) {
        auto *row = matches->property("currentItem").value<QQuickItem *>();
        if (!row)
          return false;
        const auto label = QCoreApplication::translate("ReviewView", side);
        for (const auto *item : row->findChildren<QQuickItem *>())
          if (item->isVisible() &&
              item->property("text").toString().startsWith(label))
            return true;
        return false;
      };
      query->setProperty("text", "new title");
      QTRY_VERIFY(showsSide("After"));
      query->setProperty("text", "OLD TITLE");
      QTRY_COMPARE(matches->property("count").toInt(), 1);
      QTRY_VERIFY(showsSide("Before"));
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(!find("gitChangeQuery"));
      QCOMPARE(page->property("currentHunk").toInt(), 2);
      const auto cursor = find("gitDiffText")->property("cursorPosition");
      QCOMPARE(cursor.toInt(), diff().indexOf("-old title"));
      const auto outline = [&] {
        QTest::keyClick(window, Qt::Key_J,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(find("gitChangeQuery") &&
                    find("gitChangeQuery")->hasActiveFocus());
      };
      outline();
      QTRY_COMPARE(find("gitChangeResults")->property("currentIndex").toInt(),
                   1);
      QTest::keyClick(window, Qt::Key_Up);
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("gitChangeQuery"));
      QCOMPARE(find("gitDiffText")->property("cursorPosition"), cursor);
      click("gitSplitButton");
      QTRY_VERIFY(page->property("sideBySide").toBool());
      outline();
      QTest::keyClick(window, Qt::Key_Up);
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_COMPARE(page->property("currentHunk").toInt(), 1);
      QVERIFY(page->property("sideBySide").toBool());
      click("gitEditFile");
      QTRY_VERIFY(find("editorText") && find("editorText")->hasActiveFocus());
      auto *text = find("editorText");
      QVERIFY(QMetaObject::invokeMethod(text, "select", Q_ARG(int, 6),
                                        Q_ARG(int, 2)));
      outline();
      find("gitChangeQuery")->setProperty("text", "new title");
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(find("gitPeekText"));
      QVERIFY(find("gitPeekText")
                  ->property("text")
                  .toString()
                  .contains("new title"));
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("gitPeekText") && text->hasActiveFocus());
      QCOMPARE(text->property("cursorPosition").toInt(), 2);
      QCOMPARE(text->property("selectedText").toString(), "rkin");

      // Line previews pan, not edit or select. Esc restores the old view.
      click("editorWrap");
      QVERIFY(waitForFrame(*window));
      auto *view = find("editorViewport");
      QVERIFY(view);
      QTRY_COMPARE(view->property("contentY").toInt(), 0);
      QTest::keyClick(window, Qt::Key_L, Qt::ControlModifier);
      QTRY_VERIFY(find("editorFind") && find("editorFind")->hasActiveFocus());
      auto *field = find("editorFind");
      field->setProperty("text", "110-113");
      QTRY_VERIFY(view->property("contentY").toInt() > 0);
      auto *band = find("editorLinePreview");
      QVERIFY(band);
      QCOMPARE(text->property("cursorPosition").toInt(), 2);
      // Line 110 wraps to fewer visual rows in a wider window.
      const auto height = band->height();
      const int width = window->width();
      window->setWidth(width * 2);
      QTRY_VERIFY(band->height() < height);
      window->setWidth(width);
      QTRY_COMPARE(band->height(), height);
      field->setProperty("text", "110:999");
      QTRY_COMPARE(view->property("contentY").toInt(), 0);
      QVERIFY(!find("editorLinePreview"));
      field->setProperty("text", "111:4");
      QTRY_VERIFY(view->property("contentY").toInt() > 0);
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("editorFind") && text->hasActiveFocus());
      QCOMPARE(view->property("contentY").toInt(), 0);
      QCOMPARE(text->property("selectedText").toString(), "rkin");

      // A click in the document chooses that position, not a stale target.
      QTest::keyClick(window, Qt::Key_L, Qt::ControlModifier);
      QTRY_VERIFY(field->hasActiveFocus());
      field->setProperty("text", "108");
      QTRY_VERIFY(find("editorLinePreview"));
      QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                        view->mapToScene(QPointF(40, 40)).toPoint());
      QTRY_VERIFY(text->hasActiveFocus() && !find("editorLinePreview"));
      QVERIFY(view->property("contentY").toInt() > 0);
      QTest::keyClick(window, Qt::Key_X);
      QTRY_VERIFY(!find("gitChangeList"));
    } else if (action == "diff") {
      click("gitFilterButton");
      find("gitFilter")->setProperty("text", "app.py");
      click("workingDiff:src/a/app.py");
      QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+working A"), 15000);
      QVERIFY(find("gitNextFile"));
      QVERIFY(waitForFrame(*window));
      const auto next = find("gitNextFile")->mapToScene(QPointF());
      QTest::keyClick(window, Qt::Key_PageDown, Qt::AltModifier);
      QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+working B"), 15000);
      // The Staged action disappeared. Don't move the file arrows out
      // from under the pointer on every version or path change.
      QVERIFY(waitForFrame(*window));
      QVERIFY(find("gitNextFile"));
      QCOMPARE(find("gitNextFile")->mapToScene(QPointF()), next);
      click("gitPreviousFile");
      QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+working A"), 15000);
      click("gitShowStaged");
      QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+index A"), 15000);
      // There is only one matching staged file. Never spill into
      // the working tree or a path hidden by the current filter.
      QVERIFY(!find("gitNextFile"));
      click("gitFilterButton");
      click("gitNextFile");
      QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+New brief"), 15000);
    } else if (action == "scroll") {
      // Neither end of a long list is guaranteed to have a delegate.
      // Wrap in the filter, then wrap back from inside the diff.
      click("gitFilterButton");
      auto *filter = find("gitFilter");
      auto *list = find("gitEntries");
      QVERIFY(filter && list);
      filter->setProperty("text", "row-");
      const auto selected = [&](const char *id) {
        auto *row = find(id);
        if (!row || !row->property("selected").toBool())
          return false;
        const auto y = row->mapToItem(list, QPointF()).y();
        return y >= 0 && y + row->height() <= list->height();
      };
      QTRY_VERIFY(selected("workingDiff:src/a/row-00.txt"));
      QTest::keyClick(window, Qt::Key_Up);
      QTRY_VERIFY(selected("workingDiff:src/a/row-39.txt"));
      QVERIFY(filter->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY_WITH_TIMEOUT(diff().contains("row-39.txt"), 15000);
      QVERIFY(!find("gitShowStaged"));
      QTest::keyClick(window, Qt::Key_PageDown, Qt::AltModifier);
      QTRY_VERIFY_WITH_TIMEOUT(diff().contains("row-00.txt"), 15000);
      QTRY_VERIFY(selected("workingDiff:src/a/row-00.txt"));
    } else if (action == "historyDetails") {
      window->resize(1080, 736);
      click("gitHistory");
      QTRY_VERIFY_WITH_TIMEOUT(find("gitHistoryFile:brief.md"), 15000);
      auto *files = find("gitCommitFiles");
      QVERIFY(files);
      QTRY_COMPARE(files->property("count").toInt(), 3);
      const auto row = [&](const QString &prefix) {
        return visibleItem(files,
                           "gitHistoryFile:" + prefix + folder + "/index.json");
      };
      QTRY_VERIFY(row("src/a") && row("src/b"));
      QVERIFY(waitForFrame(*window));
      files->forceActiveFocus(Qt::TabFocusReason);
      QTest::keyClick(window, Qt::Key_Down);
      QTRY_VERIFY(row("src/a")->property("checked").toBool());
      auto *other = row("src/b");
      other->setProperty("hoverEnabled", true);
      QTest::mouseMove(
          window, other->mapToScene(other->boundingRect().center()).toPoint());
      QTRY_VERIFY(other->property("hovered").toBool());
      captureSheet(*window, engine, appearance, "git-history-details");
      // Hover must not redirect Enter. Both nested paths need a second
      // line; moving the cursor must disclose the part still elided.
      auto *current = row("src/a");
      QVERIFY(current && current->property("checked").toBool());
      QVERIFY(current->height() > find("gitHistoryFile:brief.md")->height());
      auto *hint = current->findChild<QObject *>("filePathHint");
      auto *otherHint = other->findChild<QObject *>("filePathHint");
      QVERIFY(hint && otherHint);
      QTRY_VERIFY(otherHint->property("visible").toBool());
      QCOMPARE(otherHint->property("text").toString(),
               "src/b" + folder + "/index.json");
      QTest::mouseMove(window, {12, 12});
      QTest::keyClick(window, Qt::Key_Down);
      QTest::keyClick(window, Qt::Key_Up);
      QTRY_VERIFY(hint->property("visible").toBool());
      QVERIFY(!otherHint->property("visible").toBool());
      QCOMPARE(hint->property("directory").toString(), "src/a" + folder + "/");
      QCOMPARE(hint->property("pathLeaf").toString(), "index.json");
      QVERIFY(files->hasActiveFocus() && !find("gitDiffPage"));
      QTest::keyClick(window, Qt::Key_Down);
      QTRY_VERIFY(!hint->property("visible").toBool());
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+src/b"), 15000);
      QVERIFY(!find("gitStageHunk") && !find("gitEditFile"));
    } else if (action == "history") {
      click("gitHistory");
      click("gitHistoryFile:src/a/app.py");
      QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+original A"), 15000);
      QVERIFY(find("gitDiffFiles"));
      click("gitDiffFiles");
      QTRY_VERIFY(find("gitDiffQuery") &&
                  find("gitDiffQuery")->hasActiveFocus());
      find("gitDiffQuery")->setProperty("text", "src/b");
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+original B"), 15000);
      QVERIFY(!find("gitEditFile"));
      QVERIFY(!find("gitStageHunk"));
      QTest::keyClick(window, Qt::Key_PageUp, Qt::AltModifier);
      QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+original A"), 15000);
    } else if (action == "review") {
      // Inspect the entire index before writing the subject.
      QVERIFY(find("reviewCommit")->isEnabled());
      click("reviewCommit");
      QTRY_VERIFY(find("commitSubject") &&
                  find("commitSubject")->hasActiveFocus());
      QVERIFY(!find("commitStaged")->isEnabled());
      QTest::keyClick(window, Qt::Key_Space);
      QVERIFY(!find("commitStaged")->isEnabled());
      QTest::keyClick(window, Qt::Key_R);
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(find("commitBody")->hasActiveFocus());
      QVERIFY(find("commitStaged")->isEnabled());
      find("commitBody")->setProperty("text", "Keep the draft");
      QTest::keyClick(window, Qt::Key_Tab);
      QTRY_VERIFY(find("reviewStagedFiles")->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_Down);
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+index A"), 15000);
      click("reviewCommit");
      QTRY_VERIFY(find("commitBody") && find("commitBody")->hasActiveFocus());
      QCOMPARE(find("commitBody")->property("text").toString(),
               "Keep the draft");
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("commitStaged"));
    } else if (action == "tabs") {
      // Search the open pages, not the file tree. A saved diff and a
      // dirty editor can refer to the same path without being the same tab.
      window->resize(800, 640);
      QVERIFY(waitForFrame(*window));
      // The floating conversation rail must not move above the editor.
      QVERIFY(window->property("sideOpen").toBool());
      QVERIFY(!find("detailsPanel"));
      click("editWorking:src/a/app.py");
      QTRY_VERIFY(find("editorText") && find("editorText")->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_X);
      const auto unsaved = find("editorText")->property("text").toString();
      QVERIFY(unsaved.contains('x'));
      click("editWorking:src/b/app.py");
      QTRY_VERIFY(find("editorText") && find("editorText")
                                            ->property("text")
                                            .toString()
                                            .contains("working B"));
      click("workingDiff:src/a/app.py");
      QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+working A"), 15000);
      QTRY_VERIFY(find("openEditorTabs"));
      const auto switcher = [&] {
        click("openEditorTabs");
        QTRY_VERIFY(find("editorTabQuery") &&
                    find("editorTabQuery")->hasActiveFocus());
        find("editorTabQuery")->setProperty("text", "src/a");
        QTRY_VERIFY(find("editorTabRows"));
        QTRY_COMPARE(find("editorTabRows")->property("count").toInt(), 2);
      };
      switcher();
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("editorTabQuery"));
      QVERIFY(diff().contains("+working A"));
      switcher();
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(find("editorText") && find("editorText")->hasActiveFocus());
      QCOMPARE(find("editorText")->property("text").toString(), unsaved);
      switcher();
      QTest::keyClick(window, Qt::Key_Down);
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(diff().contains("+working A"));
      window->resize(1750, 900);
      QTRY_VERIFY(!find("openEditorTabs"));
      QTRY_VERIFY(find("editorTab:src/b/app.py"));
      click("backToConversation");
      click("discardEdits");
      QTRY_VERIFY(find("detailsPanel") &&
                  find("detailsPanel")->property("browsingFiles").toBool());
      QFile saved(root.filePath("src/a/app.py"));
      QVERIFY(saved.open(QIODevice::ReadOnly));
      QCOMPARE(saved.readAll(), "working A\n");
    } else {
      // One path in both groups, a second with the same basename, a
      // deletion and unopened folders. Repeating the shortcut just moves.
      search("app.py", 2);
      QTest::keyClick(window, Qt::Key_P, Qt::ControlModifier);
      QTRY_COMPARE(find("projectFileResults")->property("currentIndex").toInt(),
                   1);
      QVERIFY(find("projectFileQuery")->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(find("editorText") && find("editorText")->hasActiveFocus());
      QCOMPARE(find("editorText")->property("text").toString(),
               "working B\nline 2\n");
      search("old.py", 0);
      QTest::keyClick(window, Qt::Key_Escape);
      search("src/a/app.py:1:3", 1);
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(find("editorText") && find("editorText")->hasActiveFocus());
      QCOMPARE(find("editorText")->property("text").toString(), "working A\n");
      QCOMPARE(find("editorText")->property("cursorPosition").toInt(), 2);
      search("app.py", 2);
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(!find("projectFileQuery"));
      QCOMPARE(find("editorText")->property("text").toString(), "working A\n");
      // The last two tabs visited are A and B, not A and notes.py.
      QTest::keyClick(window, Qt::Key_P, Qt::ControlModifier);
      QTRY_VERIFY(find("projectFileQuery") &&
                  find("projectFileQuery")->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_P, Qt::ControlModifier);
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(!find("projectFileQuery"));
      QCOMPARE(find("editorText")->property("text").toString(),
               "working B\nline 2\n");
    }
    QCOMPARE(git({"rev-parse", "HEAD"}), head);
    QCOMPARE(git({"ls-files", "--stage"}), index);
    QCOMPARE(git({"show", ":src/a/app.py"}), "index A\n");
  }

  static void checkRailDivider(QQmlEngine &engine, QQuickItem *grip) {
    auto *divider = grip->parentItem();
    QVERIFY(divider);
    QCOMPARE(divider->width(), 1.0);
    QVERIFY(grip->width() > divider->width());
    auto *theme =
        engine.singletonInstance<QObject *>("NeverD.Harness", "Theme");
    QVERIFY(theme);
    QCOMPARE(divider->property("color"), theme->property("navigationLine"));
  }

  static void checkReplyVersions(QQuickWindow &window, QQmlEngine &engine,
                                 HarnessAppearance &appearance,
                                 WorkspaceClient &workspace,
                                 test::ModelServer &model) {
    const auto find = [&](const QString &name) {
      return visibleItem(window.contentItem(), name);
    };
    const auto click = [&](const QString &name) {
      // A large translated footer may wrap on the frame after the answer
      // appears. Wait for its actual hit point, not the first delegate rect.
      QRectF bounds;
      const auto ready = [&] {
        if (!waitForFrame(window))
          return false;
        const auto *item = find(name);
        if (!item || !item->isEnabled())
          return false;
        const auto next = item->mapRectToScene(item->boundingRect());
        if (bounds != next) {
          bounds = next;
          return false;
        }
        return !bounds.isEmpty();
      };
      QTRY_VERIFY2(ready(), qPrintable(name));
      QVERIFY2(QRectF(QPointF(), window.size()).contains(bounds),
               qPrintable(name));
      QTest::mouseClick(&window, Qt::LeftButton, {}, bounds.center().toPoint());
    };
    const auto session = workspace.activeProject()["sessionId"];
    auto *chat = workspace.sideChat();
    QVERIFY(chat);
    const auto branch = chat->id();
    QFile note(QDir(workspace.activeProject()["directory"].toString())
                   .filePath("project notes.txt"));
    QVERIFY(note.open(QIODevice::WriteOnly));
    QCOMPARE(note.write("Review notes"), 12);
    note.close();
    for (const bool side : {false, true}) {
      const auto rows = [&] {
        return side ? chat->messages() : workspace.messages();
      };
      const auto running = [&] {
        return side ? chat->running() : workspace.running();
      };
      const auto id = [&] {
        return rows().isEmpty() ? QString{}
                                : rows().last().toMap()["id"].toString();
      };
      auto *composer = find(side ? "sideChatComposer" : "requestComposer");
      QVERIFY(composer);
      const auto before = model.Requests.size();
      const QString request = side ? "请核对笔记里的交付时间。"
                                   : "整理一份会议纪要，列出需要跟进的事项。";
      const QString revision =
          side ? "只需要交付时间。" : "把跟进事项按时间排序，并附上原始笔记。";
      composer->forceActiveFocus();
      composer->setProperty("text", request);
      QTest::keyClick(&window, Qt::Key_Return);
      QTRY_COMPARE(model.Requests.size(), before + 1);
      const QByteArray data =
          R"({"error":{"message":"This model is unavailable."}})";
      auto *connection = model.Sockets.at(before);
      connection->write(
          "HTTP/1.1 400 Bad Request\r\nContent-Type: "
          "application/json\r\nConnection: close\r\nContent-Length: " +
          QByteArray::number(data.size()) + "\r\n\r\n" + data);
      connection->disconnectFromHost();
      QTRY_VERIFY(!running());
      QTRY_COMPARE(rows().size(), 2);
      QCOMPARE(rows().last().toMap()["status"].toString(), "failed");
      const auto errorId = id();
      composer->setProperty("text", "下一条还没写完");
      composer->setProperty("cursorPosition", 2);
      QTRY_VERIFY(find("regenerateMessage:" + errorId));
      if (!side)
        captureSheet(window, engine, appearance, "reply-error");
      click("regenerateMessage:" + errorId);
      QTRY_COMPARE(model.Requests.size(), before + 2);
      QVERIFY(!find("regenerateMessage:" + errorId));
      model.respond(
          before + 1,
          test::answer(side ? "周五下午提交第一版。"
                            : "请在周五下午提交初稿，下周一前确认最终版本。"));
      QTRY_VERIFY(!running());
      QTRY_VERIFY(find("answerVersion:" + id()));
      const auto retryId = id();
      QCOMPARE(find("answerVersion:" + retryId)->property("text").toString(),
               "2/2");
      QVERIFY(find("nextAnswer:" + retryId));
      QVERIFY(!find("nextAnswer:" + retryId)->isEnabled());
      const auto sendLabel =
          QCoreApplication::translate("ChatTranscript", "Send from here");
      const auto question = rows().first().toMap()["id"].toString();
      click("messageActions:" + question);
      QTRY_VERIFY(find("editReplyQuestion"));
      QCOMPARE(find("editReplyQuestion")->property("text").toString(),
               sendLabel);
      click("editReplyQuestion");
      QTRY_VERIFY(find("messageEditor") &&
                  find("messageEditor")->hasActiveFocus());
      QCOMPARE(find("messageEditor")->property("text").toString(), request);
      QVERIFY(find("resendMessage") &&
              find("resendMessage")->property("primary").toBool());
      QCOMPARE(find("resendMessage")->property("text").toString(), sendLabel);
      QVERIFY(find("saveMessage") &&
              !find("saveMessage")->property("primary").toBool());
      find("messageEditor")->setProperty("text", "   ");
      QVERIFY(!find("resendMessage")->isEnabled());
      QTest::keyClick(&window, Qt::Key_Escape);
      QTRY_VERIFY(!find("messageEditor"));
      QCOMPARE(model.Requests.size(), before + 2);
      QCOMPARE(composer->property("text").toString(), "下一条还没写完");
      QCOMPARE(composer->property("cursorPosition").toInt(), 2);
      // On a normal answer its pencil still edits the answer. The menu
      // reaches the paired question without scrolling through a long reply.
      click("messageActions:" + retryId);
      click("editReplyQuestion");
      QTRY_VERIFY(find("messageEditor"));
      QCOMPARE(find("messageEditor")->property("text").toString(), request);
      if (side) {
        // At the minimum rail width the last verb of a translated primary
        // action used to be elided, leaving Save and Resend ambiguous.
        const auto original = appearance.preferences();
        auto compact = original;
        compact["language"] = "de";
        compact["detailsWidth"] = 312;
        compact["interfacePx"] = 28;
        QCOMPARE(appearance.save(compact), QString{});
        engine.retranslate();
        QVERIFY(waitForFrame(window));
        QVERIFY(waitForFrame(window));
        auto *panel = find("messageEditPanel");
        QVERIFY(panel);
        if (const auto path =
                qEnvironmentVariable("NEVERD_HARNESS_UI_CAPTURES");
            !path.isEmpty())
          QVERIFY(window.grabWindow().save(path + "/reply-edit-narrow-de.png"));
        for (const auto *name :
             {"cancelMessageEdit", "saveMessage", "resendMessage"}) {
          auto *button = find(name);
          QVERIFY2(button, name);
          QVERIFY(panel->boundingRect().contains(
              button->mapRectToItem(panel, button->boundingRect())));
          const auto *content =
              button->property("contentItem").value<QQuickItem *>();
          QVERIFY(content);
          QQuickItem *caption = nullptr;
          for (auto *item : content->childItems())
            if (item->property("truncated").isValid())
              caption = item;
          QVERIFY(caption);
          QVERIFY(!caption->property("truncated").toBool());
          QVERIFY(caption->property("contentHeight").toReal() <=
                  caption->height() + 1);
        }
        QCOMPARE(appearance.save(original), QString{});
        engine.retranslate();
        QVERIFY(waitForFrame(window));
      }
      click("cancelMessageEdit");
      QTRY_VERIFY(!find("messageEditor"));
      QCOMPARE(id(), retryId);
      QCOMPARE(model.Requests.size(), before + 2);
      click("previousAnswer:" + retryId);
      QTRY_COMPARE(id(), errorId);
      QTRY_VERIFY(find("previousAnswer:" + errorId));
      QVERIFY(!find("previousAnswer:" + errorId)->isEnabled());
      QCOMPARE(model.Requests.size(), before + 2);
      // A failure's pencil edits its paired question, never the diagnostic.
      click("editMessage:" + errorId);
      QTRY_VERIFY(find("messageEditor"));
      QCOMPARE(find("messageEditor")->property("text").toString(), request);
      click("cancelMessageEdit");
      QTRY_VERIFY(!find("messageEditor"));
      // The question arrow opens the original input for review. It neither
      // appends to the composer nor sends the text until explicitly asked.
      const auto arrow =
          "sendFromHere:" + rows().first().toMap()["id"].toString();
      QTRY_VERIFY(find(arrow) && find(arrow)->isEnabled());
      QCOMPARE(find(arrow)->property("hint").toString(), sendLabel);
      find(arrow)->forceActiveFocus(Qt::TabFocusReason);
      QTRY_COMPARE(find(arrow)->opacity(), 1.0);
      click(arrow);
      QTRY_VERIFY(find("messageEditor") &&
                  find("messageEditor")->hasActiveFocus());
      auto *editor = find("messageEditor");
      QCOMPARE(editor->property("text").toString(), request);
      QCOMPARE(model.Requests.size(), before + 2);
      QCOMPARE(composer->property("text").toString(), "下一条还没写完");
      QCOMPARE(composer->property("cursorPosition").toInt(), 2);
      editor->setProperty("text", revision);
      QTRY_VERIFY(find("resendMessage"));
      QVERIFY(find("cancelMessageEdit") && find("saveMessage"));
      if (!side)
        captureSheet(window, engine, appearance, "reply-edit");
      click("resendMessage");
      QTRY_COMPARE(model.Requests.size(), before + 3);
      const auto input =
          QJsonDocument(model.Requests.last()["input"].toArray()).toJson();
      QVERIFY(input.contains(revision.toUtf8()));
      QVERIFY(!input.contains(request.toUtf8()));
      QVERIFY(!input.contains("下一条还没写完"));
      model.respond(
          before + 2,
          test::answer(
              side ? "周五下午：初稿。下周一：定稿。"
                   : "[项目笔记](project%20notes.txt)\n\n- "
                     "**周五下午**：提交初稿。\n- **下周一**：确认最终版本。"));
      QTRY_VERIFY(!running());
      QTRY_VERIFY(find("answerVersion:" + id()));
      QCOMPARE(find("answerVersion:" + id())->property("text").toString(),
               "3/3");
      QCOMPARE(rows().first().toMap()["text"].toString(), revision);
      QCOMPARE(rows().size(), 2);
      const auto finalId = id();
      click("previousAnswer:" + finalId);
      QTRY_COMPARE(id(), retryId);
      QCOMPARE(rows().first().toMap()["text"].toString(), request);
      click("nextAnswer:" + retryId);
      QTRY_COMPARE(id(), finalId);
      QCOMPARE(composer->property("text").toString(), "下一条还没写完");
      QCOMPARE(composer->property("cursorPosition").toInt(), 2);
      QCOMPARE(workspace.activeProject()["sessionId"], session);
      QCOMPARE(workspace.sideChat()->id(), branch);
      QCOMPARE(model.Requests.size(), before + 3);
      if (side) {
        captureSheet(window, engine, appearance, "reply-versions");
        continue;
      }
      QTRY_VERIFY(find("messageText:" + finalId));
      auto *body = find("messageText:" + finalId);
      QVERIFY(waitForFrame(window));
      const auto atLink = textPoint(body, 1);
      QTest::mouseClick(&window, Qt::RightButton, {}, atLink);
      QTRY_VERIFY(find("showLinkedFile") && find("copyLinkedPath"));
      QVERIFY(waitForFrame(window));
      // Anchor to the click, not to the platform's last cursor position
      // (which need not track a touchpad or a synthesized context click).
      const auto *showFile = find("showLinkedFile");
      QVERIFY(showFile);
      const auto anchor = showFile->mapToScene(QPointF{});
      QVERIFY((anchor - QPointF(atLink)).manhattanLength() <
              showFile->height());
      captureSheet(window, engine, appearance, "reply-file");
      if (hasIsolatedClipboard()) {
        click("copyLinkedPath");
        QTRY_COMPARE(
            QGuiApplication::clipboard()->text(),
            QDir::toNativeSeparators(QFileInfo(note).canonicalFilePath()));
      } else {
        QTest::keyClick(&window, Qt::Key_Escape);
      }
      QTRY_VERIFY(!find("copyLinkedPath"));
      auto *menu = body->findChild<QObject *>("renderedTextMenu");
      QVERIFY(menu);
      QTRY_VERIFY(!menu->property("visible").toBool());
      // An ordinary right-click must not reuse the preceding link.
      QTest::mouseClick(&window, Qt::RightButton, {}, textPoint(body, 9));
      QTRY_VERIFY(menu->property("visible").toBool());
      QVERIFY(!find("showLinkedFile") && !find("copyLinkedPath"));
      QTest::keyClick(&window, Qt::Key_Escape);
      QTRY_VERIFY(!menu->property("visible").toBool());
      // Exercise the real reveal action without invoking the user's desktop.
      // Its target disappears between opening the menu and activation.
      QTest::mouseClick(&window, Qt::RightButton, {}, textPoint(body, 1));
      QTRY_VERIFY(find("showLinkedFile"));
      QVERIFY(note.remove());
      QSignalSpy missing(&workspace, &WorkspaceClient::operationError);
      click("showLinkedFile");
      QTRY_COMPARE(missing.count(), 1);
      QVERIFY(waitForFrame(window));
      QTest::keyClick(&window, Qt::Key_Escape);
      QVERIFY(waitForFrame(window));
      QCOMPARE(composer->property("text").toString(), "下一条还没写完");
    }

    // Restoring an earlier answer with a long continuation should not scroll
    // the version control offscreen to show the end of that continuation.
    const auto first = workspace.messages();
    QCOMPARE(first.size(), 2);
    const auto current = first.last().toMap()["id"].toString();
    const auto requests = model.Requests.size();
    workspace.setDraft("More details");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(model.Requests.size(), requests + 1);
    model.respond(requests,
                  test::answer(QString("Further detail.\n\n").repeated(60)));
    QTRY_VERIFY(!workspace.running());
    QTRY_COMPARE(workspace.messages().size(), 4);
    auto *list = find("requestTranscript");
    QVERIFY(list);
    QTRY_VERIFY(list->property("contentHeight").toReal() > list->height());
    QVERIFY(QMetaObject::invokeMethod(
        list, "jumpToPrompt", Q_ARG(QVariant, first.first().toMap()["id"])));
    QTRY_VERIFY(find("previousAnswer:" + current));
    click("previousAnswer:" + current);
    QTRY_COMPARE(workspace.messages().size(), 2);
    const auto prior = workspace.messages().last().toMap()["id"].toString();
    click("nextAnswer:" + prior);
    QTRY_COMPARE(workspace.messages().size(), 4);
    QTRY_VERIFY(list->property("contentHeight").toReal() > list->height());
    QVERIFY(waitForFrame(window));
    QVERIFY(waitForFrame(window));
    auto *counter = find("answerVersion:" + current);
    QVERIFY(counter);
    const auto top = counter->mapToItem(list, QPointF{}).y();
    QVERIFY(top >= 0 && top + counter->height() <= list->height());
    QCOMPARE(model.Requests.size(), requests + 1);
  }

  void checkMainWindow(WindowCheck check) {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    const bool liveChat =
        check == WindowCheck::Steering || check == WindowCheck::Queue ||
        check == WindowCheck::ReplyVersions || check == WindowCheck::Passage ||
        check == WindowCheck::ObjectApproval;
    if (check == WindowCheck::Source || check == WindowCheck::Commands) {
      QFETCH(QString, language);
      QFETCH(QString, theme);
      auto preferences = appearance.preferences();
      preferences["language"] = language;
      preferences["theme"] = theme;
      QCOMPARE(appearance.save(preferences), QString{});
    } else if (liveChat) {
      auto preferences = appearance.preferences();
      preferences["language"] = "zh-CN";
      QCOMPARE(appearance.save(preferences), QString{});
    } else {
      QCOMPARE(useEnglish(appearance), QString{});
    }
    const bool atStart =
        check == WindowCheck::Welcome || check == WindowCheck::Unavailable;
    if (check == WindowCheck::Unavailable) {
      const QString folder = directory.filePath("away");
      {
        WorkspaceClient original(directory.path());
        QString error;
        QVERIFY2(original.initialize({}, error), qPrintable(error));
        QVERIFY(original.createProject("Away", folder));
        QVERIFY(original.prepareClose());
      }
      QVERIFY(QDir().rename(folder, directory.filePath("moved")));
    }
    WorkspaceClient workspace(directory.path());
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    if (!atStart) {
      QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
      if (check != WindowCheck::ReplyVersions) {
        workspace.setDraft(liveChat ? "每周例会" : "Before the fork");
        QVERIFY(workspace.saveRequest(""));
      }
      if (check != WindowCheck::SideChat)
        QVERIFY(workspace.createSideChat());
      if (check != WindowCheck::ReplyVersions) {
        workspace.setDraft("Only in main");
        QVERIFY(workspace.saveRequest(""));
      }
    }
    if (liveChat)
      QCoreApplication::processEvents(); // Flush setup notices before showing
                                         // the chat.
    if (check == WindowCheck::ModelForm ||
        check == WindowCheck::SettingsIcons || check == WindowCheck::Caption ||
        check == WindowCheck::AdvisorAndRewind ||
        check == WindowCheck::Resize) {
      auto config = workspace.modelSettings();
      config["model"] = "scroll-test";
      config["url"] = "https://example.invalid/v1";
      config["reasoningEffort"] = "high";
      QVERIFY(workspace.updateModelSettings(config, {}, false, {}));
    }

    QQmlEngine engine;
    auto *context = engine.rootContext();
    context->setContextProperty("appearance", &appearance);
    context->setContextProperty("controller", &workspace);
    neverd::harness::ComposerImages images(workspace);
    context->setContextProperty("imageInput", &images);
    context->setContextProperty(
        "windowFrame", QVariantMap{{"shadowMargin", 0}, {"maximized", false}});
    context->setContextProperty("startupError", QString{});
    context->setContextProperty("initialSidePanel",
                                atStart || check == WindowCheck::SideChat ||
                                        check == WindowCheck::Passage
                                    ? ""
                                    : "chat");
    QQmlComponent component(
        &engine, QUrl::fromLocalFile(QFINDTESTDATA("../ui/Main.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window);
    if (appearance.rightToLeft()) {
      QVERIFY(QQmlProperty(window->contentItem(), "LayoutMirroring.enabled",
                           qmlContext(window))
                  .write(true));
      QVERIFY(QQmlProperty(window->contentItem(),
                           "LayoutMirroring.childrenInherit",
                           qmlContext(window))
                  .write(true));
    }
    // The first native screen notification can re-evaluate the desktop
    // size bindings after show(). Keep the fixture's geometry in charge.
    QVERIFY(QQmlProperty::write(window, "width", 1280));
    QVERIFY(QQmlProperty::write(window, "height", 760));
    window->show();
    window->requestActivate();
    QVERIFY(QTest::qWaitForWindowExposed(window));
    // Cocoa can expose a window before it starts routing input to it.
    QVERIFY(QTest::qWaitForWindowActive(window));
    if (atStart) {
      const auto find = [&](const QString &name) {
        return visibleItem(window->contentItem(), name);
      };
      if (check == WindowCheck::Unavailable) {
        QVERIFY(workspace.projects().isEmpty());
        QCOMPARE(workspace.unavailableProjects().size(), 1);
        QTRY_VERIFY(find("projectSidebar") && find("projectSidebarToggle"));
        QVERIFY(!find("welcomeSettings"));
        QVERIFY(workspace.removeProject(directory.filePath("away"), false));
        QTRY_VERIFY(find("welcomeSettings") && !find("projectSidebar"));
        return;
      }
      QTRY_VERIFY(find("welcomeCreate") && find("welcomeOpen"));
      QVERIFY(!find("projectSidebar") && !find("projectSidebarResize"));
      QVERIFY(!find("projectSidebarToggle") && !find("sidebarNewProject") &&
              !find("sidebarOpenProject"));
      auto *title = find("conversationTitle");
      QVERIFY(title);
      QCOMPARE(title->property("text").toString(), window->title());
      auto *intro = find("welcomeIntroduction");
      QVERIFY(intro);
      QTRY_VERIFY(qAbs(intro->mapToScene(intro->boundingRect().center()).x() -
                       window->width() / 2.) <= 1);
      QTRY_VERIFY(find("welcomeMark"));
      checkCommandInk(*window, engine, find("welcomeSettings"));
      captureSheet(*window, engine, appearance, "welcome-start");
      window->resize(800, 560);
      QVERIFY(waitForFrame(*window));
      for (const auto &[button, field] :
           {std::pair{"welcomeShortcuts", "shortcutSearch"},
            std::pair{"welcomeSettings", "settingsSearch"},
            std::pair{"welcomeCreate", "newProjectName"}}) {
        auto *control = find(button);
        QVERIFY2(control, button);
        QTest::mouseClick(
            window, Qt::LeftButton, {},
            control->mapToScene(control->boundingRect().center()).toPoint());
        QTRY_VERIFY(find(field));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!find(field));
      }
      const auto toggle = [&]() {
        QTest::keyClick(window, Qt::Key_B,
                        Qt::ControlModifier | Qt::ShiftModifier);
      };
      toggle(); // No hidden preference change when there is no list.
      QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
      QTRY_VERIFY(find("projectSidebar") && find("projectSidebarToggle"));
      QVERIFY(!find("welcomeSettings") && !find("welcomeShortcuts"));
      toggle();
      QTRY_VERIFY(!find("projectSidebar"));
      QVERIFY(workspace.removeProject(directory.filePath("project"), false));
      QTRY_VERIFY(find("welcomeSettings") && !find("projectSidebarToggle"));
      QVERIFY(workspace.createProject("Other", directory.filePath("other")));
      QTRY_VERIFY(find("projectSidebarToggle") && !find("projectSidebar"));
      toggle();
      QTRY_VERIFY(find("projectSidebar"));
      return;
    }
    if (check == WindowCheck::Updates) {
      auto *sheet = window->findChild<QObject *>("updateSheet");
      auto *updates = window->property("updates").value<QObject *>();
      QVERIFY(sheet && updates);
      updates->setProperty("currentReleaseId", "1.2.3");
      updates->setProperty("availableReleaseId", "1.2.4");
      updates->setProperty("updateAvailable", true);
      updates->setProperty("status", "A newer NeverD is available.");
      QVERIFY(QMetaObject::invokeMethod(sheet, "open"));
      const auto find = [&](const QString &name) {
        return visibleItem(window->contentItem(), name);
      };
      QTRY_VERIFY(find("updatePrimary") && find("updateSkip"));
      updates->setProperty("busy", true);
      for (auto *action : {"updatePrimary", "updateSkip"})
        QVERIFY(!find(action) || !find(action)->isEnabled());
      QVERIFY(find("updateLater") && find("updateLater")->isEnabled());
      updates->setProperty("busy", false);
      const auto command = QStringLiteral("example ") + QString(150, 'x');
      updates->setProperty("installCommand", command);
      updates->setProperty("status", command);
      auto prefs = appearance.preferences();
      prefs["language"] = "de";
      prefs["interfacePx"] = 20;
      QCOMPARE(appearance.save(prefs), QString{});
      engine.retranslate();
      window->resize(window->minimumSize());
      QVERIFY(waitForFrame(*window));
      QVERIFY(waitForFrame(*window));
      const auto bounds = [&] {
        return QRectF(sheet->property("x").toDouble(),
                      sheet->property("y").toDouble(),
                      sheet->property("width").toDouble(),
                      sheet->property("height").toDouble());
      };
      QVERIFY(QRectF(QPointF(), window->size()).contains(bounds()));
      for (auto *action : {"updateSkip", "updateLater", "updatePrimary"}) {
        auto *button = find(action);
        QVERIFY(button && button->isEnabled());
        QVERIFY(
            bounds().contains(button->mapRectToScene(button->boundingRect())));
        QVERIFY(button->width() >= button->implicitWidth());
      }
      auto *copy = find("updatePrimary");
      const auto rect = copy->mapRectToScene(copy->boundingRect());
      QTest::mouseClick(window, Qt::LeftButton, {}, rect.center().toPoint());
      QVERIFY(waitForFrame(*window));
      QCOMPARE(copy->mapRectToScene(copy->boundingRect()), rect);
      QVERIFY(sheet->property("visible").toBool());
      updates->setProperty("installCommand", "");
      updates->setProperty("updateAvailable", false);
      updates->setProperty("status", "Up to date.");
      QTRY_VERIFY(!find("updatePrimary") && !find("updateSkip"));
      QVERIFY(waitForFrame(*window));
      auto *close = find("updateLater");
      QVERIFY(close && close->isEnabled());
      QVERIFY(close->mapRectToScene(close->boundingRect()).center().x() >
              bounds().center().x());
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!sheet->property("visible").toBool());
      return;
    }
    if (liveChat) {
      // Hold each request open on loopback while the actual workspace CLI
      // processes the two ways to steer. No credentials or model needed.
      test::ModelServer model;
      QVERIFY(model.Tcp.listen(QHostAddress::LocalHost));
      auto config = workspace.modelSettings();
      config["model"] = "local";
      config["protocol"] = "responses";
      config["url"] =
          QString("http://127.0.0.1:%1/responses").arg(model.Tcp.serverPort());
      QVERIFY(workspace.updateModelSettings(config, {}, false, {}));
      const auto find = [&](const char *id) {
        return visibleItem(window->contentItem(), id);
      };
      // Only count chat requests. Capturing all four themes can outlast
      // the idle timer and send a separate memory request to this mock.
      QVERIFY(workspace.updateMemorySettings(true, false));
      if (check == WindowCheck::ReplyVersions) {
        checkReplyVersions(*window, engine, appearance, workspace, model);
        return;
      }
      if (check == WindowCheck::Passage) {
        auto *main = find("requestComposer");
        QVERIFY(main);
        main->forceActiveFocus();
        main->setProperty("text", "Keep my draft.");
        main->setProperty("cursorPosition", 4);
        const auto id = workspace.messages().last().toMap()["id"].toString();
        auto *source = visibleItem(window->contentItem(), "messageText:" + id);
        QVERIFY(source);
        QVERIFY(waitForFrame(*window));
        source->forceActiveFocus();
        QVERIFY(QMetaObject::invokeMethod(source, "select", Q_ARG(int, 0),
                                          Q_ARG(int, 4)));
        QCOMPARE(source->property("selectedText").toString(), "Only");
        QVERIFY(source->property("canFollowUp").toBool());
        QVERIFY(QMetaObject::invokeMethod(source, "followUp"));
        QTRY_VERIFY(find("passageQuestion") &&
                    find("passageQuestion")->hasActiveFocus());
        auto *question = find("passageQuestion");
        checkNoteSelection(engine, question);
        QCOMPARE(find("passageQuote")->property("text").toString(), "Only");
        const auto size = window->size();
        const auto sideId = workspace.sideChat()->id();
        const auto count = workspace.messages().size();
        question->setProperty("text", "What does this mean?");
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!find("passageThread") && source->hasActiveFocus());
        QCOMPARE(source->property("selectedText").toString(), "Only");
        const auto badge = [&] {
          return visibleItem(window->contentItem(), "resumePassage:" + id);
        };
        QTRY_VERIFY(badge());
        QVERIFY(QMetaObject::invokeMethod(badge(), "click"));
        QTRY_VERIFY(question->hasActiveFocus());
        QCOMPARE(question->property("text").toString(), "What does this mean?");
        // Another selection on the same version cannot silently redirect
        // the unsent question. Explicitly retarget only the quote.
        source->forceActiveFocus();
        QVERIFY(QMetaObject::invokeMethod(source, "select", Q_ARG(int, 8),
                                          Q_ARG(int, 12)));
        QVERIFY(QMetaObject::invokeMethod(source, "followUp"));
        QTRY_VERIFY(find("replacePassage"));
        QCOMPARE(find("passageQuote")->property("text").toString(), "Only");
        QVERIFY(QMetaObject::invokeMethod(find("replacePassage"), "click"));
        QTRY_COMPARE(find("passageQuote")->property("text").toString(), "main");
        QCOMPARE(question->property("text").toString(), "What does this mean?");
        QVERIFY(model.Requests.isEmpty());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(model.Requests.size(), 1);
        QTRY_VERIFY(find("passageStop"));
        const auto input =
            QJsonDocument(model.Requests.first()["input"].toArray()).toJson();
        QVERIFY(input.contains("main") &&
                input.contains("What does this mean?"));
        QVERIFY(!input.contains("Keep my draft.") && !input.contains("Only"));
        QVERIFY(!workspace.running());
        model.respond(0, test::answer("A separate **answer**."));
        QTRY_VERIFY(find("quoteFollowUp"));
        QTRY_VERIFY(badge() && badge()->property("text").toString() == "1");
        QCOMPARE(window->size(), size);
        QCOMPARE(workspace.sideChat()->id(), sideId);
        QCOMPARE(workspace.sideChats().size(), 1);
        QCOMPARE(workspace.messages().size(), count);
        QCOMPARE(main->property("text").toString(), "Keep my draft.");
        QCOMPARE(main->property("cursorPosition").toInt(), 4);
        QVERIFY(workspace.draftContext().isEmpty());
        captureSheet(*window, engine, appearance, "passage-follow-up");
        question->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!find("passageThread"));
        QVERIFY(find("conversationMap"));
        main->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_L,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(find("conversationMapSearch") &&
                    find("conversationMapSearch")->hasActiveFocus());
        find("conversationMapSearch")->setProperty("text", "what mean");
        QTRY_COMPARE(find("conversationMapRows")->property("count").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(find("quoteFollowUp"));
        QVERIFY(QMetaObject::invokeMethod(find("quoteFollowUp"), "click"));
        QTRY_COMPARE(workspace.draftContext().size(), 1);
        QCOMPARE(workspace.draftContext().first().toMap()["text"].toString(),
                 "A separate **answer**.");
        QCOMPARE(main->property("text").toString(), "Keep my draft.");
        QCOMPARE(model.Requests.size(), 1);

        // Both sessions mention the same saved selection. A map search
        // should neither switch sessions on hover nor consume the draft.
        workspace.removeContext(0);
        const auto project = workspace.activeId();
        const auto original = workspace.activeProject()["sessionId"].toString();
        const auto send = [&](const QString &prompt) {
          const int request = model.Requests.size();
          workspace.attachSelection("每一步都向下取整", "笔记", false);
          workspace.setDraft(prompt);
          QVERIFY(workspace.sendRequest(""));
          QTRY_COMPARE(model.Requests.size(), request + 1);
          model.respond(request, test::answer("记录已保存。"));
          QTRY_VERIFY(!workspace.running());
        };
        send("取整的顺序");
        QVERIFY(workspace.renameSession(project, original, "",
                                        "每周例会 · 取整的顺序"));
        QVERIFY(workspace.createSession(project));
        const auto other = workspace.activeProject()["sessionId"].toString();
        send("最后一步有什么不同？");
        main->forceActiveFocus();
        main->setProperty("text", "未发送");
        QTest::keyClick(window, Qt::Key_L,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(find("mapRelatedChats"));
        QVERIFY(QMetaObject::invokeMethod(find("mapRelatedChats"), "click"));
        QTRY_VERIFY(find("conversationMapRows") &&
                    find("conversationMapRows")->property("count").toInt() ==
                        1);
        QCOMPARE(workspace.activeProject()["sessionId"].toString(), other);
        QCOMPARE(main->property("text").toString(), "未发送");
        captureSheet(*window, engine, appearance, "related-chats");
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(workspace.activeProject()["sessionId"].toString(),
                     original);
        QVERIFY(workspace.selectSession(project, other));
        QTRY_COMPARE(main->property("text").toString(), "未发送");
        QCOMPARE(model.Requests.size(), 3);
        return;
      }
      if (check == WindowCheck::ObjectApproval) {
        // Exercise both QML bindings through the real workspace client.
        // A single decline in the main chat must still prompt in its side chat.
        for (const auto *name : {"Notes.exe", "Layout.dll"}) {
          QFile file(directory.filePath(name));
          QVERIFY(file.open(QIODevice::WriteOnly));
          QCOMPARE(file.write("fixture"), 7);
        }
        workspace.addObject(directory.filePath("Notes.exe"));
        QTRY_VERIFY(!workspace.selectedObjectId().isEmpty());
        const QJsonObject arguments{
            {"source_object_id", workspace.selectedObjectId()},
            {"path", "Layout.dll"},
            {"reason", "排版时需要读取这份文件。"}};
        const auto click = [&](const char *name) {
          QTRY_VERIFY2(find(name), name);
          QVERIFY(waitForFrame(*window));
          const auto *item = find(name);
          QVERIFY(item && item->isEnabled());
          QTest::mouseClick(
              window, Qt::LeftButton, {},
              item->mapToScene(item->boundingRect().center()).toPoint());
        };
        for (const bool side : {false, true}) {
          auto *editor = find(side ? "sideChatComposer" : "requestComposer");
          QVERIFY(editor);
          const auto before = model.Requests.size();
          editor->forceActiveFocus();
          editor->setProperty("text", side ? "再确认一下排版依赖。"
                                           : "文档排版用到了哪些文件？");
          QTest::keyClick(window, Qt::Key_Return);
          QTRY_COMPARE(model.Requests.size(), before + 1);
          model.respond(
              before,
              {{"type", "function_call"},
               {"call_id", side ? "side" : "main"},
               {"name", "add_analysis_object"},
               {"arguments", QString::fromUtf8(QJsonDocument(arguments).toJson(
                                 QJsonDocument::Compact))}});
          QTRY_COMPARE(workspace.analysisObjectApprovals().size(), 1);
          const auto request =
              workspace.analysisObjectApprovals().first().toMap();
          QCOMPARE(!request["sideChatId"].toString().isEmpty(), side);
          QTRY_VERIFY(find("analysisObjectOptions"));
          editor->setProperty("text", "保留这份草稿");
          click("analysisObjectOptions");
          QTRY_VERIFY(find("denyProjectObjects"));
          captureSheet(*window, engine, appearance,
                       side ? "side-approval" : "main-approval");
          if (!side)
            QTest::keyClick(window, Qt::Key_Escape);
          click(side ? "denyProjectObjects" : "denyAnalysisObject");
          QTRY_VERIFY(workspace.analysisObjectApprovals().isEmpty());
          QCOMPARE(workspace.activeProject()["objectApprovalMode"].toString(),
                   side ? "deny" : "inherit");
          QVERIFY(!workspace.autoAddAnalysisObjects());
          QTRY_COMPARE(model.Requests.size(), before + 2);
          model.respond(before + 1, test::answer("只使用已添加的文件。"));
          QTRY_VERIFY(!editor->property("chatRunning").toBool());
          QCOMPARE(editor->property("text").toString(), "保留这份草稿");
        }
        return;
      }
      if (check == WindowCheck::Queue) {
        for (const bool side : {false, true}) {
          auto *chat = side ? workspace.sideChat() : nullptr;
          auto *editor = find(side ? "sideChatComposer" : "requestComposer");
          const auto send = [&] {
            return find(side ? "sideSend" : "requestSend");
          };
          const auto steer = [&] {
            return find(side ? "sideSteer" : "requestSteer");
          };
          const auto queue = [&] {
            return find(side ? "sideQueue" : "requestQueue");
          };
          const auto stop = [&] {
            return find(side ? "sideStop" : "requestStop");
          };
          const auto pending = [&] {
            return chat ? chat->pendingInputs() : workspace.pendingInputs();
          };
          const auto click = [&](QQuickItem *item) {
            QVERIFY(waitForFrame(*window));
            QVERIFY(item && item->isEnabled());
            QTest::mouseClick(
                window, Qt::LeftButton, {},
                item->mapToScene(item->boundingRect().center()).toPoint());
          };
          QVERIFY(editor && send() && !queue() && !steer() && !stop());
          const auto before = model.Requests.size();
          editor->forceActiveFocus();
          editor->setProperty("text", "整理这周的工作笔记。");
          QTest::keyClick(window, Qt::Key_Return);
          QTRY_COMPARE(model.Requests.size(), before + 1);
          QTRY_VERIFY(editor->property("canSteer").toBool() &&
                      !editor->property("sending").toBool());
          const auto run = editor->property("runId").toString();
          const QString later = "再写一份下周的会议邀请。";
          const QString correction = "按日期排序。";
          const QString draft = "每条只写一句。";
          editor->setProperty("text", "第一行");
          QTest::keyClick(window, Qt::Key_Return, Qt::ShiftModifier);
          QTRY_COMPARE(editor->property("lineCount").toInt(), 2);
          QVERIFY(pending().isEmpty() && !editor->property("sending").toBool());
          editor->setProperty("text", later);
          captureSheet(*window, engine, appearance,
                       side ? "side-send" : "main-send");
          // Let the layout assign a width before checking the full captions.
          QVERIFY(waitForFrame(*window));
          QVERIFY(queue() && steer() && stop() && !send());
          QVERIFY(stop()->property("primary").toBool());
          QCOMPARE(queue()->property("text").toString(), "排到下一轮");
          QCOMPARE(steer()->property("text").toString(), "补充当前任务");
          QVERIFY(queue()->property("enterAction").toBool());
          QVERIFY(!steer()->property("enterAction").toBool());
          auto *box = editor->property("commandAnchor").value<QQuickItem *>();
          QVERIFY(box);
          const auto left =
              steer()->mapRectToItem(box, steer()->boundingRect());
          const auto right =
              queue()->mapRectToItem(box, queue()->boundingRect());
          QCOMPARE(left.center().y(), right.center().y());
          QVERIFY(left.left() >= 0 && left.right() <= right.left());
          QVERIFY(right.bottom() < 0 && right.right() <= box->width());
          QCOMPARE(right.right(), box->width());
          if (side) {
            // Keep both verbs usable in the smallest rail with a large
            // interface font, even for substantially longer translations.
            const auto original = appearance.preferences();
            auto compact = original;
            compact["interfacePx"] = 20;
            compact["detailsWidth"] = 312;
            compact["language"] = "de";
            compact["theme"] = "light";
            QCOMPARE(appearance.save(compact), QString{});
            engine.retranslate();
            QVERIFY(waitForFrame(*window));
            QVERIFY(waitForFrame(*window));
            for (auto *button : {queue(), steer()}) {
              QVERIFY(button && !button->property("text").toString().isEmpty());
              const auto rect =
                  button->mapRectToItem(box, button->boundingRect());
              QVERIFY(rect.left() >= 0 && rect.right() <= box->width());
            }
            const auto path =
                qEnvironmentVariable("NEVERD_HARNESS_UI_CAPTURES");
            if (!path.isEmpty())
              QVERIFY(window->grabWindow().save(path + "/side-narrow-de.png"));
            QCOMPARE(appearance.save(original), QString{});
            engine.retranslate();
            QVERIFY(waitForFrame(*window));
          }
          if (side)
            click(queue());
          else
            QTest::keyClick(window, Qt::Key_Return);
          QTRY_COMPARE(pending().size(), 1);
          QTRY_VERIFY(!editor->property("sending").toBool());
          QCOMPARE(editor->property("text").toString(), QString{});
          QVERIFY(editor->hasActiveFocus());
          QVERIFY(!queue() && !steer() && stop());
          QCOMPARE(pending().first().toMap()["text"], later);
          editor->setProperty("text", correction);
          QTest::keyClick(window, Qt::Key_Return);
          QTRY_COMPARE(pending().size(), 2);
          QTRY_VERIFY(!editor->property("sending").toBool());
          QCOMPARE(model.Requests.size(), before + 1);
          editor->setProperty("text", draft);
          QTRY_VERIFY(queue() && queue()->property("enterAction").toBool());
          captureSheet(*window, engine, appearance,
                       side ? "side-queue" : "main-queue");
          QTRY_VERIFY(find("steerQueuedInput-1"));
          click(find("steerQueuedInput-1"));
          QTRY_COMPARE(model.Requests.size(), before + 2);
          QCOMPARE(editor->property("runId").toString(), run);
          QCOMPARE(editor->property("text"), draft);
          QCOMPARE(pending().size(), 1);
          const auto active = QJsonDocument(model.Requests.last()).toJson();
          QVERIFY(active.contains(correction.toUtf8()));
          QVERIFY(!active.contains(later.toUtf8()));
          QVERIFY(!active.contains(draft.toUtf8()));
          model.respond(before + 1, test::answer("已按日期整理。"));
          QTRY_COMPARE(model.Requests.size(), before + 3);
          QTRY_VERIFY(editor->property("runId").toString() != run);
          QVERIFY(QJsonDocument(model.Requests.last())
                      .toJson()
                      .contains(later.toUtf8()));
          model.respond(before + 2, test::answer("会议邀请已写好。"));
          QTRY_VERIFY(!editor->property("chatRunning").toBool());
          QVERIFY(pending().isEmpty() && !queue() && !steer() && send() &&
                  !stop());
          QCOMPARE(editor->property("text"), draft);
        }
        if (!qEnvironmentVariableIsEmpty("NEVERD_HARNESS_UI_CAPTURES")) {
          auto *editor = find("requestComposer");
          editor->forceActiveFocus();
          editor->setProperty("text", "/settings");
          QTest::keyClick(window, Qt::Key_Return);
          QTRY_VERIFY(find("settingsFollowUp"));
          captureSheet(*window, engine, appearance, "enter-settings");
        }
        return;
      }
      auto prefs = appearance.preferences();
      prefs["followUp"] = "steer";
      QCOMPARE(appearance.save(prefs), QString{});
      for (const bool side : {false, true}) {
        auto *chat = side ? workspace.sideChat() : nullptr;
        auto *editor = find(side ? "sideChatComposer" : "requestComposer");
        QVERIFY(editor);
        const auto send = [&](const QString &text,
                              Qt::KeyboardModifiers modifiers = {}) {
          editor->forceActiveFocus();
          editor->setProperty("text", text);
          QTest::keyClick(window, Qt::Key_Return, modifiers);
        };
        const auto messages = [&] {
          return chat ? chat->messages() : workspace.messages();
        };
        send("整理这周的工作笔记。");
        QCOMPARE(editor->property("text").toString(), QString{});
        QTRY_VERIFY(chat ? chat->running() : workspace.running());
        QTRY_VERIFY(!editor->property("sending").toBool());
        const auto count = messages().size();
        QTRY_VERIFY(editor->property("canSteer").toBool());
        send("按时间排列。");
        QCOMPARE(editor->property("text").toString(), QString{});
        QTRY_COMPARE(messages().size(), count + 1);
        QTRY_VERIFY(!editor->property("sending").toBool());
        QCOMPARE(messages().last().toMap()["inputKind"], "steer");
        QTRY_COMPARE(messages().last().toMap()["status"], "saved");
        QVERIFY(!find("queuedInputs"));
        send("只保留三条。", Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(find("steerQueuedInput-0"));
        // The row can appear before the queue receipt unlocks the editor.
        QTRY_VERIFY(!editor->property("sending").toBool());
        // ListView can create the first delegate while the queue is still
        // 0 x 0. Track the rendered button across the subsequent draft edit,
        // not a provisional delegate from before the first layout.
        QVERIFY(waitForFrame(*window));
        const auto *queue = find("queuedInputs");
        QVERIFY(queue && !queue->boundingRect().isEmpty());
        QPointer<QQuickItem> button = find("steerQueuedInput-0");
        QVERIFY(button && !button->boundingRect().isEmpty());
        editor->setProperty("text", "用简短的句子。");
        QVERIFY(waitForFrame(*window));
        QVERIFY(button && button == find("steerQueuedInput-0"));
        QTest::mouseClick(
            window, Qt::LeftButton, {},
            button->mapToScene(button->boundingRect().center()).toPoint());
        QTRY_VERIFY(!find("steerQueuedInput-0"));
        QCOMPARE(editor->property("text"), "用简短的句子。");
        QCOMPARE(messages().size(), count + 2);
        QCOMPARE(messages().last().toMap()["inputKind"], "steer");
        QVERIFY(waitForFrame(*window));
        auto *primary = find(side ? "sideSteer" : "requestSteer");
        QVERIFY(primary);
        QCOMPARE(primary->property("glyph"), "comment");
        QVERIFY(primary->property("enterAction").toBool());
        if (!side)
          captureSheet(*window, engine, appearance, "enter-steer");
        QTest::mouseClick(
            window, Qt::LeftButton, {},
            primary->mapToScene(primary->boundingRect().center()).toPoint());
        QTRY_COMPARE(messages().size(), count + 3);
        QCOMPARE(messages().last().toMap()["inputKind"], "steer");
        QTRY_VERIFY(editor->property("text").toString().isEmpty());
        QVERIFY(!find("queuedInputs"));
      }
      // Live input is shown immediately, but only the resumed main
      // request can answer it. Keep the neighbouring conversation busy.
      const QString change = "别查了";
      const QString reply = "好的，已停止。";
      // Explicit overrides must not become the next Enter action.
      prefs["followUp"] = "queue";
      QCOMPARE(appearance.save(prefs), QString{});
      for (const bool mouse : {false, true}) {
        if (mouse) {
          for (auto *name : {"requestComposer", "sideChatComposer"}) {
            auto *editor = find(name);
            QVERIFY(editor);
            editor->forceActiveFocus();
            editor->setProperty("text", "整理下周的工作笔记。");
            QTest::keyClick(window, Qt::Key_Return);
          }
        }
        QTRY_VERIFY(workspace.running() && workspace.sideChat()->running());
        for (const bool side : {mouse, !mouse}) {
          auto *chat = side ? workspace.sideChat() : nullptr;
          auto *editor = find(side ? "sideChatComposer" : "requestComposer");
          QVERIFY(editor);
          const auto running = [&] {
            return chat ? chat->running() : workspace.running();
          };
          const auto messages = [&] {
            return chat ? chat->messages() : workspace.messages();
          };
          editor->forceActiveFocus();
          QTRY_VERIFY(running() && editor->property("canSteer").toBool());
          QTRY_VERIFY(!editor->property("sending").toBool());
          const auto count = messages().size();
          const auto run = editor->property("runId").toString();
          QVERIFY(!run.isEmpty());
          auto *transcript =
              editor->property("transcript").value<QQuickItem *>();
          QVERIFY(transcript);
          const auto before = model.Requests.size();
          editor->setProperty("text", change);
          QElapsedTimer timer;
          timer.start();
          if (mouse) {
            QVERIFY(waitForFrame(*window));
            auto *button = find(side ? "sideSteer" : "requestSteer");
            QVERIFY(button && button->isEnabled());
            QCOMPARE(button->property("glyph"), "comment");
            QVERIFY(!button->property("enterAction").toBool());
            timer.restart();
            QTest::mouseClick(
                window, Qt::LeftButton, {},
                button->mapToScene(button->boundingRect().center()).toPoint());
          } else {
            QTest::keyClick(window, Qt::Key_Return, Qt::AltModifier);
          }
          QCOMPARE(editor->property("text").toString(), QString{});
          const auto list = engine.newQObject(transcript);
          const auto rows = list.property("messages");
          const int index = rows.property("length").toInt() - 2;
          QVERIFY(index >= 0);
          QCOMPARE(rows.property(index).property("text").toString(), change);
          QCOMPARE(rows.property(index + 1).property("runId").toString(), run);
          const auto staged = timer.elapsed();
          QVERIFY(waitForFrame(*window));
          if (!qEnvironmentVariableIsEmpty("NEVERD_HARNESS_UI_CAPTURES"))
            qInfo() << "live input: side" << side << "mouse" << mouse
                    << "staged ms" << staged << "frame ms" << timer.elapsed();
          QTRY_COMPARE(messages().size(), count + 1);
          QTRY_VERIFY(!editor->property("sending").toBool());
          QCOMPARE(messages().last().toMap()["inputKind"], "steer");
          QCOMPARE(messages().last().toMap()["text"], change);
          QCOMPARE(list.property("messages").property("length").toInt(),
                   index + 2);
          const auto matchingRequest = [&]() {
            if (model.Requests.size() <= before)
              return false;
            const auto input = model.Requests.last()["input"].toArray();
            return !input.isEmpty() && QJsonDocument(input.last().toObject())
                                           .toJson()
                                           .contains(change.toUtf8());
          };
          QTRY_VERIFY(matchingRequest());
          QVERIFY(running());
          QCOMPARE(editor->property("runId").toString(), run);
          if (!mouse && !side)
            captureSheet(*window, engine, appearance, "update-received");
          const auto requests = model.Requests.size();
          model.respond(requests - 1, test::answer(reply));
          QTRY_VERIFY(!running());
          QTRY_VERIFY(!editor->property("chatRunning").toBool());
          QCOMPARE(model.Requests.size(), requests);
          QCOMPARE(messages().size(), count + 1);
          QVERIFY(chat ? chat->pendingInputs().isEmpty()
                       : workspace.pendingInputs().isEmpty());
          QTRY_COMPARE(list.property("messages")
                           .property(index + 1)
                           .property("status")
                           .toString(),
                       "succeeded");
          const auto answer = list.property("messages").property(index + 1);
          QCOMPARE(answer.property("text").toString(), reply);
          QCOMPARE(answer.property("runId").toString(), run);
        }
        QVERIFY(!workspace.running() && !workspace.sideChat()->running());
      }
      captureSheet(*window, engine, appearance, "stopped-composers");

      // Both transcripts reorder updates above the answer. Editing one
      // must still address its stored ID, without starting another turn.
      for (const bool side : {false, true}) {
        auto *chat = side ? workspace.sideChat() : nullptr;
        auto *composer = find(side ? "sideChatComposer" : "requestComposer");
        QVERIFY(composer);
        auto *transcript =
            composer->property("transcript").value<QQuickItem *>();
        QVERIFY(transcript);
        const auto messages = [&] {
          return chat ? chat->messages() : workspace.messages();
        };
        const auto before = messages();
        const auto id = before.last().toMap()["id"].toString();
        const auto requests = model.Requests.size();
        const auto pencil = [&] {
          return visibleItem(transcript, "editMessage:" + id);
        };
        const auto edit = [&] {
          return visibleItem(transcript, "messageEditor");
        };
        composer->setProperty("text", "保留这份草稿");
        composer->setProperty("cursorPosition", 3);
        QTRY_VERIFY(pencil() && pencil()->isEnabled());
        pencil()->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY(pencil() && pencil()->opacity() == 1.0);
        captureSheet(*window, engine, appearance,
                     side ? "side-update-actions" : "update-actions");
        QTRY_VERIFY(pencil() && pencil()->isEnabled());
        QTest::mouseClick(
            window, Qt::LeftButton, {},
            pencil()->mapToScene(pencil()->boundingRect().center()).toPoint());
        QTRY_VERIFY(edit() && edit()->hasActiveFocus());
        QCOMPARE(edit()->property("text").toString(), change);
        const auto resend = [&] {
          return visibleItem(transcript, "resendMessage");
        };
        QTRY_VERIFY(resend() && resend()->isEnabled());
        QVERIFY(resend()->property("primary").toBool());
        edit()->setProperty("text", "请暂停整理。");
        captureSheet(*window, engine, appearance,
                     side ? "side-update-edit" : "update-edit");
        QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
        QTRY_VERIFY(!edit());
        QTRY_COMPARE(messages().last().toMap()["text"].toString(),
                     "请暂停整理。");
        QVERIFY(messages().last().toMap()["edited"].toBool());
        QCOMPARE(messages().sliced(0, before.size() - 1),
                 before.sliced(0, before.size() - 1));
        QCOMPARE(composer->property("text").toString(), "保留这份草稿");
        QCOMPARE(composer->property("cursorPosition").toInt(), 3);
        QCOMPARE(model.Requests.size(), requests);
        // The answer's edit command should not skip the last accepted
        // update and silently go back to the original question instead.
        QVERIFY(before.size() >= 3);
        const auto answerId =
            before.at(before.size() - 2).toMap()["id"].toString();
        auto *more = visibleItem(transcript, "messageActions:" + answerId);
        QVERIFY(more && QMetaObject::invokeMethod(more, "click"));
        QTRY_VERIFY(find("editReplyQuestion"));
        QVERIFY(QMetaObject::invokeMethod(find("editReplyQuestion"), "click"));
        QTRY_VERIFY(edit() && edit()->hasActiveFocus());
        QCOMPARE(edit()->property("text").toString(), "请暂停整理。");
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!edit());
        auto *arrow = visibleItem(transcript, "sendFromHere:" + id);
        QVERIFY(arrow && arrow->isEnabled());
        arrow->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(edit() && edit()->hasActiveFocus());
        QCOMPARE(edit()->property("text").toString(), "请暂停整理。");
        const auto length = edit()->property("length").toInt();
        QTest::keyClick(window, Qt::Key_Return, Qt::ShiftModifier);
        QTRY_VERIFY(edit() && edit()->property("length").toInt() > length);
        QCOMPARE(model.Requests.size(), requests);
        const QString revision = "只列出周五的任务。";
        edit()->setProperty("text", revision);
        QVERIFY(resend() && resend()->isEnabled());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(model.Requests.size(), requests + 1);
        const auto input =
            QJsonDocument(model.Requests.last()["input"].toArray()).toJson();
        QVERIFY(input.contains(revision.toUtf8()));
        QVERIFY(!input.contains("请暂停整理。"));
        QVERIFY(!input.contains("保留这份草稿"));
        model.respond(requests, test::answer("周五提交初稿。"));
        QTRY_VERIFY(!(chat ? chat->running() : workspace.running()));
        QTRY_COMPARE(messages().size(), before.size());
        const auto answer = messages().at(before.size() - 2).toMap();
        const auto current = answer["id"].toString();
        QVERIFY(current != answerId);
        QCOMPARE(messages().last().toMap()["text"].toString(), revision);
        const auto previous = [&] {
          return visibleItem(transcript, "previousAnswer:" + current);
        };
        QTRY_VERIFY(previous() && previous()->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(previous(), "click"));
        QTRY_COMPARE(messages().last().toMap()["id"].toString(), id);
        QCOMPARE(messages().last().toMap()["text"].toString(), "请暂停整理。");
        QCOMPARE(composer->property("text").toString(), "保留这份草稿");
        QCOMPARE(composer->property("cursorPosition").toInt(), 3);
        QCOMPARE(model.Requests.size(), requests + 1);
        composer->setProperty("text", "");
      }

      // Images must wait for a new turn even when the saved action is Steer.
      prefs["followUp"] = "steer";
      QCOMPARE(appearance.save(prefs), QString{});
      QImage image(8, 8, QImage::Format_RGB32);
      image.fill(Qt::blue);
      const auto file = directory.filePath("draft.png");
      QVERIFY(image.save(file));
      // A command is a real interrupt. It must not be delivered to the
      // model as another update, even while a response is held open.
      for (const bool side : {false, true}) {
        auto *chat = side ? workspace.sideChat() : nullptr;
        auto *editor = find(side ? "sideChatComposer" : "requestComposer");
        QVERIFY(editor);
        const auto before = model.Requests.size();
        editor->forceActiveFocus();
        editor->setProperty("text", "Write a list.");
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(model.Requests.size(), before + 1);
        QTRY_VERIFY(editor->property("canSteer").toBool() &&
                    !editor->property("sending").toBool());
        QVERIFY(images.files({QUrl::fromLocalFile(file)}, side));
        // The CLI updates the draft before the deferred QML notification.
        QTRY_VERIFY(editor->property("hasImages").toBool());
        auto *queue = find(side ? "sideQueue" : "requestQueue");
        QVERIFY(queue && queue->isEnabled() &&
                queue->property("enterAction").toBool());
        QVERIFY(!find(side ? "sideSteer" : "requestSteer"));
        QTest::keyClick(window, Qt::Key_Return, Qt::AltModifier);
        QVERIFY(!editor->property("sending").toBool());
        QVERIFY(editor->property("hasImages").toBool());
        QTest::keyClick(window, Qt::Key_Return);
        const auto pending = [&] {
          return chat ? chat->pendingInputs() : workspace.pendingInputs();
        };
        QTRY_COMPARE(pending().size(), 1);
        QTRY_VERIFY(!editor->property("sending").toBool());
        QVERIFY(!find("steerQueuedInput-0"));
        QCOMPARE(model.Requests.size(), before + 1);
        const auto id = pending().first().toMap()["id"].toString();
        if (chat)
          chat->discardQueuedInput(id);
        else
          workspace.discardQueuedInput(id);
        QTRY_VERIFY(pending().isEmpty());
        editor->setProperty("text", "/stop");
        QVERIFY(!find(side ? "sideQueue" : "requestQueue"));
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!editor->property("chatRunning").toBool());
        const auto items = chat ? chat->messages() : workspace.messages();
        QCOMPARE(items.last().toMap()["status"], "cancelled");
        QCOMPARE(model.Requests.size(), before + 1);
        QCOMPARE(editor->property("text").toString(), QString{});
      }

      // A removed object rejects the operation. Retract only its local
      // preview and leave the exact editor text and insertion point.
      auto *editor = find("requestComposer");
      QVERIFY(editor);
      const auto count = workspace.messages().size();
      const auto requests = model.Requests.size();
      const QString unsent = "  未发送的草稿 🗒\n下一行。  ";
      editor->forceActiveFocus();
      editor->setProperty("targetObjectId", "removed-object");
      editor->setProperty("text", unsent);
      QVERIFY(QMetaObject::invokeMethod(editor, "select", Q_ARG(int, 8),
                                        Q_ARG(int, 4)));
      QSignalSpy receipts(&workspace, &WorkspaceClient::inputSettled);
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_COMPARE(receipts.size(), 1);
      QVERIFY(!receipts.first().last().toBool());
      QTRY_COMPARE(editor->property("text").toString(), unsent);
      QVERIFY(!editor->property("readOnly").toBool());
      QCOMPARE(editor->property("cursorPosition").toInt(), 4);
      QCOMPARE(editor->property("selectionEnd").toInt(), 8);
      QCOMPARE(workspace.messages().size(), count);
      QCOMPARE(model.Requests.size(), requests);

      // Switch before the failed ticket settles in QML. A late receipt
      // must never restore the previous editor into another session.
      const auto project = workspace.activeId();
      const auto original = workspace.activeProject()["sessionId"].toString();
      // Avoid spinning the event loop between key press and release.
      // Trigger the same submission synchronously to control the ordering.
      QVERIFY(QMetaObject::invokeMethod(editor, "submitRequested",
                                        Qt::DirectConnection));
      QVERIFY(editor->property("sending").toBool());
      QVERIFY(workspace.createSession(project));
      QTRY_COMPARE(receipts.size(), 2);
      QVERIFY(!receipts.last().last().toBool());
      QTRY_VERIFY(editor->property("text").toString().isEmpty());
      QVERIFY(!editor->property("sending").toBool());
      editor->setProperty("text", "Other draft");
      QVERIFY(workspace.selectSession(project, original));
      QTRY_COMPARE(editor->property("text").toString(), unsent);
      QCOMPARE(workspace.messages().size(), count);
      QCOMPARE(model.Requests.size(), requests);
      return;
    }
    if (check == WindowCheck::Memory) {
      const auto find = [&](const char *id) {
        return visibleItem(window->contentItem(), id);
      };
      const auto click = [window](QQuickItem *item) {
        // A new rail / repeater item becomes visible before its first
        // layout pass. Hit the face where the user actually sees it.
        QVERIFY(waitForFrame(*window));
        const auto center =
            item->mapToScene(item->boundingRect().center()).toPoint();
        QVERIFY(window->contentItem()->contains(center));
        QTest::mouseClick(window, Qt::LeftButton, {}, center);
      };
      auto *composer = find("requestComposer");
      QVERIFY(composer);
      composer->setProperty("text", "Keep this draft");
      QVERIFY(QMetaObject::invokeMethod(
          window, "openSide", Q_ARG(QVariant, QStringLiteral("memory")),
          Q_ARG(QVariant, QString{})));
      QTRY_VERIFY(find("memoryAddProject"));
      click(find("memoryAddProject"));
      QTRY_VERIFY(find("memoryEditor"));
      auto *editor = find("memoryEditor");
      QTRY_VERIFY(editor->hasActiveFocus());
      const auto note = QStringLiteral("Keep <b>literal</b> & %1.\nNext line.");
      QVERIFY(find("memorySave") && !find("memorySave")->isEnabled());
      QTest::keyClick(window, Qt::Key_X);
      QCOMPARE(editor->property("text").toString(), "x");
      QVERIFY(find("memorySave")->isEnabled());
      QInputMethodEvent preedit("mo", {});
      QCoreApplication::sendEvent(editor, &preedit);
      QVERIFY(!find("memorySave")->isEnabled());
      QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
      QVERIFY(find("memoryEditor"));
      QVERIFY(workspace.projectMemory().isEmpty());
      QInputMethodEvent finished;
      QCoreApplication::sendEvent(editor, &finished);
      editor->setProperty("text", note);
      QVERIFY(find("memorySave")->isEnabled());
      click(find("memorySave"));
      QTRY_VERIFY(!find("memoryEditor") && find("memoryEdit"));
      QVERIFY(!find("memorySource"));
      // A note without a title already has a manual-entry caption.
      QVERIFY(!find("memoryTitle"));
      click(find("memoryEdit"));
      QTRY_VERIFY(find("memoryEditor") &&
                  find("memoryEditor")->hasActiveFocus());
      QCOMPARE(editor->property("text").toString(), note);
      QTest::keyClick(window, Qt::Key_X);
      QVERIFY(editor->property("text").toString() != note);
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("memoryEditor"));
      QCOMPARE(workspace.projectMemory().size(), 1);
      QCOMPARE(workspace.projectMemory().first().toMap()["text"].toString(),
               note);

      // Return still adds a line. Only modified Return confirms an enabled
      // Save, and it must not reach the composer behind the sheet.
      click(find("memoryEdit"));
      QTRY_VERIFY(find("memoryEditor") && editor->hasActiveFocus());
      editor->setProperty("text", "");
      QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
      QVERIFY(find("memoryEditor"));
      QCOMPARE(editor->property("text").toString(), QString{});
      QTest::keyClick(window, Qt::Key_A);
      QTest::keyClick(window, Qt::Key_Return);
      QTest::keyClick(window, Qt::Key_B);
      QCOMPARE(editor->property("text").toString(), "a\nb");
      QTest::keyClick(window, Qt::Key_Enter,
                      Qt::ControlModifier | Qt::KeypadModifier);
      QTRY_VERIFY(!find("memoryEditor"));
      QCOMPARE(workspace.projectMemory().first().toMap()["text"].toString(),
               "a\nb");
      QCOMPARE(composer->property("text").toString(), "Keep this draft");
      return;
    }
    if (check == WindowCheck::Shortcuts) {
      const auto find = [&](const char *id) {
        return visibleItem(window->contentItem(), id);
      };
      auto *main = find("requestComposer");
      auto *side = find("sideChatComposer");
      QVERIFY(main && side);
      main->setProperty("text", "Main notes");
      side->setProperty("text", "Side notes");
      for (auto *editor : {main, side}) {
        editor->forceActiveFocus();
        QVERIFY(QMetaObject::invokeMethod(editor, "select", Q_ARG(int, 1),
                                          Q_ARG(int, 4)));
        const auto selected = editor->property("selectedText");
        QVERIFY(!selected.toString().isEmpty());
        QTest::keyClick(window, Qt::Key_Slash, Qt::ControlModifier);
        QTRY_VERIFY(find("shortcutSearch"));
        auto *search = find("shortcutSearch");
        auto *list = find("shortcutList");
        QVERIFY(list && search->hasActiveFocus());
        QVERIFY(search->property("text").toString().isEmpty());
        const auto allRows = list->property("count").toInt();
        QTest::keyClick(window, Qt::Key_PageDown);
        QTRY_VERIFY(list->property("contentY").toReal() >
                    list->property("originY").toReal());
        search->setProperty("text", "no such shortcut");
        QTRY_COMPARE(list->property("count").toInt(), 0);
        QVERIFY(find("shortcutEmpty"));
        auto *clear = visibleItem(search, "clearSearch");
        QVERIFY(clear && waitForFrame(*window));
        QTest::mouseClick(
            window, Qt::LeftButton, {},
            clear->mapToScene(clear->boundingRect().center()).toPoint());
        QTRY_COMPARE(list->property("count").toInt(), allRows);
        QVERIFY(search->hasActiveFocus() && !find("shortcutEmpty"));
        QTRY_COMPARE(list->property("contentY"), list->property("originY"));
        search->setProperty("text", "commands");
        QTRY_COMPARE(list->property("count").toInt(), 1);
        QTRY_VERIFY(find("shortcut:Ctrl+Shift+P"));
        // An empty composer also routes keys to prompt history and the
        // transcript. Explain these in both main and side chat.
        search->setProperty("text", "Ctrl + Up");
        QTRY_COMPARE(list->property("count").toInt(), 1);
        QTRY_VERIFY(find("shortcut:Ctrl+Up"));
        search->setProperty("text", "PgDown");
        QTRY_VERIFY(find("shortcut:PgDown"));
        // A literal slash is part of the binding, not an alternative.
        search->setProperty("text", "Ctrl+/");
        QTRY_VERIFY(find("shortcut:Ctrl+/"));
        QVERIFY(!visibleItem(find("shortcut:Ctrl+/"), "shortcutAlternate"));
        search->setProperty("text", "Ctrl+L");
        QTRY_VERIFY(find("shortcut:Ctrl+L"));
        auto *row = find("shortcut:Ctrl+L");
        auto *primary = visibleItem(row, "shortcutPrimary");
        auto *other = visibleItem(row, "shortcutAlternate");
        auto *track = visibleItem(row, "shortcutTrack");
        QVERIFY(primary && other && track);
        QCOMPARE(primary->property("text").toString(),
                 workspace.shortcutText("Ctrl+L"));
#ifdef Q_OS_MACOS
        const auto alternate = workspace.shortcutText("Meta+G");
#else
        const auto alternate = workspace.shortcutText("Ctrl+G");
#endif
        QCOMPARE(other->property("text").toString(), alternate);
        const auto hitInk = primary->property("color");
        const auto quietInk = other->property("color");
        QVERIFY(hitInk != quietInk);
        // A Label's boundingRect describes the glyphs, not the padded keycap.
        const auto frame = [](QQuickItem *item) {
          return item->mapRectToScene(QRectF(QPointF(), item->size()));
        };
        QTest::mouseMove(window, frame(search).center().toPoint());
        QTRY_COMPARE(track->opacity(), 0.0);
        QTRY_VERIFY(frame(row).contains(frame(primary)) &&
                    frame(row).contains(frame(other)));
        const auto firstCap = frame(primary);
        const auto secondCap = frame(other);
        QVERIFY(!firstCap.intersects(secondCap));
        QCOMPARE(firstCap.height(), secondCap.height());
        QTest::mouseMove(window, secondCap.center().toPoint());
        QTRY_COMPARE(track->opacity(), 1.0);
        QCOMPARE(frame(primary), firstCap);
        QCOMPARE(frame(other), secondCap);
        QVERIFY(search->hasActiveFocus());
        QTest::mouseMove(window, frame(search).center().toPoint());
        QTRY_COMPARE(track->opacity(), 0.0);
        search->setProperty("text", alternate);
        QTRY_VERIFY(find("shortcut:Ctrl+L"));
        row = find("shortcut:Ctrl+L");
        primary = visibleItem(row, "shortcutPrimary");
        other = visibleItem(row, "shortcutAlternate");
        QVERIFY(primary && other);
        QCOMPARE(primary->property("color"), quietInk);
        QCOMPARE(other->property("color"), hitInk);
        // Narrow a shared binding by context. A key still has to match
        // as a chord: Ctrl+S is not a prefix search for Ctrl+Shift.
        search->setProperty("text", "reading Ctrl + F");
        QTRY_COMPARE(list->property("count").toInt(), 1);
        QTRY_VERIFY(find("shortcut:Ctrl+F"));
        QVERIFY(find("shortcutGroup") && find("shortcutAction") &&
                find("shortcutPrimary"));
        QCOMPARE(find("shortcutGroup")->property("color"), hitInk);
        QCOMPARE(find("shortcutAction")->property("color"), quietInk);
        QCOMPARE(find("shortcutPrimary")->property("color"), hitInk);
        search->setProperty("text", "Ctrl+S composer");
        QTRY_COMPARE(list->property("count").toInt(), 1);
        QTRY_VERIFY(find("shortcut:Ctrl+S"));
        search->setProperty("text", "commands composer");
        QTRY_VERIFY(find("shortcut:Ctrl+Shift+P"));
        QVERIFY(find("shortcutAction") && find("shortcutPrimary"));
        QCOMPARE(find("shortcutAction")->property("color"), hitInk);
        QCOMPARE(find("shortcutPrimary")->property("color"), quietInk);
        // A literal plus can end a chord before another word. A lone
        // key name embedded in an action is still searchable as prose.
        search->setProperty("text", "Ctrl++ reading");
        QTRY_COMPARE(list->property("count").toInt(), 1);
        QTRY_VERIFY(find("shortcut:Ctrl++"));
        search->setProperty("text", "scroll up");
        QTRY_COMPARE(list->property("count").toInt(), 1);
        QTRY_VERIFY(find("shortcut:PgUp"));
        search->setProperty("text", workspace.shortcutText("Ctrl+Shift+P"));
        QTRY_COMPARE(list->property("count").toInt(), 1);
        search->setProperty("text", "ctrl + shift + p");
        QTRY_VERIFY(find("shortcut:Ctrl+Shift+P"));
        QTest::keyClick(window, Qt::Key_Return);
        QVERIFY(search->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!find("shortcutSearch"));
        QTRY_VERIFY(editor->hasActiveFocus());
        QCOMPARE(editor->property("selectedText"), selected);
        QCOMPARE(workspace.draft(), "Main notes");
        QCOMPARE(workspace.sideChat()->draft(), "Side notes");
      }
      side->setProperty("text", "/help");
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(find("shortcutSearch"));
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(side->hasActiveFocus());
      QVERIFY(workspace.sideChat()->draft().isEmpty());
      QVERIFY(workspace.sideChat()->messages().isEmpty());
      QCOMPARE(workspace.draft(), "Main notes");
      auto *button = find("showShortcuts");
      QVERIFY(button && QMetaObject::invokeMethod(button, "click"));
      QTRY_VERIFY(find("shortcutSearch"));
      QTest::keyClick(window, Qt::Key_Escape);
      return;
    }
    if (check == WindowCheck::Editor || check == WindowCheck::SourceControl ||
        check == WindowCheck::UnsavedFiles ||
        check == WindowCheck::ChangedFiles ||
        check == WindowCheck::NestedRepository) {
      const QDir root(directory.filePath("project"));
      QFile file(root.filePath("notes.py"));
      const auto read = [&] {
        if (!file.open(QIODevice::ReadOnly))
          return QByteArray{};
        const auto text = file.readAll();
        file.close();
        return text;
      };
      QVERIFY(file.open(QIODevice::WriteOnly));
      const QByteArray lines("title = 'One'\r\nprint(title)\r\n");
      QCOMPARE(file.write(lines), lines.size());
      file.close();
      const auto find = [&](const char *id) {
        return visibleItem(window->contentItem(), id);
      };
      const auto click = [&](const char *id) {
        QTRY_VERIFY2(find(id) && find(id)->isEnabled(), id);
        QVERIFY(QMetaObject::invokeMethod(find(id), "click"));
      };
      const auto type = [&](const QString &value) {
        QInputMethodEvent event;
        event.setCommitString(value);
        QCoreApplication::sendEvent(window->activeFocusItem(), &event);
      };
      auto *composer = find("requestComposer");
      QVERIFY(composer);
      composer->setProperty("text", "Keep the draft");
      if (check == WindowCheck::NestedRepository) {
        composer->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_G,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(find("trustProjectGit") &&
                    find("trustProjectGit")->hasActiveFocus());
        QVERIFY(!find("gitInitialize"));
        click("backToConversation");
        QTRY_VERIFY(!find("editorGit"));
        QCOMPARE(composer->property("text").toString(), "Keep the draft");
      }
      const auto longName = QString(80, 'w') + ".py";
      if (check == WindowCheck::Editor) {
        QFile extra(root.filePath(longName));
        QVERIFY(extra.open(QIODevice::WriteOnly));
        extra.close();
        QTest::keyClick(window, Qt::Key_N, Qt::ControlModifier);
        QTRY_VERIFY(find("newProjectName") &&
                    find("newProjectName")->hasActiveFocus());
        auto *browse = find("browseNewProject");
        QVERIFY(browse);
        QCOMPARE(browse->property("glyph").toString(), QStringLiteral("open"));
        auto *sheet = window->findChild<QObject *>("newProjectDialog");
        QVERIFY(sheet);
        auto *heading = sheet->property("header").value<QQuickItem *>();
        QVERIFY(heading);
        QVERIFY(heading->property("glyph").toString().isEmpty());
        QCOMPARE(heading->property("indent").toInt(), 0);
        type("Research notes");
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(find("newProjectFolder") &&
                    find("newProjectFolder")->hasActiveFocus());
        QVERIFY(find("confirmNewProject") &&
                !find("confirmNewProject")->isEnabled());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!find("newProjectName"));
      }
      workspace.previewFile(file.fileName());
      if (check == WindowCheck::Editor) {
        QTRY_VERIFY(find("previewDocument") &&
                    find("previewDocument")->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_L, Qt::ControlModifier);
        QTRY_VERIFY(find("sourceLineInput") &&
                    find("sourceLineInput")->hasActiveFocus());
        find("sourceLineInput")->setProperty("text", "1:4");
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(find("previewDocument")->hasActiveFocus());
        QCOMPARE(find("previewDocument")->property("cursorPosition"), 3);
      }
      if (check == WindowCheck::ChangedFiles) {
        click("projectFilesButton");
        QTRY_VERIFY(find("detailsPanel") &&
                    find("detailsPanel")->property("browsingFiles").toBool());
      }
      click("editPreview");
      QTRY_VERIFY(find("editorText"));
      auto *editor = find("editorText");
      QTRY_VERIFY(editor->hasActiveFocus());
      if (check == WindowCheck::Editor)
        QCOMPARE(editor->property("cursorPosition"), 3);
      QCOMPARE(editor->property("text").toString(),
               QString("title = 'One'\nprint(title)\n"));
      QVERIFY(!find("editorSave")->isEnabled());

#ifdef Q_OS_MACOS
      constexpr auto cycle = Qt::MetaModifier;
#else
      constexpr auto cycle = Qt::ControlModifier;
#endif
      QVERIFY(!find("fileStatus:notes.py"));
      if (check == WindowCheck::UnsavedFiles) {
        auto *host = window->findChild<QObject *>("editorWorkspace");
        QVERIFY(host);
        type("# Draft");
        // The same leaf in several folders must not become one choice or
        // disappear beyond a six-line summary. Keep the last path reachable.
        for (int i = 1; i <= 9; ++i) {
          const auto folder = QString("chapter-%1").arg(i);
          QVERIFY(root.mkpath(folder));
          const auto path = folder + "/notes.py";
          QVERIFY(QMetaObject::invokeMethod(
              host, "openFile", Q_ARG(QVariant, path), Q_ARG(QVariant, 0),
              Q_ARG(QVariant, true)));
          QTRY_VERIFY(find("editorText") &&
                      find("editorText")->hasActiveFocus());
          type("# Draft");
          QTRY_VERIFY(find("editorSave")->isEnabled());
        }
        click("backToConversation");
        QTRY_VERIFY(find("saveEdits"));
        auto *list = find("pendingFiles");
        QVERIFY(list);
        QTRY_COMPARE(list->property("count").toInt(), 10);
        QVERIFY(list->property("contentHeight").toReal() > list->height());
        list->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_End);
        QTRY_COMPARE(list->property("currentIndex").toInt(), 9);
        QTRY_VERIFY(list->property("atYEnd").toBool());
        auto *last = find("pendingFile:chapter-9/notes.py");
        QVERIFY(last);
        QCOMPARE(last->property("modelData").toString(), "chapter-9/notes.py");
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!find("saveEdits"));
        QVERIFY(find("editorSave")->isEnabled());
        click("editorReload");
        QTRY_VERIFY(find("discardEdits"));
        QVERIFY(!find("saveEdits"));
        QTRY_VERIFY(find("pendingFiles"));
        QCOMPARE(find("pendingFiles")->property("count").toInt(), 1);
        QVERIFY(find("pendingFile:chapter-9/notes.py"));
        click("cancelEdits");
        click("backToConversation");
        click("discardEdits");
        QTRY_VERIFY(!find("editorText"));
        QCOMPARE(read(), lines);
        QVERIFY(!QFile::exists(root.filePath("chapter-9/notes.py")));
        return;
      }
      if (check == WindowCheck::ChangedFiles) {
        checkChangedFiles(window, root, engine, appearance);
        QCOMPARE(composer->property("text").toString(), "Keep the draft");
        return;
      }
      if (check == WindowCheck::NestedRepository) {
        const GitFixture outer{QDir(directory.path())}, child{root};
        outer.init();
        QCOMPARE(outer({"add", "--", "project/notes.py"}), "");
        const auto index = outer({"ls-files", "--stage"});
        QVERIFY(index.contains("project/notes.py"));
        QTest::keyClick(window, Qt::Key_G,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(find("trustProjectGit") &&
                    find("trustProjectGit")->hasActiveFocus());
        QVERIFY(!find("gitInitialize"));
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(find("gitInitialize") || find("gitStatusNote"));
        QVERIFY(find("gitInitialize"));
        auto *branch = find("gitInitialBranch");
        QVERIFY(branch);
        QTRY_VERIFY(branch->hasActiveFocus());
        // Trust completes asynchronously. The parent row can have focusable
        // controls before the first frame with the expanded form's geometry.
        QVERIFY(waitForFrame(*window));
        auto *parent = find("gitParentRepository");
        QVERIFY(parent);
        QCOMPARE(parent->property("text").toString(),
                 outer.root.canonicalPath());
        QVERIFY(!parent->property("truncated").toBool());
        // Calling Button.click() synthesizes an activation without a
        // pointer. Exercise the real hit target and focus reason instead.
        const auto mouseClick = [&](const char *id) {
          QTRY_VERIFY2(find(id) && find(id)->isEnabled(), id);
          const auto *item = find(id);
          QTest::mouseClick(
              window, Qt::LeftButton, {},
              item->mapToScene(item->boundingRect().center()).toPoint());
        };
        if (hasIsolatedClipboard()) {
          mouseClick("gitCopyParent");
          QCOMPARE(QGuiApplication::clipboard()->text(),
                   outer.root.canonicalPath());
        }
        QCOMPARE(branch->property("text").toString(), "main");
        branch->setProperty("text", "notes/local");
        mouseClick("gitInitialize");
        QTRY_VERIFY(find("gitConfirmInitialize"));
        QTRY_VERIFY(find("gitCancelInitialize") &&
                    find("gitCancelInitialize")->hasActiveFocus());
        QVERIFY(!find("gitCancelInitialize")->property("visualFocus").toBool());
        QVERIFY(!root.exists(".git"));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!find("gitConfirmInitialize"));
        QVERIFY(!root.exists(".git"));
        QCOMPARE(branch->property("text").toString(), "notes/local");
        branch->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(
            find("gitCancelInitialize") &&
            find("gitCancelInitialize")->property("visualFocus").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(branch->hasActiveFocus());
        mouseClick("gitInitialize");
        QTRY_VERIFY(find("gitCancelInitialize") &&
                    find("gitCancelInitialize")->hasActiveFocus());
        QVERIFY(!find("gitCancelInitialize")->property("visualFocus").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(find("gitInitialize")->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(
            find("gitCancelInitialize") &&
            find("gitCancelInitialize")->property("visualFocus").toBool());
        QVERIFY(!root.exists(".git"));
        mouseClick("gitConfirmInitialize");
        QTRY_VERIFY_WITH_TIMEOUT(find("stage:notes.py"), 15000);
        QVERIFY(!find("gitInitialize"));
        QCOMPARE(child({"symbolic-ref", "--short", "HEAD"}), "notes/local\n");
        QCOMPARE(child({"ls-files"}), "");
        QCOMPARE(child({"remote"}), "");
        // This repository was initialized through the UI, not GitFixture::init.
        // Stage the original bytes even on hosts with core.autocrlf enabled.
        child.configure();
        QVERIFY(find("editWorking:notes.py"));
        click("stage:notes.py");
        QTRY_VERIFY_WITH_TIMEOUT(find("editStaged:notes.py"), 15000);
        editor->forceActiveFocus();
        editor->setProperty("cursorPosition", 0);
        type("# Still editing\n");
        const auto draft = editor->property("text");
        QVERIFY(draft.toString().startsWith("# Still editing"));
        click("stagedDiff:notes.py");
        QTRY_VERIFY_WITH_TIMEOUT(find("gitDiffText"), 15000);
        click("editStaged:notes.py");
        QTRY_VERIFY(editor->hasActiveFocus());
        QCOMPARE(editor->property("text"), draft);
        click("gitFilterButton");
        QTRY_VERIFY(find("gitFilter") && find("gitFilter")->hasActiveFocus());
        type("notes");
        QTest::keyClick(window, Qt::Key_Return, Qt::ShiftModifier);
        QTRY_VERIFY(editor->hasActiveFocus());
        QCOMPARE(editor->property("text"), draft);
        QCOMPARE(child({"show", ":notes.py"}), lines);
        QCOMPARE(outer({"ls-files", "--stage"}), index);
        QCOMPARE(read(), lines);
        QCOMPARE(composer->property("text").toString(), "Keep the draft");
        return;
      }
      if (check == WindowCheck::SourceControl) {
        const GitFixture git{root};
        click("editorGit");
        QVERIFY(!find("gitEntries"));
        click("trustProjectGit");
        const auto ready = [&](const char *name) {
          QTRY_VERIFY_WITH_TIMEOUT(find(name) && find(name)->isEnabled(),
                                   15000);
        };
        ready("gitInitialize");
        QVERIFY(!root.exists(".git"));
        click("gitInitialize");
        ready("stage:notes.py");
        QTRY_VERIFY(find("gitBranchName") &&
                    find("gitBranchName")->width() > 0);
        git.configure();
        QVERIFY(!QTest::currentTestFailed());
        click("stage:notes.py");
        ready("unstage:notes.py");
        // Keep the staged snapshot and save a different working copy.
        editor->forceActiveFocus();
        editor->setProperty("cursorPosition", 0);
        type("# Local only\n");
        click("editorSave");
        ready("workingDiff:notes.py");
        QCOMPARE(find("workingDiff:notes.py")->property("glyph").toString(),
                 "_python");
        click("editorFiles");
        ready("fileStatus:notes.py");
        QVERIFY(find("fileRow:notes.py"));
        QCOMPARE(find("fileRow:notes.py")->property("glyph").toString(),
                 "_python");
        const auto diff = [&] {
          auto *view = find("gitDiffText");
          return view ? view->property("text").toString() : QString{};
        };
        click("fileStaged:notes.py");
        QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+title = 'One'"), 15000);
        QTRY_COMPARE(find("gitDiffPage")->property("currentHunk").toInt(), 0);
        QVERIFY(!diff().contains("Local only"));
        click("fileStatus:notes.py");
        QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+# Local only"), 15000);
        QTRY_COMPARE(find("gitDiffPage")->property("currentHunk").toInt(), 0);
        click("editorGit");
        ready("stagedDiff:notes.py");
        click("stagedDiff:notes.py");
        QTRY_VERIFY_WITH_TIMEOUT(find("gitDiffText"), 15000);
        QVERIFY(diff().contains("+title = 'One'"));
        QVERIFY(!diff().contains("Local only"));
        // Filtering never changes the set under review, or the index.
        QVERIFY(find("gitFilterButton"));
        click("gitFilterButton");
        QTRY_VERIFY(find("gitFilter") && find("gitFilter")->hasActiveFocus());
        type("absent");
        QTRY_VERIFY(find("gitNoMatches"));
        QVERIFY(!find("workingDiff:notes.py"));
        QVERIFY(!find("stagedDiff:notes.py"));
        QVERIFY(!find("gitClean"));
        find("commitMessage")->setProperty("text", "Check all");
        click("reviewCommit");
        QTRY_VERIFY(find("commitStaged"));
        QVERIFY(find("reviewStaged:notes.py"));
        QCOMPARE(find("reviewStaged:notes.py")->property("glyph").toString(),
                 "_python");
        QTRY_VERIFY(find("commitBody") && find("commitBody")->hasActiveFocus());
        type("Only the staged draft.");
        QTest::keyClick(window, Qt::Key_Return);
        type("Not the local note.");
        const auto reason = find("commitBody")->property("text").toString();
        QCOMPARE(reason, "Only the staged draft.\nNot the local note.");
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!find("commitStaged"));
        find("gitFilter")->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!find("gitFilter"));
        ready("stagedDiff:notes.py");
        ready("workingDiff:notes.py");
        QCOMPARE(git({"show", ":notes.py"}), lines);
        const int hunk = diff().indexOf("@@ ");
        QVERIFY(hunk > 0);
        QTest::keyClick(window, Qt::Key_F7);
        QTRY_COMPARE(find("gitDiffText")->property("cursorPosition").toInt(),
                     hunk);
        QTest::keyClick(window, Qt::Key_Tab, cycle);
        QTRY_COMPARE(find("editorText"), editor);
        QTest::keyClick(window, Qt::Key_Tab, cycle);
        QTRY_VERIFY(find("gitDiffText"));
        click("workingDiff:notes.py");
        QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+# Local only"), 15000);
        const auto checkSides = [&](bool staged) {
          for (bool index : {false, true}) {
            auto *side = find(index ? "gitShowStaged" : "gitShowChanges");
            QVERIFY(side);
            QCOMPARE(side->property("checked").toBool(), index == staged);
            const auto role = index ? "IconList" : "IconNavigation";
            QCOMPARE(side->property("glyphColor").value<QColor>(),
                     appearance.chromeColor(role, appearance.themeMode()));
          }
        };
        checkSides(false);
        click("gitShowStaged");
        QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+title = 'One'") &&
                                     !diff().contains("Local only"),
                                 15000);
        checkSides(true);
        click("gitShowChanges");
        QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+# Local only"), 15000);
        checkSides(false);
        QVERIFY(find("gitSplitButton"));
        click("gitSplitButton");
        QTRY_VERIFY(find("gitBeforeText") && find("gitAfterText"));
        captureSheet(*window, engine, appearance, "git-columns");
        auto *before = find("gitBeforeText");
        auto *after = find("gitAfterText");
        QVERIFY(before->property("readOnly").toBool());
        QVERIFY(after->property("readOnly").toBool());
        for (const auto *name : {"gitBeforeTitle", "gitAfterTitle"}) {
          auto *title = find(name);
          QVERIFY(title);
          const bool left = title == find("gitBeforeTitle");
          auto *code = left ? before : after;
          const auto label = title->property("text").toString();
          QVERIFY(label.startsWith(left ? "Before" : "After"));
          QVERIFY(label.endsWith(left ? "Index" : "Working tree"));
          const qreal inset = title->property("leftPadding").toReal();
          QCOMPARE(title->mapToScene(QPointF(inset, 0)).x(),
                   code->mapToScene(QPointF()).x());
        }
        QVERIFY(!before->property("text").toString().contains("# Local only"));
        QVERIFY(after->property("text").toString().contains("# Local only"));
        QVERIFY(before->property("text").toString().contains("print(title)"));
        QCOMPARE(before->property("lineCount"), after->property("lineCount"));
        QTest::keyClick(window, Qt::Key_F7);
        QTRY_COMPARE(find("gitDiffPage")->property("currentHunk").toInt(), 1);
        click("gitSplitButton");
        QTRY_VERIFY(diff().contains("+# Local only"));
        click("gitEditFile");
        QTRY_COMPARE(find("editorText"), editor);
        QTRY_COMPARE(editor->property("cursorPosition").toInt(), 0);
        QTRY_VERIFY(find("editorChange:1"));
        auto *mark = find("editorChange:1");
        const auto firstMark =
            mark->mapToScene(mark->boundingRect().center()).toPoint();
        const auto saved = editor->property("text");
        QVERIFY(QMetaObject::invokeMethod(editor, "select", Q_ARG(int, 7),
                                          Q_ARG(int, 2)));
        QTest::mouseClick(window, Qt::LeftButton, {}, firstMark);
        QTRY_VERIFY(find("gitPeekText"));
        auto *peek = find("gitPeekText");
        QVERIFY(peek->property("readOnly").toBool());
        QVERIFY(peek->property("text").toString().contains("+# Local only"));
        QVERIFY(!peek->property("text").toString().contains("diff --git"));
        QVERIFY(!find("gitPeekPrevious") && !find("gitPeekNext"));
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(QGuiApplication::clipboard()->text(), peek->property("text"));
        QCOMPARE(find("editorText"), editor);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!find("gitPeekText") && editor->hasActiveFocus());
        QCOMPARE(editor->property("selectionStart").toInt(), 2);
        QCOMPARE(editor->property("selectionEnd").toInt(), 7);
        QCOMPARE(editor->property("cursorPosition").toInt(), 2);
        // A dirty buffer must never carry locations from the disk snapshot.
        type("Unsaved");
        QTRY_VERIFY(!find("editorChange:1"));
        QTest::keyClick(window, Qt::Key_F5, Qt::AltModifier);
        QVERIFY(!find("gitPeekText"));
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(editor->property("text"), saved);
        QTRY_VERIFY(find("editorChange:1"));
        QTest::keyClick(window, Qt::Key_F5, Qt::AltModifier);
        QTRY_VERIFY(find("gitPeekText"));
        click("gitPeekOpen");
        QTRY_VERIFY(!find("gitPeekText"));
        QTRY_VERIFY(diff().contains("+# Local only"));
        QTRY_VERIFY(find("gitDiffText")->property("cursorPosition").toInt() >=
                    diff().indexOf("@@ "));
        find("commitMessage")->setProperty("text", "Reviewed text");
        click("reviewCommit");
        QTRY_VERIFY(find("commitStaged"));
        QCOMPARE(find("commitSubject")->property("text").toString(),
                 "Reviewed text");
        QCOMPARE(find("commitBody")->property("text").toString(), reason);
        QCOMPARE(git({"rev-list", "--all"}), "");
        click("commitStaged");
        QTRY_VERIFY_WITH_TIMEOUT(
            find("commitMessage") &&
                find("commitMessage")->property("text").toString().isEmpty(),
            15000);
        QCOMPARE(git({"show", "HEAD:notes.py"}), lines);
        QCOMPARE(git({"log", "-1", "--format=%B"}).trimmed(),
                 "Reviewed text\n\n" + reason.toUtf8());
        QCOMPARE(read(), QByteArray("# Local only\r\n") + lines);
        QVERIFY(find("workingDiff:notes.py"));
        QVERIFY(!find("stagedDiff:notes.py"));
        click("workingDiff:notes.py");
        QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+# Local only"), 15000);
        // A selection switches the action and its counts together, and
        // selecting unchanged context never falls back to the whole hunk.
        auto *unified = find("gitDiffText");
        const auto same = int(diff().indexOf("print(title)"));
        QVERIFY(same > 0);
        QVERIFY(QMetaObject::invokeMethod(unified, "select", Q_ARG(int, same),
                                          Q_ARG(int, same + 4)));
        QTRY_VERIFY(find("gitStageLines") &&
                    !find("gitStageLines")->isEnabled());
        QVERIFY(!find("gitStageHunk"));
        const auto selectionMenu = [&](QQuickItem *source, bool actionable) {
          auto *menu =
              QQmlExpression(qmlContext(source), source, "ContextMenu.menu")
                  .evaluate()
                  .value<QObject *>();
          QVERIFY(menu);
          // Popup.parent is the initiating TextEdit for an attached menu.
          QVERIFY(menu->setProperty("parent", QVariant::fromValue(source)));
          QVERIFY(QMetaObject::invokeMethod(menu, "open"));
          QTRY_VERIFY(find("gitSelectedLinesMenu"));
          QCOMPARE(menu->property("editor").value<QQuickItem *>(), source);
          QCOMPARE(find("gitSelectedLinesMenu")->isEnabled(), actionable);
          QVERIFY(QMetaObject::invokeMethod(menu, "close"));
          QTRY_VERIFY(!find("gitSelectedLinesMenu"));
        };
        selectionMenu(unified, false);
        const auto added = int(diff().indexOf("+# Local only"));
        QVERIFY(added > 0);
        QVERIFY(QMetaObject::invokeMethod(
            unified, "select", Q_ARG(int, added + 4), Q_ARG(int, added)));
        QTRY_VERIFY(find("gitStageLines") &&
                    find("gitStageLines")->isEnabled());
        QCOMPARE(find("gitAdditions")->property("text").toString(), "+1");
        QTest::keyClick(window, Qt::Key_F7);
        QTRY_VERIFY(find("gitStageHunk"));
        click("gitStageHunk");
        ready("stagedDiff:notes.py");
        QCOMPARE(git({"show", ":notes.py"}), read());
        click("stagedDiff:notes.py");
        QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+# Local only"), 15000);
        click("gitSplitButton");
        QTRY_VERIFY(find("gitAfterText"));
        after = find("gitAfterText");
        after->forceActiveFocus();
        const auto newLine =
            int(after->property("text").toString().indexOf("# Local only"));
        QVERIFY(newLine > 0);
        QVERIFY(QMetaObject::invokeMethod(after, "select", Q_ARG(int, newLine),
                                          Q_ARG(int, newLine + 4)));
        QTRY_VERIFY(find("gitUnstageLines") &&
                    find("gitUnstageLines")->isEnabled());
        selectionMenu(after, true);
        after->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Enter,
                        Qt::ControlModifier | Qt::KeypadModifier);
        ready("workingDiff:notes.py");
        QCOMPARE(git({"show", ":notes.py"}), lines);
        QCOMPARE(read(), QByteArray("# Local only\r\n") + lines);

        // A new review has no range left from either column.
        click("workingDiff:notes.py");
        QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+# Local only"), 15000);
        QTest::keyClick(window, Qt::Key_F7);
        click("gitStageHunk");
        ready("stagedDiff:notes.py");
        click("stagedDiff:notes.py");
        QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+# Local only"), 15000);
        QTest::keyClick(window, Qt::Key_F7);
        click("gitUnstageHunk");
        ready("workingDiff:notes.py");
        QCOMPARE(git({"show", ":notes.py"}), lines);

        // History uses a read-only patch, not the currently saved file.
        ready("gitHistory");
        click("gitHistory");
        ready("gitHistoryFile:notes.py");
        captureSheet(*window, engine, appearance, "git-history");
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(find("gitHistoryQuery") &&
                    find("gitHistoryQuery")->hasActiveFocus());
        const auto queryTop = [&] {
          return find("gitHistoryQuery")->mapToScene(QPointF()).y();
        };
        const qreal origin = queryTop();
        type("no-such-change[42]");
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(find("gitCommits") &&
                    !find("gitCommits")->property("count").toInt());
        ready("gitHistoryQuery");
        QCOMPARE(queryTop(), origin);
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(find("gitHistoryQuery")->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Backspace);
        type("new");
        QCOMPARE(find("gitHistoryQuery")->property("text").toString(), "new");
        QTest::keyClick(window, Qt::Key_Escape);
        ready("gitHistoryFile:notes.py");
        QCOMPARE(find("gitHistoryFile:notes.py")->property("glyph").toString(),
                 "_python");
        QTRY_VERIFY(find("gitCommits") && find("gitCommits")->hasActiveFocus());
        QGuiApplication::clipboard()->clear();
        QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(QGuiApplication::clipboard()->text().toUtf8(),
                 git({"rev-parse", "HEAD"}).trimmed());
        QGuiApplication::clipboard()->clear();
        click("gitCopyCommit");
        QCOMPARE(QGuiApplication::clipboard()->text().toUtf8(),
                 git({"rev-parse", "HEAD"}).trimmed());
        auto *files = find("gitCommitFiles");
        QVERIFY(files);
        files->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY(
            find("gitHistoryFile:notes.py")->property("checked").toBool());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+title = 'One'"), 15000);
        QTRY_COMPARE(find("gitDiffPage")->property("currentHunk").toInt(), 1);
        QVERIFY(!diff().contains("Local only"));
        QVERIFY(!find("gitStageHunk") && !find("gitEditFile"));
        click("gitDiffHistory");
        ready("gitHistoryScope");
        QVERIFY(!find("gitCommitFiles"));
        QTRY_VERIFY(find("gitCommits") && find("gitCommits")->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Space);
        // There isn't a second revision yet. Neither offer an impossible
        // comparison nor let ItemDelegate activate the sole row on Space.
        QVERIFY(find("gitCommits") && !find("gitUnpin"));
        QGuiApplication::clipboard()->clear();
        QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(QGuiApplication::clipboard()->text().toUtf8(),
                 git({"rev-parse", "HEAD"}).trimmed());
        click("gitHistoryScope");
        ready("gitHistoryFile:notes.py");
        click("closeGitHistory");
        QTRY_VERIFY(!find("gitCommits"));
        QTemporaryDir shared;
        QVERIFY(shared.isValid());
        const GitFixture other{QDir(shared.path())};
        QCOMPARE(other({"init", "--bare", "-q", "--initial-branch=main"}), "");
        click("gitRemote");
        ready("gitRemoteURL");
        find("gitRemoteURL")->setProperty("text", shared.path());
        ready("gitAddRemote");
        click("gitAddRemote");
        ready("gitPublish");
        QCOMPARE(other({"for-each-ref"}), "");
        click("gitPublish");
        QTRY_VERIFY_WITH_TIMEOUT(!find("gitPublish"), 30000);
        QCOMPARE(other({"show", "main:notes.py"}), lines);
        QCOMPARE(git({"rev-parse", "--abbrev-ref", "@{upstream}"}),
                 "origin/main\n");

        // A colleague advances main. Fetch may update the tracking ref,
        // not the checked-out copy. Explain why publishing is unavailable.
        other.configure();
        QVERIFY(!QTest::currentTestFailed());
        const auto local = git({"rev-parse", "HEAD"});
        const auto next = other(
            {"commit-tree", "main^{tree}", "-p", "main", "-m", "Team update"});
        QCOMPARE(other({"update-ref", "refs/heads/main",
                        QString::fromLatin1(next.trimmed())}),
                 "");
        click("gitRemote");
        ready("gitFetch");
        QVERIFY(find("gitPublish") && find("gitPublish")->isEnabled());
        auto *explanation = find("gitPublishHint");
        QVERIFY(explanation);
        const auto hint = [explanation] {
          return explanation->property("text").toString();
        };
        const auto beforeFetch = hint();
        click("gitFetch");
        ready("gitFetch");
        QVERIFY(!find("gitPublish")->isEnabled());
        QVERIFY(!hint().isEmpty() && hint() != beforeFetch);
        QCOMPARE(git({"rev-parse", "origin/main"}), next);
        QCOMPARE(git({"rev-parse", "HEAD"}), local);
        click("gitRemoteCancel");
        QCOMPARE(read(), QByteArray("# Local only\r\n") + lines);

        // A second local revision makes the same row eligible as a
        // comparison base. Follow the keyboard path end to end.
        QCOMPARE(git({"commit", "-qam", "Save the second revision"}), "");
        click("refreshGit");
        ready("gitHistory");
        click("gitHistory");
        ready("gitHistoryFile:notes.py");
        auto *log = find("gitCommits");
        QVERIFY(log);
        const auto currentRow = [&] {
          return log->property("currentItem").value<QQuickItem *>();
        };
        QTRY_VERIFY(log->hasActiveFocus() && currentRow());
        auto *inspected = currentRow();
        QVERIFY(inspected->property("chosen").toBool());
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_VERIFY(currentRow() && currentRow() != inspected);
        QVERIFY(currentRow()->property("highlighted").toBool());
        QVERIFY(!currentRow()->property("chosen").toBool());
        QVERIFY(inspected->property("chosen").toBool());
        QVERIFY(!inspected->property("highlighted").toBool());
        click("gitHistoryScope");
        ready("gitHistoryScope");
        QTRY_VERIFY(log->hasActiveFocus() &&
                    log->property("count").toInt() == 2);
        QTest::keyClick(window, Qt::Key_Down);
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(find("gitUnpin"));
        auto *baseMark = visibleItem(currentRow(), "gitRevisionMark");
        QVERIFY(baseMark);
        QCOMPARE(baseMark->property("name").toString(), "diff");
        // A copy acknowledges the ID without removing the comparison mark.
        QTest::keySequence(window, QKeySequence::Copy);
        const auto id =
            currentRow()->property("modelData").toMap()["id"].toString();
        auto *copy = visibleItem(currentRow(), "gitCopy:" + id);
        QVERIFY(copy);
        QTRY_COMPARE(copy->property("glyph").toString(), "check");
        QCOMPARE(baseMark->property("name").toString(), "diff");
        QTest::keyClick(window, Qt::Key_Up);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(diff().contains("+# Local only"), 15000);
        QTRY_COMPARE(find("gitDiffPage")->property("currentHunk").toInt(), 1);
        QVERIFY(find("gitDiffHistory") && !find("gitEditFile"));
        click("gitDiffHistory");
        QTRY_VERIFY(find("gitUnpin"));
        QCOMPARE(log->property("currentIndex").toInt(), 0);
        click("gitUnpin");
        QTRY_VERIFY(!find("gitUnpin"));
        click("closeGitHistory");
        QCOMPARE(other({"rev-parse", "main"}), next);
        return;
      }
      // Keep the initial range even after Find selects a smaller hit. Never
      // replace a matching identifier on the next line outside that range.
      QVERIFY(QMetaObject::invokeMethod(editor, "select", Q_ARG(int, 14),
                                        Q_ARG(int, 0)));
      QTest::keyClick(window, Qt::Key_H, Qt::ControlModifier);
      QTRY_VERIFY(find("editorFind") && find("editorFind")->hasActiveFocus());
      QVERIFY(find("editorFindSelection") && find("editorWholeWord"));
      click("editorFindSelection");
      click("editorWholeWord");
      auto *query = find("editorFind");
      query->setProperty("text", "tit");
      find("editorReplace")->setProperty("text", "caption");
      click("replaceAll");
      QVERIFY(!find("editorSave")->isEnabled());
      query->setProperty("text", "title");
      QTest::keyClick(window, Qt::Key_F3);
      QTRY_COMPARE(editor->property("selectionStart").toInt(), 0);
      QTRY_COMPARE(editor->property("selectionEnd").toInt(), 5);
      QTest::keyClick(window, Qt::Key_F3);
      QTRY_COMPARE(editor->property("selectionStart").toInt(), 0);
      QTRY_VERIFY(find("editorMatches"));
      QTRY_COMPARE(find("editorMatches")->property("text").toString(), "1 / 1");
      click("replaceAll");
      QTRY_COMPARE(editor->property("text").toString(),
                   QString("caption = 'One'\nprint(title)\n"));
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(editor->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
      QTRY_VERIFY(!find("editorSave")->isEnabled());
      QTest::keyClick(window, Qt::Key_H, Qt::ControlModifier);
      QTRY_VERIFY(find("editorFind"));
      QVERIFY(!find("editorFindSelection")->property("checked").toBool());
      find("editorReplace")->setProperty("text", "");
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(editor->hasActiveFocus());

      // Whole-line edits preserve the terminal newline and undo as a unit.
      editor->setProperty("cursorPosition", 3);
      QTest::keyClick(window, Qt::Key_Down, Qt::AltModifier);
      QTRY_COMPARE(editor->property("text").toString(),
                   QString("print(title)\ntitle = 'One'\n"));
      QCOMPARE(editor->property("cursorPosition").toInt(), 16);
      QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
      QTRY_VERIFY(!find("editorSave")->isEnabled());
      editor->setProperty("cursorPosition", 2);
      QTest::keyClick(window, Qt::Key_Down,
                      Qt::AltModifier | Qt::ShiftModifier);
      QTRY_COMPARE(editor->property("text").toString(),
                   QString("title = 'One'\ntitle = 'One'\nprint(title)\n"));
      QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
      QTRY_VERIFY(!find("editorSave")->isEnabled());
      // Line commands operate on the active source document only. They
      // keep the indentation, never overwrite a selection and each undo once.
      const auto unedited = editor->property("text").toString();
      const auto firstLength = int(unedited.indexOf('\n')) + 1;
      const auto chord = Qt::ControlModifier | Qt::ShiftModifier;
      editor->setProperty("cursorPosition", 4);
      QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
      QTRY_COMPARE(editor->property("text").toString(),
                   QString("title = 'One'\n\nprint(title)\n"));
      QCOMPARE(editor->property("cursorPosition").toInt(), firstLength);
      QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
      QTRY_VERIFY(!find("editorSave")->isEnabled());
      QVERIFY(QMetaObject::invokeMethod(
          editor, "select", Q_ARG(int, firstLength), Q_ARG(int, 0)));
      QTest::keyClick(window, Qt::Key_K, chord);
      QTRY_COMPARE(editor->property("text").toString(),
                   QString("print(title)\n"));
      QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
      QTRY_VERIFY(!find("editorSave")->isEnabled());
      editor->setProperty("cursorPosition", firstLength);
      QTest::keyClick(window, Qt::Key_Tab);
      const auto indented = editor->property("text").toString();
      QVERIFY(QMetaObject::invokeMethod(editor, "select",
                                        Q_ARG(int, firstLength + 4),
                                        Q_ARG(int, firstLength + 7)));
      QTest::keyClick(window, Qt::Key_Enter, chord | Qt::KeypadModifier);
      QTRY_COMPARE(editor->property("text").toString(),
                   QString("title = 'One'\n    \n    print(title)\n"));
      QCOMPARE(editor->property("cursorPosition").toInt(), firstLength + 4);
      QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
      QCOMPARE(editor->property("text").toString(), indented);
      QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
      QTRY_VERIFY(!find("editorSave")->isEnabled());
      // The empty block after the final newline, then the last line in
      // an unterminated file. The preceding content must stay intact.
      editor->setProperty("cursorPosition", int(unedited.size()));
      QTest::keyClick(window, Qt::Key_K, chord);
      QTRY_COMPARE(editor->property("text").toString(), unedited.chopped(1));
      QTest::keyClick(window, Qt::Key_K, chord);
      QTRY_COMPARE(editor->property("text").toString(),
                   QString("title = 'One'"));
      QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
      QCOMPARE(editor->property("text").toString(), unedited.chopped(1));
      QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
      QTRY_VERIFY(!find("editorSave")->isEnabled());
      // A just-opened document must not undo immediate navigation when
      // layout catches up (the same reset is used on opening a Git diff).
      auto *page = find("editorPage");
      QVERIFY(page);
      QVERIFY(QMetaObject::invokeMethod(page, "reset", Q_ARG(QVariant, 1)));
      const auto firstEnd = editor->property("text").toString().indexOf('\n');
      const int second = int(firstEnd) + 1;
      editor->setProperty("cursorPosition", second);
      QCoreApplication::processEvents();
      QCOMPARE(editor->property("cursorPosition").toInt(), second);

      // File locations round-trip from the editor to Quick Open without
      // changing the text. An invalid jump leaves the field open.
      QTest::keyClick(window, Qt::Key_L, Qt::ControlModifier);
      QTRY_VERIFY(find("editorFind") && find("editorFind")->hasActiveFocus());
      find("editorFind")->setProperty("text", "2:55");
      QTest::keyClick(window, Qt::Key_Return);
      QVERIFY(find("editorFind") && find("editorFind")->hasActiveFocus());
      QCOMPARE(editor->property("cursorPosition").toInt(), second);
      find("editorFind")->setProperty("text", "2:7");
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(editor->hasActiveFocus());
      QCOMPARE(editor->property("cursorPosition").toInt(), second + 6);
      click("editorBack");
      QCOMPARE(editor->property("cursorPosition").toInt(), second);
      click("editorForward");
      QCOMPARE(editor->property("cursorPosition").toInt(), second + 6);
      QTest::keyClick(window, Qt::Key_C,
                      Qt::ControlModifier | Qt::ShiftModifier);
      QCOMPARE(QGuiApplication::clipboard()->text(), "notes.py:2:7");

      // Going to the active end of a selection clears it. Back still
      // restores the complete range and which end held the caret.
      QVERIFY(QMetaObject::invokeMethod(editor, "select", Q_ARG(int, second),
                                        Q_ARG(int, second + 6)));
      QTest::keyClick(window, Qt::Key_L, Qt::ControlModifier);
      QTRY_VERIFY(find("editorFind") && find("editorFind")->hasActiveFocus());
      find("editorFind")->setProperty("text", "2:7");
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(editor->hasActiveFocus());
      QVERIFY(editor->property("selectedText").toString().isEmpty());
      click("editorBack");
      QCOMPARE(editor->property("selectionStart").toInt(), second);
      QCOMPARE(editor->property("selectionEnd").toInt(), second + 6);
      QCOMPARE(editor->property("cursorPosition").toInt(), second + 6);
      click("editorForward");
      editor->setProperty("cursorPosition", 0);
      QTest::keyClick(window, Qt::Key_P, Qt::ControlModifier);
      QTRY_VERIFY(find("projectFileQuery") &&
                  find("projectFileQuery")->hasActiveFocus());
      type(QGuiApplication::clipboard()->text());
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(editor->hasActiveFocus());
      QCOMPARE(editor->property("cursorPosition").toInt(), second + 6);
      QVERIFY(!find("editorSave")->isEnabled());

      // A selection ending at column 1 of the next line refers only
      // to the first line, both for copying a location and indenting.
      QVERIFY(QMetaObject::invokeMethod(editor, "select", Q_ARG(int, 0),
                                        Q_ARG(int, second)));
      QTest::keyClick(window, Qt::Key_C,
                      Qt::ControlModifier | Qt::ShiftModifier);
      QCOMPARE(QGuiApplication::clipboard()->text(), "notes.py:1:1");
      QTest::keyClick(window, Qt::Key_Tab);
      QTRY_COMPARE(editor->property("text").toString(),
                   QString("    title = 'One'\nprint(title)\n"));
      QTest::keyClick(window, Qt::Key_Backtab, Qt::ShiftModifier);
      QTRY_COMPARE(editor->property("text").toString(),
                   QString("title = 'One'\nprint(title)\n"));
      QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
      QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
      QTRY_VERIFY(!find("editorSave")->isEnabled());
      editor->setProperty("cursorPosition", 0);
      QTest::keyClick(window, Qt::Key_End);
      type(" # Note");
      QTRY_VERIFY(find("editorSave")->isEnabled());
      QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
      QTRY_VERIFY(!find("editorSave")->isEnabled());
      QTest::keyClick(window, Qt::Key_H, Qt::ControlModifier);
      QTRY_VERIFY(find("editorFind") && find("editorFind")->hasActiveFocus());
      type("title");
      find("editorReplace")->forceActiveFocus();
      type("label");
      click("replaceAll");
      QTRY_VERIFY(editor->property("text").toString().contains("print(label)"));
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(editor->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
      const auto changed = QByteArray(lines).replace("title", "label");
      QTRY_COMPARE(read(), changed);
      QTRY_VERIFY(!find("editorSave")->isEnabled());
      click("editorNew");
      QTRY_VERIFY(find("pickerName") && find("pickerName")->hasActiveFocus());
      // The editor's Go to line must not steal the path shortcut.
      QTest::keyClick(window, Qt::Key_L, Qt::ControlModifier);
      QTRY_VERIFY(find("pickerLocation")->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(find("pickerName")->hasActiveFocus());
      type("notes.py");
      click("pickerAccept");
      QTRY_VERIFY(find("pickerName"));
      QCOMPARE(read(), changed);
      QVERIFY(!find("pickerConfirm"));
      find("pickerName")->forceActiveFocus();
      QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
      type("second.txt");
      click("pickerAccept");
      QTRY_VERIFY(find("editorTab:second.txt"));
      QTRY_VERIFY(find("editorTab:second.txt")->property("checked").toBool());
      QTRY_VERIFY(find("editorText")->hasActiveFocus());
      type("Second page");
      auto *secondEditor = find("editorText");
      QVERIFY(secondEditor && secondEditor != editor);
      QVERIFY(QMetaObject::invokeMethod(secondEditor, "select", Q_ARG(int, 6),
                                        Q_ARG(int, 1)));
      click("editorBack");
      QTRY_COMPARE(find("editorText"), editor);
      click("editorForward");
      QTRY_COMPARE(find("editorText"), secondEditor);
      QCOMPARE(secondEditor->property("selectedText").toString(), "econd");
      QCOMPARE(secondEditor->property("cursorPosition").toInt(), 1);
      secondEditor->setProperty("cursorPosition", 11);
      QTest::keyClick(window, Qt::Key_Tab, cycle);
      QTRY_COMPARE(find("editorText"), editor);
      QTest::keyClick(window, Qt::Key_Tab, cycle | Qt::ShiftModifier);
      QTRY_COMPARE(find("editorText")->property("text").toString(),
                   "Second page");
      click("editorTab:notes.py");
      QTRY_COMPARE(find("editorText"), editor);
      QTRY_VERIFY(find("editorTab:notes.py")->property("checked").toBool());
      QCOMPARE(find("editorTab:notes.py")->property("glyph").toString(),
               "_python");
      QCOMPARE(find("editorTab:second.txt")->property("glyph").toString(),
               "_default");
      QVERIFY(!find("editorTab:second.txt")->property("checked").toBool());
      editor->setProperty("cursorPosition", 0);
      QTest::keyClick(window, Qt::Key_L, Qt::ControlModifier);
      QTRY_VERIFY(find("editorFind") && find("editorFind")->hasActiveFocus());
      find("editorFind")->setProperty("text", "2:7");
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_COMPARE(editor->property("cursorPosition").toInt(), second + 6);
      click("editorTab:second.txt");
      QTRY_COMPARE(find("editorText")->property("text").toString(),
                   "Second page");
      QTest::keyClick(window, Qt::Key_W, Qt::ControlModifier);
      click("cancelEdits");
      QVERIFY(!QFile::exists(root.filePath("second.txt")));
      click("editorClose:second.txt");
      click("saveEdits");
      QTRY_COMPARE(find("editorText"), editor);
      QVERIFY(QFile::exists(root.filePath("second.txt")));
      // Closing second.txt has already returned us to notes.py:2:7.
      // Back must take us somewhere else, not revisit that same location.
      click("editorBack");
      QCOMPARE(editor->property("cursorPosition").toInt(), 0);
      click("editorForward");
      QCOMPARE(editor->property("cursorPosition").toInt(), second + 6);
      // Save-and-close records only the location. Reopening reads the new
      // disk contents, clamps the column and leaves no hidden selection.
      QFile secondFile(root.filePath("second.txt"));
      QVERIFY(secondFile.open(QIODevice::WriteOnly));
      QCOMPARE(secondFile.write("Short"), 5);
      secondFile.close();
      QTest::keyClick(window, Qt::Key_T,
                      Qt::ControlModifier | Qt::ShiftModifier);
      QTRY_VERIFY(find("editorTab:second.txt"));
      QTRY_VERIFY(find("editorText")->hasActiveFocus());
      QCOMPARE(find("editorText")->property("text").toString(), "Short");
      QCOMPARE(find("editorText")->property("cursorPosition").toInt(), 5);
      type(" discarded");
      QTest::keyClick(window, Qt::Key_W, Qt::ControlModifier);
      click("discardEdits");
      QTRY_COMPARE(find("editorText"), editor);
      QTest::keyClick(window, Qt::Key_T,
                      Qt::ControlModifier | Qt::ShiftModifier);
      QTRY_COMPARE(find("editorText")->property("text").toString(), "Short");
      QTest::keyClick(window, Qt::Key_W, Qt::ControlModifier);
      QTRY_COMPARE(find("editorText"), editor);
      // A lone file is on the editor surface, not a raised tab.
      QTRY_VERIFY(find("editorTab:notes.py") &&
                  !find("editorTab:notes.py")->property("checked").toBool());
      auto *grip = find("editorSidebarResize");
      auto *tree = find("editorTree");
      QVERIFY(grip && tree);
      checkRailDivider(engine, grip);
      captureSheet(*window, engine, appearance, "editor-sidebar");
      // A keyboard user can recover an elided name without opening a file.
      const auto longId = ("fileRow:" + longName).toUtf8();
      QTRY_VERIFY(find(longId.constData()));
      auto *longRow = find(longId.constData());
      longRow->forceActiveFocus(Qt::TabFocusReason);
      auto *hint = longRow->findChild<QObject *>("filePathHint");
      QVERIFY(hint);
      QTRY_VERIFY(hint->property("visible").toBool());
      QCOMPARE(hint->property("text").toString(), root.filePath(longName));
      QCOMPARE(hint->property("pathLeaf").toString(), longName);
      QCOMPARE(hint->property("directory").toString(), root.path() + '/');
      QVERIFY(longRow->hasActiveFocus());
      auto *shortRow = find("fileRow:notes.py");
      QVERIFY(shortRow);
      shortRow->forceActiveFocus(Qt::TabFocusReason);
      QTRY_VERIFY(!hint->property("visible").toBool());
      editor->forceActiveFocus();
      const auto initialWidth = tree->width();
      const auto start =
          grip->mapToScene(grip->boundingRect().center()).toPoint();
      QTest::mousePress(window, Qt::LeftButton, {}, start);
      QTest::mouseMove(window, start + QPoint(64, 0));
      QTest::mouseRelease(window, Qt::LeftButton, {}, start + QPoint(64, 0));
      QTRY_COMPARE(tree->width(), initialWidth + 64);
      QTest::mouseDClick(window, Qt::LeftButton, {}, start + QPoint(64, 0));
      QTRY_COMPARE(tree->width(), initialWidth);
      QTest::keyClick(window, Qt::Key_P, Qt::ControlModifier);
      QTRY_VERIFY(find("projectFileQuery") &&
                  find("projectFileQuery")->hasActiveFocus());
      type("notes.py:1-2");
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(editor->hasActiveFocus());
      QTRY_VERIFY(
          editor->property("selectedText").toString().contains("print(label)"));
      QTest::keyClick(window, Qt::Key_Slash, Qt::ControlModifier);
      QTRY_VERIFY(find("shortcutSearch"));
      find("shortcutSearch")->setProperty("text", "Ctrl+S");
      QTRY_VERIFY(find("shortcut:Ctrl+S"));
      QTRY_COMPARE(find("shortcutList")->property("count").toInt(), 1);
      find("shortcutSearch")->setProperty("text", "Ctrl + Enter");
      QTRY_VERIFY(find("shortcut:Ctrl+Return"));
      QTRY_COMPARE(find("shortcutList")->property("count").toInt(), 2);
      find("shortcutSearch")
          ->setProperty("text", workspace.shortcutText("Ctrl+Return"));
      QTRY_COMPARE(find("shortcutList")->property("count").toInt(), 2);
      QVERIFY(!find("shortcut:Ctrl+Shift+Return"));
      find("shortcutSearch")->setProperty("text", "Ctrl+Shift+K");
      QTRY_VERIFY(find("shortcut:Ctrl+Shift+K"));
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("shortcutSearch"));
      editor->forceActiveFocus();
      type("# Pending\n");
      click("backToConversation");
      click("cancelEdits");
      QTRY_VERIFY(find("editorSave")->isEnabled());
      window->close();
      QTRY_VERIFY(window->isVisible() && find("discardEdits"));
      click("cancelEdits");
      click("backToConversation");
      click("discardEdits");
      QTRY_VERIFY(!find("editorText"));
      QCOMPARE(read(), changed);
      QTRY_VERIFY(workspace.previewText().contains("print(label)"));
      workspace.closePreview();
      QCOMPARE(composer->property("text").toString(), "Keep the draft");
      return;
    }
    if (check == WindowCheck::ArchivedChat) {
      const auto project = workspace.activeId();
      QVERIFY(workspace.createSession(project));
      const auto id = workspace.activeProject()["sessionId"].toString();
      QVERIFY(workspace.archiveSession(project, id));
      const auto find = [&](const char *name) {
        return visibleItem(window->contentItem(), name);
      };
      const auto click = [&](QQuickItem *button) {
        QVERIFY(button && button->isEnabled());
        QVERIFY(waitForFrame(*window));
        QTest::mouseClick(
            window, Qt::LeftButton, {},
            button->mapToScene(button->boundingRect().center()).toPoint());
      };
      QVERIFY(QMetaObject::invokeMethod(window, "showSettings"));
      QTRY_VERIFY(find("settingsArchive"));
      click(find("settingsArchive"));
      for (const bool escape : {false, true}) {
        QTRY_VERIFY(find("deleteConversation"));
        click(find("deleteConversation"));
        QTRY_VERIFY(window->activeFocusItem() &&
                    window->activeFocusItem()->property("text").toString() ==
                        "Cancel");
        QPointer<QQuickItem> cancel = window->activeFocusItem();
        if (escape)
          QTest::keyClick(window, Qt::Key_Escape);
        else {
          captureSheet(*window, engine, appearance, "archive-confirm");
          click(cancel);
        }
        QTRY_VERIFY(!cancel || !cancel->isVisible());
        QVERIFY(find("settingsArchive") && find("deleteConversation"));
      }
      return;
    }
    if (check == WindowCheck::RemoveLocation) {
      window->resize(800, 560);
      const auto path = QStringLiteral("/Reading notes").repeated(48);
      QVERIFY(QMetaObject::invokeMethod(
          window, "confirmRemove", Q_ARG(QVariant, QStringLiteral("Reading")),
          Q_ARG(QVariant, path), Q_ARG(QVariant, true)));
      auto *rootItem = window->contentItem();
      QTRY_VERIFY(visibleItem(rootItem, "removeLocation"));
      auto *pane = visibleItem(rootItem, "removeLocation");
      auto *records = visibleItem(rootItem, "removeProjectRecords");
      QVERIFY(records);
      auto *view = pane->property("contentItem").value<QQuickItem *>();
      QVERIFY(view);
      QTRY_VERIFY(view->height() > 0 &&
                  view->property("contentHeight").toReal() > view->height());
      // The popup can be visible before the first layout pass.
      QTRY_VERIFY(records->height() > 0 &&
                  pane->mapToItem(records, {0, pane->height()}).y() <= 0);
      const auto origin = records->mapToScene(QPointF());
      QVERIFY(origin.y() + records->height() <= window->height());
      const auto point =
          pane->mapToScene(pane->boundingRect().center()).toPoint();
      QWheelEvent wheel(point, window->mapToGlobal(point), {}, {0, -360},
                        Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
      QCoreApplication::sendEvent(window, &wheel);
      QTRY_VERIFY(view->property("contentY").toReal() > 0);
      QCOMPARE(records->mapToScene(QPointF()), origin);
      QVERIFY(!records->property("checked").toBool());
      auto *sheet = window->findChild<QObject *>("removeProjectDialog");
      auto *cancel = visibleItem(rootItem, "cancelRemoveProject");
      QVERIFY(sheet && cancel);
      const auto checkHeading = [&](const char *glyph, const char *role) {
        QCOMPARE(sheet->property("glyph").toString(),
                 QString::fromLatin1(glyph));
        QCOMPARE(sheet->property("ink").value<QColor>(),
                 appearance.chromeColor(role, appearance.themeMode()));
      };
      checkHeading("list_remove", "IconList");
      const auto cancelOrigin = cancel->mapToScene(QPointF());
      QTest::mouseClick(
          window, Qt::LeftButton, {},
          records->mapToScene(records->boundingRect().center()).toPoint());
      QTRY_VERIFY(records->property("checked").toBool());
      checkHeading("trash", "IconError");
      QVERIFY(waitForFrame(*window));
      QCOMPARE(records->mapToScene(QPointF()), origin);
      QCOMPARE(cancel->mapToScene(QPointF()), cancelOrigin);
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!visibleItem(rootItem, "removeLocation"));
      QVERIFY(QMetaObject::invokeMethod(
          window, "confirmRemove", Q_ARG(QVariant, QStringLiteral("Reading")),
          Q_ARG(QVariant, path), Q_ARG(QVariant, true)));
      QTRY_VERIFY(visibleItem(rootItem, "removeLocation"));
      QVERIFY(!records->property("checked").toBool());
      checkHeading("list_remove", "IconList");
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!visibleItem(rootItem, "removeLocation"));
      return;
    }
    if (check == WindowCheck::Images) {
      auto *main = visibleItem(window->contentItem(), "requestComposer");
      auto *side = visibleItem(window->contentItem(), "sideChatComposer");
      QVERIFY(main && side);
      QImage image(640, 320, QImage::Format_ARGB32);
      image.fill(Qt::red);
      QGuiApplication::clipboard()->setImage(image);
      const auto paste = [&](QQuickItem *editor) {
        editor->forceActiveFocus();
        QTest::keySequence(window, QKeySequence::Paste);
      };
      paste(main);
      QTRY_COMPARE(workspace.draftContext().size(), 1);
      QVERIFY(workspace.draft().isEmpty());
      QTRY_VERIFY(main->property("canSubmit").toBool());
      const auto find = [&](const char *name) {
        return visibleItem(window->contentItem(), name);
      };
      // An async decode can finish before the ListView has laid out its
      // delegate. Check the rendered fixture at the actual click position.
      const auto showsRedImage = [&](const char *name) {
        const auto frame = window->grabWindow();
        const auto *item = find(name);
        if (!item || item->width() <= 0 || item->height() <= 0)
          return false;
        const auto point = item->mapToScene(item->boundingRect().center());
        const auto pixel = (point * window->devicePixelRatio()).toPoint();
        return frame.valid(pixel) && frame.pixelColor(pixel) == QColor(Qt::red);
      };
      const auto clickImageControl = [&](const char *name) {
        QTRY_VERIFY(find(name) && find(name)->isEnabled());
        QVERIFY(waitForFrame(*window));
        auto *control = find(name);
        QVERIFY(control && control->isEnabled());
        QTest::mouseClick(
            window, Qt::LeftButton, {},
            control->mapToScene(control->boundingRect().center()).toPoint());
      };
      QTRY_VERIFY(showsRedImage("imagePreview:0"));
      clickImageControl("imagePreview:0");
      QTRY_VERIFY(find("imageViewer"));
      QTRY_VERIFY(find("attachmentViewerImage") &&
                  find("attachmentViewerImage")->property("ready").toBool());
      QTRY_VERIFY(showsRedImage("attachmentViewerImage"));
      const auto *viewport = find("imageViewer");
      const auto center =
          viewport->mapToScene(viewport->boundingRect().center()).toPoint();
      QWheelEvent zoom(center, window->mapToGlobal(center), {}, {0, 120},
                       Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
      QCoreApplication::sendEvent(window, &zoom);
      QTRY_VERIFY(viewport->property("contentWidth").toReal() >
                  viewport->width());
      QVERIFY(waitForFrame(*window));
      QVERIFY(showsRedImage("imageViewer"));
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("imageViewer"));
      const auto imageRoot =
          workspace.activeProject().value("imageRoot").toString();
      const auto ref = workspace.draftContext().first().toMap();
      const auto bytes = storedImagePng(imageRoot, ref);
      QVERIFY(!bytes.isEmpty());
      // A map with the right values is not a request issued by the composer.
      AttachmentPreview preview;
      QVERIFY(preview.setProperty("request", QVariantMap{{"root", imageRoot},
                                                         {"reference", ref},
                                                         {"thumbnail", true}}));
      QVERIFY(!preview.loading() && !preview.ready());
      QVERIFY(!images.preview(imageRoot + "/other", ref, true).isValid());
      auto changed = ref;
      changed["width"] = image.width() + 1;
      QVERIFY(storedImagePng(imageRoot, changed).isEmpty());
      changed = ref;
      changed["sha256"] = "../" + ref.value("sha256").toString();
      QVERIFY(storedImagePng(imageRoot, changed).isEmpty());
      // A replaced file can have the same size and PNG dimensions. Neither
      // the full viewer nor Attach again can rely on the thumbnail's check.
      QFile stored(QDir(imageRoot).filePath(
          "attachments/images/" + ref.value("sha256").toString() + ".png"));
      QVERIFY(stored.open(QIODevice::ReadWrite));
      QVERIFY(stored.seek(bytes.size() - 1));
      QVERIFY(stored.putChar(char(bytes.back() ^ 1)));
      stored.close();
      QVERIFY(storedImagePng(imageRoot, ref).isEmpty());
      {
        // Keep the workspace error dialog out of the remaining input checks.
        const QSignalBlocker blockError(&workspace);
        QVERIFY(!images.reuse(imageRoot, ref, false));
      }
      QCOMPARE(workspace.draftContext().size(), 1);
      // Reopen with a valid but different PNG while the original thumbnail
      // is still visible. The viewer must verify the saved bytes again.
      QImage replacement(image.size(), image.format());
      replacement.fill(Qt::blue);
      QVERIFY(replacement.save(stored.fileName()));
      clickImageControl("imagePreview:0");
      QTRY_VERIFY(find("imagePreviewUnavailable"));
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("imageViewer"));
      QVERIFY(stored.open(QIODevice::WriteOnly | QIODevice::Truncate));
      QCOMPARE(stored.write(bytes), bytes.size());
      stored.close();
      QCOMPARE(storedImagePng(imageRoot, ref), bytes);
      clickImageControl("removeImage:0");
      QTRY_VERIFY(workspace.draftContext().isEmpty());
      paste(main);
      QTRY_COMPARE(workspace.draftContext().size(), 1);
      paste(side);
      QTRY_COMPARE(workspace.sideChat()->draftContext().size(), 1);
      QVERIFY(side->property("canSubmit").toBool());
      QCOMPARE(workspace.draftContext().size(), 1);
      workspace.removeContext(0);
      QTRY_VERIFY(!main->property("canSubmit").toBool());
      const auto file = directory.filePath("second.png");
      image.fill(Qt::blue);
      QVERIFY(image.save(file));
      const auto at = main->mapToScene(main->boundingRect().center()).toPoint();
      QMimeData mime;
      mime.setUrls({QUrl::fromLocalFile(file)});
      QDragEnterEvent enter(QPointF(at), Qt::CopyAction, &mime, Qt::LeftButton,
                            {});
      QCoreApplication::sendEvent(window, &enter);
      QVERIFY(enter.isAccepted());
      QDropEvent drop(at, Qt::CopyAction, &mime, Qt::LeftButton, {});
      QCoreApplication::sendEvent(window, &drop);
      QVERIFY(drop.isAccepted());
      QTRY_COMPARE(workspace.draftContext().size(), 1);
      QVERIFY(workspace.activeProject()["objects"].toList().isEmpty());
      QVERIFY(workspace.draftContext().first() !=
              workspace.sideChat()->draftContext().first());
      QGuiApplication::clipboard()->setText("plain");
      paste(main);
      QTRY_COMPARE(workspace.draft(), QString("plain"));
      return;
    }
    if (check == WindowCheck::ObjectDrop)
      return checkObjectDrop(window, workspace, engine, appearance,
                             QDir(directory.path()));
    if (check == WindowCheck::Paths) {
      const QDir root(directory.filePath("project"));
      QVERIFY(root.mkdir("Tabs"));
      for (const auto *file : {"alpha.txt", "beta.txt", "gamma.txt"}) {
        QFile sample(root.filePath(file));
        QVERIFY(sample.open(QIODevice::WriteOnly));
      }
      auto *picker = window->findChild<QObject *>("objectFileDialog");
      QVERIFY(picker);
      const auto find = [&](const char *id) {
        return visibleItem(window->contentItem(), id);
      };
      QVERIFY(picker->setProperty("currentFolder",
                                  QUrl::fromLocalFile(root.path())));
      QSignalSpy accepted(picker, SIGNAL(accepted()));
      QVERIFY(QMetaObject::invokeMethod(picker, "open"));
      QTRY_VERIFY(find("pickerEntry:gamma.txt"));
      captureSheet(*window, engine, appearance, "path-picker");
      const auto checkHeading = [&](const QString &glyph) {
        auto *drag = find("pickerTitleDrag");
        QVERIFY(drag);
        auto *heading = drag->parentItem();
        QCOMPARE(heading->property("glyph").toString(), glyph);
        QCOMPARE(heading->property("indent").toInt() == 0, glyph.isEmpty());
      };
      checkHeading({});
      QTRY_VERIFY(find("pickerPlace:home"));
      QCOMPARE(
          find("pickerPlace:home")->property("glyphColor").value<QColor>(),
          appearance.chromeColor("RowIconNavigation", appearance.themeMode()));
      const auto click = [&](const char *id,
                             Qt::KeyboardModifiers modifiers = {}) {
        auto *item = find(id);
        QVERIFY(item);
        QTest::mouseClick(
            window, Qt::LeftButton, modifiers,
            item->mapToScene(item->boundingRect().center()).toPoint());
      };
      const auto selected = [&] {
        return find("pickerForm")
            ->property("selected")
            .value<QJSValue>()
            .toVariant()
            .toList();
      };
      const auto bounds = [&] {
        return QRect(picker->property("x").toInt(),
                     picker->property("y").toInt(),
                     picker->property("width").toInt(),
                     picker->property("height").toInt());
      };
      const auto drag = [&](QPoint from, QPoint delta) {
        QTest::mousePress(window, Qt::LeftButton, {}, from);
        QTest::mouseMove(window, from + delta / 2);
        QTest::mouseMove(window, from + delta);
        QTest::mouseRelease(window, Qt::LeftButton, {}, from + delta);
      };
      // Tab can land on the list before a file has been chosen.
      auto *entries = find("pickerEntries");
      QVERIFY(entries);
      entries->forceActiveFocus(Qt::TabFocusReason);
      QTRY_VERIFY(entries->hasActiveFocus());
      QCOMPARE(entries->property("currentIndex").toInt(), -1);
      QVERIFY(selected().isEmpty());
      QCOMPARE(QQmlProperty(entries->parentItem(), "border.color")
                       .read()
                       .value<QColor>()
                       .alpha() > 0,
               appearance.highContrast());
      QCOMPARE(bool(find("pickerHeadingFocus")), !appearance.highContrast());
      click("pickerEntry:alpha.txt");
      QTRY_COMPARE(selected().size(), 1);
      QVERIFY(!find("pickerHeadingFocus"));
      const auto *palette =
          engine.singletonInstance<QObject *>("NeverD.Harness", "Theme");
      QVERIFY(palette);
      QCOMPARE(entries->parentItem()->property("color").value<QColor>(),
               palette->property("toolPaper").value<QColor>());
      auto *face = find("pickerEntry:alpha.txt")
                       ->property("background")
                       .value<QQuickItem *>();
      QVERIFY(face);
      QCOMPARE(face->property("color").value<QColor>(),
               palette->property("toolRowSelected").value<QColor>());
      const auto rowEdge = [&] {
        return QQmlProperty(face, "border.color").read().value<QColor>();
      };
      QCOMPARE(rowEdge().alpha() > 0, appearance.highContrast());
      find("pickerName")->forceActiveFocus(Qt::TabFocusReason);
      entries->forceActiveFocus(Qt::BacktabFocusReason);
      QTRY_COMPARE(rowEdge(), palette->property("quietFocus").value<QColor>());
      QCOMPARE(selected().size(), 1);
      // Drag the actual heading, then the lower-right corner. Neither
      // gesture should move the application window or lose the selection.
      const auto host = window->geometry();
      const auto initial = bounds();
      const auto title = [&] { return bounds().topLeft() + QPoint(90, 18); };
      drag(title(), QPoint(80, 32));
      QTRY_COMPARE(bounds().topLeft(), initial.topLeft() + QPoint(80, 32));
      const auto moved = bounds();
      drag(moved.bottomRight() - QPoint(2, 2), QPoint(-100, -60));
      QTRY_COMPARE(bounds().size(), initial.size() - QSize(100, 60));
      QCOMPARE(bounds().topLeft(), moved.topLeft());
      const auto smaller = bounds();
      QTest::mouseDClick(window, Qt::LeftButton, {}, title());
      QTRY_VERIFY(bounds().width() > initial.width());
      click("pickerMaximize");
      QTRY_COMPARE(bounds(), smaller);
      drag(title(), QPoint(-480, -240));
      QVERIFY(bounds().left() < smaller.left());
      QVERIFY(QRect(QPoint(), window->size()).contains(bounds()));
      QCOMPARE(selected().size(), 1);
      QCOMPARE(window->geometry(), host);
      QCOMPARE(accepted.size(), 0);
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("pickerEntries"));
      QVERIFY(QMetaObject::invokeMethod(picker, "open"));
      QTRY_VERIFY(find("pickerEntry:gamma.txt"));
      QCOMPARE(bounds(), initial);
      auto *close = find("pickerClose");
      QVERIFY(close);
      QTest::mouseMove(
          window, close->mapToScene(close->boundingRect().center()).toPoint());
      QTRY_COMPARE(
          close->property("ink").value<QColor>(),
          appearance.chromeColor("WindowCloseText", appearance.themeMode()));
      click("pickerClose");
      QTRY_VERIFY(!find("pickerEntries"));
      QVERIFY(window->isVisible());
      QCOMPARE(accepted.size(), 0);
      QVERIFY(QMetaObject::invokeMethod(picker, "open"));
      QTRY_VERIFY(find("pickerEntry:gamma.txt"));
      // A pasted file path should land in its folder without importing it.
      const auto pastePath = [&](const QString &path) {
        QTest::keyClick(window, Qt::Key_L, Qt::ControlModifier);
        auto *location = find("pickerLocation");
        QVERIFY(location && location->hasActiveFocus());
        QVERIFY(location->setProperty("text", path));
        QTest::keyClick(window, Qt::Key_Return);
      };
      pastePath(root.filePath("Tabs"));
      QTRY_VERIFY(find("pickerName")->hasActiveFocus());
      const auto folder = [&] {
        return picker->property("currentFolder").toUrl().fileName();
      };
      QTRY_COMPARE(folder(), QStringLiteral("Tabs"));
      // The recreated buttons can be visible at the same origin until the
      // first layout. Clicking Tabs edits the path instead of going up.
      QVERIFY(waitForFrame(*window));
      auto *projectCrumb = find("pickerCrumb:project");
      auto *tabsCrumb = find("pickerCrumb:Tabs");
      QVERIFY(projectCrumb && tabsCrumb);
      QVERIFY(
          !projectCrumb->mapRectToItem(tabsCrumb, projectCrumb->boundingRect())
               .intersects(tabsCrumb->boundingRect()));
      QSignalSpy pressed(projectCrumb, SIGNAL(pressed()));
      click("pickerCrumb:project");
      QCOMPARE(pressed.size(), 1);
      QTRY_COMPARE(folder(), root.dirName());
      QTRY_VERIFY(find("pickerEntry:beta.txt"));
      click("pickerPathEdit");
      QTRY_VERIFY(find("pickerLocation")->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(find("pickerName")->hasActiveFocus());
      QCOMPARE(accepted.size(), 0);
      pastePath(root.filePath("beta.txt"));
      QTRY_COMPARE(find("pickerName")->property("text").toString(), "beta.txt");
      QVERIFY(find("pickerAccept")->isEnabled());
      QCOMPARE(accepted.size(), 0);
      QTRY_VERIFY(find("pickerEntry:beta.txt"));
      click("sortPickerNames");
      QTRY_VERIFY(find("pickerEntry:beta.txt"));
      click("sortPickerSizes");
      QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
      QTRY_VERIFY(find("pickerFilter")->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_N,
                      Qt::ControlModifier | Qt::ShiftModifier);
      QTRY_VERIFY(find("pickerFolderName") &&
                  find("pickerFolderName")->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(find("pickerName") && find("pickerName")->hasActiveFocus());
      QCOMPARE(accepted.size(), 0);
      click("pickerEntry:alpha.txt");
      QTRY_COMPARE(selected().size(), 1);
      click("pickerEntry:gamma.txt", Qt::ControlModifier);
      QTRY_COMPARE(selected().size(), 2);
      click("pickerEntry:alpha.txt", Qt::ShiftModifier);
      QTRY_COMPARE(selected().size(), 3);
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("pickerEntries"));
      QCOMPARE(accepted.size(), 0);
      // A long final breadcrumb must never push Edit into Show hidden.
      const QString leaf(72, u'W');
      const QString name = QString(80, u'W') + QStringLiteral(".md");
      QVERIFY(root.mkdir(leaf));
      const QDir sub(root.filePath(leaf));
      QFile note(sub.filePath(name));
      QVERIFY(note.open(QIODevice::WriteOnly));
      note.close();
      const QSize originalSize = window->size();
      QVERIFY(picker->setProperty("currentFolder",
                                  QUrl::fromLocalFile(sub.path())));
      QVERIFY(QMetaObject::invokeMethod(picker, "open"));
      const auto entryId = QStringLiteral("pickerEntry:") + name;
      QTRY_VERIFY(visibleItem(window->contentItem(), entryId));
      QTRY_VERIFY(picker->property("opened").toBool());
      // The rail floats on the overlay at this size. It must not take
      // clicks meant for the dialog that was already open.
      QVERIFY(window->setProperty("sideOpen", true));
      window->resize(800, 560);
      QTRY_VERIFY(find("detailsPanel") &&
                  find("detailsPanel")->property("floating").toBool());
      QTRY_VERIFY(bounds().right() < window->width());
      QVERIFY(waitForFrame(*window));
      auto *trail = find("pickerTrail");
      auto *edit = find("pickerPathEdit");
      QVERIFY(trail && edit);
      QTRY_VERIFY(trail->boundingRect().contains(
          edit->mapRectToItem(trail, edit->boundingRect())));
      click("pickerPathEdit");
      QTRY_VERIFY(find("pickerLocation") &&
                  find("pickerLocation")->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(find("pickerName")->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_Up);
      auto *entry = visibleItem(window->contentItem(), entryId);
      QVERIFY(entry);
      auto *hint = entry->findChild<QObject *>("pickerEntryHint");
      QVERIFY(hint);
      QTRY_VERIFY(hint->property("visible").toBool());
      QCOMPARE(hint->property("text").toString(), name);
      QVERIFY(find("pickerEntries")->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_Tab);
      QTRY_VERIFY(!hint->property("visible").toBool());
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("pickerEntries"));
      QCOMPARE(accepted.size(), 0);
      window->resize(originalSize);
      picker = window->findChild<QObject *>("createFolderDialog");
      QVERIFY(picker && picker->setProperty("currentFolder",
                                            QUrl::fromLocalFile(root.path())));
      QVERIFY(QMetaObject::invokeMethod(picker, "open"));
      QTRY_VERIFY(find("pickerEntry:Tabs"));
      checkHeading({});
      QVERIFY(!find("pickerEntry:gamma.txt"));
      click("pickerEntry:Tabs");
      click("pickerAccept");
      QTRY_VERIFY(!find("pickerEntries"));
      QCOMPARE(picker->property("selectedFolder").toUrl().toLocalFile(),
               root.filePath("Tabs"));
      picker = window->findChild<QObject *>("exportSessionDialog");
      QVERIFY(picker && picker->setProperty("currentFolder",
                                            QUrl::fromLocalFile(root.path())));
      QVERIFY(QMetaObject::invokeMethod(picker, "open"));
      QTRY_VERIFY(find("pickerEntry:Tabs"));
      checkHeading(QStringLiteral("save"));
      click("pickerClose");
      QTRY_VERIFY(!find("pickerEntries"));
#ifdef Q_OS_MACOS
      // The workbench path resolver accepts the application package itself.
      QVERIFY(root.mkpath("Example.app/Contents/MacOS"));
      picker = window->findChild<QObject *>("workbenchFileDialog");
      QVERIFY(picker && picker->setProperty("currentFolder",
                                            QUrl::fromLocalFile(root.path())));
      QVERIFY(QMetaObject::invokeMethod(picker, "open"));
      QTRY_VERIFY(find("pickerEntry:Example.app"));
      click("pickerEntry:Example.app");
      QCOMPARE(find("pickerName")->property("text").toString(), "Example.app");
      click("pickerAccept");
      QTRY_VERIFY(!find("pickerEntries"));
      QCOMPARE(picker->property("selectedFile").toUrl().toLocalFile(),
               root.filePath("Example.app"));
#endif
      return;
    }
    if (check == WindowCheck::Source)
      return checkSourceNavigation(window, workspace,
                                   directory.filePath("project"));
    if (check == WindowCheck::Files)
      return checkProjectFiles(window, appearance, workspace,
                               directory.filePath("project"));
    if (check == WindowCheck::Context) {
      // Keep the picker open across import, including in a side chat.
      const auto find = [&](const char *id) {
        return visibleItem(window->contentItem(), id);
      };
      QVERIFY(QMetaObject::invokeMethod(window, "showContextPicker",
                                        Q_ARG(QVariant, true)));
      QTRY_VERIFY(find("addContextObject"));
      QVERIFY(!find("attachContextObject"));
      QFile file(directory.filePath("test.sys"));
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("Sample document");
      file.close();
      workspace.addObject(file.fileName());
      QTRY_VERIFY(find("attachContextObject"));
      QVERIFY(!find("addContextObject"));
      QVERIFY(find("attachContextObject")->isEnabled());
      QVERIFY(
          !workspace.selectedObject().value("canSetFunctionModes").toBool());
      QVERIFY(QMetaObject::invokeMethod(find("attachContextObject"), "click"));
      QTRY_COMPARE(workspace.sideChat()->draftContext().size(), 1);
      QVERIFY(workspace.draftContext().isEmpty());
      return;
    }
    if (check == WindowCheck::SideChat) {
      for (const auto *name :
           {"projectFilesButton", "sideChatButton", "goalButton"})
        checkCommandInk(*window, engine,
                        visibleItem(window->contentItem(), name));
      auto *main = visibleItem(window->contentItem(), "requestComposer");
      QVERIFY(main);
      main->forceActiveFocus();
      main->setProperty("text", "Main draft");
      const auto open = [&] {
        QTest::keyClick(window, Qt::Key_S,
                        Qt::ControlModifier | Qt::AltModifier);
      };
      open();
      QTRY_VERIFY(workspace.sideChat());
      auto *side = visibleItem(window->contentItem(), "sideChatComposer");
      QVERIFY(side);
      QTRY_VERIFY(side->hasActiveFocus());
      const auto id = workspace.sideChat()->id();
      side->setProperty("text", "Side draft");
      side->setProperty("cursorPosition", 3);
      QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
      QTRY_VERIFY(side->property("text").toString().isEmpty());
      QCOMPARE(workspace.draft(), "Main draft");
      QTRY_VERIFY(visibleItem(window->contentItem(), "restoreDraft"));
      QVERIFY(QMetaObject::invokeMethod(
          visibleItem(window->contentItem(), "restoreDraft"), "click"));
      QTRY_COMPARE(side->property("text").toString(), "Side draft");
      QCOMPARE(side->property("cursorPosition").toInt(), 3);
      QTest::keyClick(window, Qt::Key_B, Qt::ControlModifier);
      QTRY_VERIFY(!side->isVisible());
      window->resize(900, 720); // Reopen in a floating pane.
      main->forceActiveFocus();
      open();
      QTRY_VERIFY(side->isVisible() && side->hasActiveFocus());
      auto *rail = visibleItem(window->contentItem(), "detailsPanel");
      QVERIFY(rail && rail->property("floating").toBool());
      open();
      QCOMPARE(workspace.sideChat()->id(), id);
      QCOMPARE(workspace.sideChats().size(), 1);
      QCOMPARE(side->property("text").toString(), "Side draft");
      QCOMPARE(main->property("text").toString(), "Main draft");
      QVERIFY(workspace.sideChat()->messages().isEmpty());
      QQmlExpression(qmlContext(side), side, "insertPrompt('Literal @')")
          .evaluate();
      const QString draft = "Side draft\nLiteral @";
      QCOMPARE(workspace.sideChat()->draft(), draft);
      QVERIFY(workspace.createSideChat());
      QTRY_VERIFY(side->property("text").toString().isEmpty());
      side->forceActiveFocus();
      QVERIFY(workspace.selectSideChat(id));
      QTRY_COMPARE(side->property("text").toString(), draft);
      QCOMPARE(workspace.sideChat()->draft(), draft);
      QCOMPARE(side->property("cursorPosition"), side->property("length"));

      // Even in a floating pane the session title opens across the whole
      // toolbar. Browsing with arrows must not move the saved check mark.
      auto *chooser = visibleItem(window->contentItem(), "sideChatChooser");
      QVERIFY(chooser);
      QVERIFY(chooser->property("quiet").toBool());
      QTRY_COMPARE(chooser->property("count").toInt(), 2);
      QTRY_COMPARE(chooser->property("currentValue").toString(), id);
      chooser->forceActiveFocus(Qt::TabFocusReason);
      QTest::keyClick(window, Qt::Key_Space);
      auto *popup = chooser->property("popup").value<QObject *>();
      QVERIFY(popup);
      QTRY_VERIFY(popup->property("opened").toBool());
      QVERIFY(popup->property("width").toReal() > chooser->width());
      const auto selected = chooser->property("currentIndex").toInt();
      const auto mark = [&] {
        return visibleItem(window->contentItem(), "choiceCheck");
      };
      QTRY_VERIFY(mark());
      QTest::keyClick(window, selected ? Qt::Key_Up : Qt::Key_Down);
      QTRY_COMPARE(chooser->property("highlightedIndex").toInt(), 1 - selected);
      QVERIFY(popup->property("opened").toBool());
      QCOMPARE(chooser->property("currentValue").toString(), id);
      QVERIFY(mark());
      QCOMPARE(mark()->parentItem()->property("index").toInt(), selected);
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!popup->property("visible").toBool());
      QCOMPARE(workspace.sideChat()->id(), id);
      QCOMPARE(side->property("text").toString(), draft);
      return;
    }
    if (check == WindowCheck::Selection)
      return checkComposerMouseSelection(window, workspace);
    if (check == WindowCheck::Repeat)
      return checkCommandRepeat(window, workspace);
    if (check == WindowCheck::SettingsIcons) {
      window->resize(1536, 810);
      QTest::mouseMove(window, {1, 1});
      const auto *theme =
          engine.singletonInstance<QObject *>("NeverD.Harness", "Theme");
      QVERIFY(theme);
      const auto find = [window](const char *name) {
        return visibleItem(window->contentItem(), name);
      };
      QTRY_VERIFY(find("sideComposerModel"));
      const auto captures = qEnvironmentVariable("NEVERD_HARNESS_UI_CAPTURES");
      auto prefs = appearance.preferences();
      prefs["language"] = "zh-CN";
      prefs["interfacePx"] = 14;
      for (const auto *choice :
           {"dark", "light", "hc-dark", "hc-light", "system"}) {
        prefs["theme"] = choice;
        QCOMPARE(appearance.save(prefs), QString{});
        engine.retranslate();
        QVERIFY(waitForFrame(*window));
        const auto blue =
            appearance.chromeColor("IconSettings", appearance.themeMode());
        // Only the two settings marks carry blue, not their labels or the
        // adjacent keyboard. Both composers use the same model control.
        for (const auto *name :
             {"composerModel", "sideComposerModel", "sidebarSettings"}) {
          auto *button = find(name);
          QVERIFY2(button && button->isEnabled(), name);
          checkButtonInk(button, blue);
          button->setEnabled(false);
          checkButtonInk(button, theme->property("disabledText"));
          button->setEnabled(true);
          checkButtonInk(button, blue);
        }
        QCOMPARE(find("composerModel")->property("text").toString(),
                 QStringLiteral("scroll-test"));
        QCOMPARE(find("composerModel")->property("foreground"),
                 theme->property("secondary"));
        QCOMPARE(find("sidebarSettings")->property("foreground"),
                 theme->property("text"));
        checkButtonInk(find("showShortcuts"), theme->property("secondary"));
        if (!captures.isEmpty()) {
          QVERIFY(waitForFrame(*window));
          QVERIFY(window->grabWindow().save(captures + "/settings-icons-" +
                                            choice + ".png"));
        }
      }
      return;
    }
    if (check == WindowCheck::ModelForm) {
      window->resize(800, 560);
      const auto find = [&](const char *name) {
        return visibleItem(window->contentItem(), name);
      };
      auto *editor = find("requestComposer");
      QVERIFY(editor);
      QSignalSpy sends(editor, SIGNAL(submitRequested()));
      const auto open = [&](const char *command) {
        editor->forceActiveFocus();
        editor->setProperty("text", command);
        QTest::keyClick(window, Qt::Key_Return);
      };
      // Inline choices belong to this chat. They must not reset other
      // options, alter the global profile or submit the draft.
      auto *quick = find("quickEffort");
      QVERIFY(quick);
      QCOMPARE(quick->property("selection").toString(), "high");
      auto expected = workspace.modelSettings();
      auto *popup = quick->property("popup").value<QObject *>();
      QVERIFY(popup);
      editor->setProperty("text", "Keep my draft");
      editor->forceActiveFocus();
      QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
#ifdef Q_OS_MACOS
      constexpr auto control = Qt::MetaModifier;
#else
      constexpr auto control = Qt::ControlModifier;
#endif
      QTest::keyClick(window, Qt::Key_M, control | Qt::ShiftModifier);
      QTRY_VERIFY(popup->property("opened").toBool());
      // Reserve a full line for the label and check. The default padding
      // of a Basic delegate used to push both below the row center.
      auto *levels = popup->property("contentItem").value<QQuickItem *>();
      QVERIFY(levels);
      QTRY_VERIFY(levels->property("currentItem").value<QQuickItem *>());
      auto *row = levels->property("currentItem").value<QQuickItem *>();
      QTRY_VERIFY(row->property("availableHeight").toReal() >=
                  row->property("implicitContentHeight").toReal());
      // Moving the highlight is a preview, even with the pointer still on High.
      const int high = quick->property("currentIndex").toInt();
      QTest::mouseMove(window,
                       row->mapToScene(row->boundingRect().center()).toPoint());
      QTest::keyClick(window, Qt::Key_Down);
      QTRY_COMPARE(quick->property("highlightedIndex").toInt(), high + 1);
      QCOMPARE(quick->property("currentIndex").toInt(), high);
      QCOMPARE(workspace.modelSettings(), expected);
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!popup->property("visible").toBool());
      QTRY_VERIFY(editor->hasActiveFocus());
      QCOMPARE(editor->property("selectedText").toString(), "Keep my draft");
      QCOMPARE(workspace.modelSettings(), expected);

      editor->setProperty("text", "/effort ");
      auto *menu = editor->findChild<QObject *>("commandMenu");
      QVERIFY(menu);
      QTRY_VERIFY(menu->property("opened").toBool());
      auto *rows = menu->property("contentItem").value<QQuickItem *>();
      QVERIFY(rows);
      QTRY_COMPARE(rows->property("count").toInt(),
                   quick->property("count").toInt() + 1);
      // An unknown level must neither send a prompt nor change the model.
      open("/effort xhighest");
      QCOMPARE(editor->property("text").toString(), "/effort xhighest");
      QCOMPARE(workspace.modelSettings(), expected);
      editor->setProperty("text", "/effort x");
      QTest::keyClick(window, Qt::Key_Tab);
      QCOMPARE(editor->property("text").toString(), "/effort xhigh");
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_COMPARE(workspace.sessionModel()["effort"].toString(),
                   QStringLiteral("xhigh"));
      QCOMPARE(workspace.modelSettings(), expected);
      QTRY_COMPARE(quick->property("selection").toString(), "xhigh");
      QCOMPARE(editor->property("text").toString(), "");
      // Visible level names work too, including the two-word label.
      open("/effort default");
      QTRY_COMPARE(workspace.sessionModel()["effort"].toString(),
                   QStringLiteral(""));
      QCOMPARE(workspace.modelSettings(), expected);
      open("/effort Extra high");
      QTRY_COMPARE(workspace.sessionModel()["effort"].toString(),
                   QStringLiteral("xhigh"));
      QCOMPARE(workspace.modelSettings(), expected);
      open("/effort auto");
      QTRY_COMPARE(workspace.sessionModel()["effort"].toString(),
                   QStringLiteral(""));
      QCOMPARE(workspace.modelSettings(), expected);
      QTRY_COMPARE(quick->property("currentText").toString(), "Auto");
      QVERIFY(quick->property("defaultHint").toString().contains("model"));
      QTest::keyClick(window, Qt::Key_M, control | Qt::ShiftModifier);
      QTRY_VERIFY(popup->property("opened").toBool());
      QTest::keyClick(window, Qt::Key_Down);
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(!popup->property("visible").toBool());
      QTRY_COMPARE(workspace.sessionModel()["effort"].toString(),
                   QStringLiteral("low"));
      QCOMPARE(workspace.modelSettings(), expected);
      QTRY_COMPARE(quick->property("selection").toString(), "low");
      QTRY_VERIFY(editor->hasActiveFocus());
      open("/model");
      QTRY_VERIFY(find("saveModelSettings"));
      auto *form = find("modelForm");
      auto *advanced = find("advancedSettings");
      auto *effort = find("modelReasoningEffort");
      auto *bar = find("formScrollBar");
      QVERIFY(form && advanced && effort && bar);
      QTRY_COMPARE(effort->property("selection").toString(), "high");
      const auto rect = [form](QQuickItem *item) {
        return item->mapRectToItem(form, item->boundingRect());
      };
      QTRY_VERIFY(bar->width() > 0 && bar->property("size").toReal() < 1);
      QVERIFY(rect(effort).right() < rect(bar).left());
      QVERIFY(rect(bar).right() <= form->width());
      const auto save = rect(find("saveModelSettings"));
      QVERIFY(save.top() >= form->height());

      // Grab the visible title, not the model field or the application frame.
      auto *heading = find("modelSettingsHeading");
      auto *model = find("modelName");
      QVERIFY(heading && model);
      QVERIFY(find("subscriptionSelector") && find("modelApiUrl") &&
              find("modelApiKey") && find("modelProtocol"));
      QVERIFY(!find("subscriptionSignIn"));
      QCOMPARE(workspace.subscriptionLogin().value("status").toString(),
               "idle");
      const auto topLeft = [heading] {
        return heading->mapToScene(QPointF()).toPoint();
      };
      const auto home = topLeft();
      const auto host = window->geometry();
      const auto dragTitle = [&](QPoint start, QPoint delta) {
        QTest::mousePress(window, Qt::LeftButton, {}, start);
        QTest::mouseMove(window, start + delta / 2);
        QTest::mouseMove(window, start + delta);
        QTest::mouseRelease(window, Qt::LeftButton, {}, start + delta);
      };
      model->forceActiveFocus(Qt::TabFocusReason);
      const auto draft = model->property("text");
      const QPoint gripOffset(74, 16);
      const QPoint delta(12, 10);
      dragTitle(home + gripOffset, delta);
      QTRY_COMPARE(topLeft(), home + delta);
      QCOMPARE(window->geometry(), host);
      QCOMPARE(model->property("text"), draft);
      QVERIFY(model->hasActiveFocus());
      QCOMPARE(rect(find("saveModelSettings")), save);
      dragTitle(topLeft() + QPoint(heading->width() - 18, 16), {-250, -100});
      QTRY_VERIFY(topLeft().x() < home.x() && topLeft().y() < home.y());
      QVERIFY(topLeft().x() >= 0 && topLeft().y() >= 0);
      QTest::mouseDClick(window, Qt::LeftButton, {}, topLeft() + gripOffset);
      QTRY_COMPARE(topLeft(), home);

      const auto start = rect(advanced).top();
      const auto wheel = [&](int angle, int pixels,
                             Qt::ScrollPhase phase = Qt::NoScrollPhase) {
        const auto point =
            form->mapToScene(form->boundingRect().center()).toPoint();
        QWheelEvent event(point, window->mapToGlobal(point), {0, pixels},
                          {0, angle}, Qt::NoButton, Qt::NoModifier, phase,
                          false);
        QCoreApplication::sendEvent(window, &event);
      };
      wheel(-120, -3);
      QTRY_VERIFY(start - rect(advanced).top() >= 96);
      QTest::qWait(120);
      const auto moved = rect(advanced).top();
      wheel(120, 17, Qt::ScrollUpdate);
      QCOMPARE(rect(advanced).top(), moved + 17);
      wheel(0, -8, Qt::ScrollMomentum);
      QCOMPARE(rect(advanced).top(), moved + 9);
      wheel(120, 0);
      QTRY_COMPARE(rect(advanced).top(), start);
      const auto grip =
          bar->mapToScene(
                 QPointF(bar->width() / 2,
                         bar->height() * bar->property("size").toReal() / 2))
              .toPoint();
      const auto target = grip + QPoint(0, int(bar->height() / 4));
      QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, grip);
      QTest::mouseMove(window, target);
      QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, target);
      QTRY_VERIFY(rect(advanced).top() < start);
      QCOMPARE(rect(find("saveModelSettings")), save);

      // Keyboard navigation must bring the entire control into view, not
      // just move the focus outline below the fixed actions.
      effort->forceActiveFocus(Qt::TabFocusReason);
      QTRY_VERIFY(form->boundingRect().contains(rect(effort)));
      QCOMPARE(rect(find("saveModelSettings")), save);
      // At 2x the software renderer could place the whole form texture
      // above the viewport. Check what was drawn, not just the hit box.
      auto *face = effort->property("background").value<QQuickItem *>();
      QVERIFY(face);
      const auto fieldFill = [&] {
        const QImage frame = window->grabWindow();
        // Inside the top edge, clear of the text and the right-hand arrow.
        const auto point = face->mapToScene(QPointF(face->width() / 2, 4));
        const auto pixel = (point * window->devicePixelRatio()).toPoint();
        return frame.valid(pixel) ? frame.pixelColor(pixel) : QColor{};
      };
      QTRY_COMPARE(fieldFill().rgba(),
                   face->property("color").value<QColor>().rgba());
      dragTitle(topLeft() + gripOffset, delta);
      QTRY_COMPARE(topLeft(), home + delta);
      QVERIFY(effort->hasActiveFocus());
      QVERIFY(form->boundingRect().contains(rect(effort)));
      QVERIFY(QMetaObject::invokeMethod(advanced, "click"));
      QVERIFY(!effort->isVisible());
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("saveModelSettings"));

      const auto profile = workspace.modelSettings();
      open("/effort");
      QTRY_VERIFY(find("sessionEffort") &&
                  find("sessionEffort")->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("saveSessionModel"));
      QCOMPARE(workspace.modelSettings(), profile);
      QCOMPARE(quick->property("selection").toString(), "low");
      auto *change = find("composerModel");
      QVERIFY(change && QMetaObject::invokeMethod(change, "click"));
      QTRY_VERIFY(find("sessionModelName") && find("saveSessionModel"));
      auto *local = find("sessionModelName");
      local->forceActiveFocus();
      QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
      QTest::keyClick(window, Qt::Key_B);
      QTRY_VERIFY(!find("sessionFollowModel")->property("checked").toBool());
      local->setProperty("text", "notes-compact");
      QVERIFY(QMetaObject::invokeMethod(find("saveSessionModel"), "click"));
      QTRY_COMPARE(workspace.sessionModel()["model"].toString(),
                   QStringLiteral("notes-compact"));
      QCOMPARE(workspace.sideSessionModel()["model"].toString(),
               QStringLiteral("scroll-test"));
      QCOMPARE(workspace.modelSettings(), profile);
      QTRY_COMPARE(change->property("currentModel").toString(),
                   QStringLiteral("notes-compact"));
      QVERIFY(QMetaObject::invokeMethod(change, "click"));
      QTRY_VERIFY(find("sessionFollowModel") && find("sessionFollowEffort"));
      captureSheet(*window, engine, appearance, "session-model");
      QTRY_COMPARE(find("sessionEffort")->property("currentText").toString(),
                   QStringLiteral("Low"));
      // On reopening, the fields can be visible while their checkboxes
      // still have zero width. Click the painted controls, not the slots.
      QVERIFY(waitForFrame(*window));
      for (const auto *name :
           {"sessionFollowModel", "sessionFollowEffort", "saveSessionModel"}) {
        auto *button = find(name);
        QVERIFY2(button && button->isEnabled() && !button->size().isEmpty(),
                 name);
        QTest::mouseClick(
            window, Qt::LeftButton, {},
            button->mapToScene(button->boundingRect().center()).toPoint());
      }
      QTRY_VERIFY(workspace.sessionModel()["overrides"].toMap().isEmpty());
      QTRY_COMPARE(quick->property("selection").toString(), "high");
      QCOMPARE(workspace.modelSettings(), profile);
      open("/model");
      QTRY_VERIFY(effort->isVisible());
      auto *protocol = find("modelProtocol");
      QVERIFY(protocol);
      QTRY_VERIFY(form->boundingRect().contains(rect(protocol)));
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("saveModelSettings"));
      // A hidden software layer must not retain a detached popup's window.
      QTRY_VERIFY(!form->window());
      // The side composer edits the child chat, never its parent.
      window->resize(1536, 810);
      QTRY_VERIFY(find("sideComposerModel") && find("sideQuickEffort"));
      auto *sideQuick = find("sideQuickEffort");
      QVERIFY(
          QMetaObject::invokeMethod(sideQuick, "pick", Q_ARG(QVariant, "low")));
      QTRY_COMPARE(workspace.sideSessionModel()["effort"].toString(), "low");
      QCOMPARE(workspace.sessionModel()["effort"].toString(), "high");
      QVERIFY(QMetaObject::invokeMethod(find("sideComposerModel"), "click"));
      QTRY_VERIFY(find("sessionModelName") && find("sessionFollowEffort"));
      QVERIFY(!find("sessionFollowEffort")->property("checked").toBool());
      auto *sideId = find("sessionModelName");
      sideId->forceActiveFocus();
      QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
      QTest::keyClick(window, Qt::Key_C);
      QVERIFY(QMetaObject::invokeMethod(find("saveSessionModel"), "click"));
      QTRY_COMPARE(workspace.sideSessionModel()["model"].toString(), "c");
      QCOMPARE(workspace.sessionModel()["model"].toString(), "scroll-test");
      QVERIFY(QMetaObject::invokeMethod(sideQuick, "pick",
                                        Q_ARG(QVariant, "global")));
      QTRY_COMPARE(workspace.sideSessionModel()["effort"].toString(), "high");
      QVERIFY(!workspace.sideSessionModel()["overrides"].toMap().contains(
          "effort"));
      QCOMPARE(workspace.sideSessionModel()["model"].toString(), "c");
      QCOMPARE(workspace.modelSettings(), profile);
      QCOMPARE(sends.count(), 0);
      return;
    }
    if (check == WindowCheck::Commands)
      return checkCommandSelection(window, engine, workspace, appearance);
    if (check == WindowCheck::Zoom) {
      auto prefs = appearance.preferences();
      prefs["conversationPx"] = 16;
      prefs["codePx"] = 14;
      QVERIFY(appearance.save(prefs).isEmpty());
      const auto original = appearance.interfaceFont();
      const auto unit =
          72.0 / QGuiApplication::primaryScreen()->logicalDotsPerInchY();
      auto *main = visibleItem(window->contentItem(), "requestComposer");
      auto *side = visibleItem(window->contentItem(), "sideChatComposer");
      QVERIFY(main && side);
      main->forceActiveFocus();
      main->setProperty("text", "Keep my notes");
      const auto zoom = [&](Qt::Key key) {
        QTest::keyClick(window, key, Qt::ControlModifier);
      };
      zoom(Qt::Key_Equal);
      QTRY_COMPARE(appearance.conversationPoints(), 17 * unit);
      QCOMPARE(appearance.codePoints(), 15 * unit);
      for (auto *editor : {main, side})
        QCOMPARE(editor->property("font").value<QFont>().pointSizeF(),
                 17 * unit);
      zoom(Qt::Key_Minus);
      QCOMPARE(appearance.conversationPoints(), 16 * unit);
      side->forceActiveFocus();
      zoom(Qt::Key_Plus);
      QCOMPARE(appearance.conversationPoints(), 17 * unit);
      QCOMPARE(appearance.interfaceFont(), original);
      QCOMPARE(appearance.preferences(), prefs);
      zoom(Qt::Key_0);
      QCOMPARE(appearance.conversationPoints(), 16 * unit);
      QCOMPARE(appearance.codePoints(), 14 * unit);
      QCOMPARE(main->property("text").toString(), "Keep my notes");
      QVERIFY(side->hasActiveFocus());
      return;
    }
    if (check == WindowCheck::Find) {
      auto *toggle = visibleItem(window->contentItem(), "toggleInherited");
      QVERIFY(toggle && QMetaObject::invokeMethod(toggle, "click"));
      const auto findBar = [](QQuickItem *editor) {
        auto *list = editor->property("transcript").value<QQuickItem *>();
        return list ? visibleItem(list->parentItem(), "chatFindBar") : nullptr;
      };
      for (const auto *name : {"requestComposer", "sideChatComposer"}) {
        auto *editor = visibleItem(window->contentItem(), name);
        QVERIFY(editor);
        editor->forceActiveFocus();
        QTRY_VERIFY(editor->hasActiveFocus());
        editor->setProperty("text", "Keep this draft");
        QSignalSpy sends(editor, SIGNAL(submitRequested()));
        QVERIFY(QMetaObject::invokeMethod(editor, "selectAll"));
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        const auto query = [&] {
          return visibleItem(window->contentItem(), "findInChat");
        };
        QTRY_VERIFY(query() && query()->hasActiveFocus());
        auto *bar = findBar(editor);
        QVERIFY(bar);
        QVERIFY(query()->property("text").toString().isEmpty());
        query()->setProperty("text", "Only in main");
        const bool side = editor->objectName() == "sideChatComposer";
        QCOMPARE(bar->property("matchCount").toInt(), side ? 0 : 1);
        query()->setProperty("text", "Before the fork");
        QCOMPARE(bar->property("matchCount").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Return);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(editor->hasActiveFocus());
        QVERIFY(!query());
        // A selected word in this pane, including expanded inherited
        // history, should start a literal search without using the clipboard.
        auto *list = editor->property("transcript").value<QQuickItem *>();
        QVERIFY(list);
        auto *body =
            QQmlExpression(qmlContext(list), list, "itemAtIndex(0).messageBody")
                .evaluate()
                .value<QQuickItem *>();
        QVERIFY(body);
        body->forceActiveFocus();
        QVERIFY(QMetaObject::invokeMethod(body, "select", Q_ARG(int, 7),
                                          Q_ARG(int, 10)));
        QCOMPARE(body->property("selectedText").toString(), "the");
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(query() && query()->hasActiveFocus());
        QCOMPARE(query()->property("text").toString(), "the");
        QCOMPARE(query()->property("selectedText").toString(), "the");
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(editor->hasActiveFocus());
        QCOMPARE(editor->property("text").toString(), "Keep this draft");
        QCOMPARE(sends.count(), 0);
      }
      // Keep both bars open. Only the focused pane owns Next/Previous,
      // even after the reader clicks back into its draft.
      for (const auto *name : {"requestComposer", "sideChatComposer"}) {
        visibleItem(window->contentItem(), name)->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        auto *query = window->activeFocusItem();
        QVERIFY(query && query->objectName() == "findInChat");
        QVERIFY(query->property("text").toString().isEmpty());
        query->setProperty("text", "e");
      }
      auto *sideEditor = visibleItem(window->contentItem(), "sideChatComposer");
      auto *mainEditor = visibleItem(window->contentItem(), "requestComposer");
      auto *sideBar = findBar(sideEditor);
      auto *mainBar = findBar(mainEditor);
      QVERIFY(sideBar && mainBar && mainBar != sideBar);
      mainEditor->forceActiveFocus();
      QTest::keyClick(window, Qt::Key_G, Qt::ControlModifier);
      QCOMPARE(sideBar->property("current").toInt(), 0);
      QCOMPARE(mainBar->property("current").toInt(), 1);
      QVERIFY(mainEditor->hasActiveFocus());
      sideEditor->forceActiveFocus();
      QTest::keyClick(window, Qt::Key_G,
                      Qt::ControlModifier | Qt::ShiftModifier);
      QCOMPARE(sideBar->property("current").toInt(), 2);
      QCOMPARE(mainBar->property("current").toInt(), 1);
      QVERIFY(sideEditor->hasActiveFocus());
      QCOMPARE(sideEditor->property("text").toString(), "Keep this draft");
      return;
    }
    if (check == WindowCheck::AdvisorAndRewind) {
      const auto find = [&](const char *name) {
        return visibleItem(window->contentItem(), name);
      };
      auto *main = find("requestComposer");
      auto *side = find("sideChatComposer");
      QVERIFY(main && side);
      QSignalSpy sends(main, SIGNAL(submitRequested()));
      const auto command = [&](QQuickItem *editor, const QString &text) {
        editor->forceActiveFocus();
        editor->setProperty("text", text);
        QTest::keyClick(window, Qt::Key_Return);
      };
      command(side, "/advisor Review this draft");
      QTRY_VERIFY(find("advisorText"));
      QCOMPARE(find("advisorText")->property("text").toString(),
               "Review this draft");
      QVERIFY(!find("askAdvisor")->isEnabled());
      auto *thread = side->property("transcript").value<QQuickItem *>();
      QVERIFY(thread);
      thread->setProperty("messages",
                          QVariantList{QVariantMap{{"id", "reply"},
                                                   {"role", "assistant"},
                                                   {"status", "succeeded"},
                                                   {"text", "Last reply."}}});
      auto *append = find("advisorReplyAction");
      QVERIFY(append && QMetaObject::invokeMethod(append, "click"));
      QCOMPARE(find("advisorText")->property("text").toString(),
               "Review this draft\n\nLast reply.");
      find("advisorModel")->setProperty("text", "Reviewer");
      QVERIFY(find("askAdvisor")->isEnabled());
      QVERIFY(find("effortAdvisor") && find("effortAdvisor")->isEnabled());
      QVERIFY(QMetaObject::invokeMethod(find("effortAdvisor"), "click"));
      QVERIFY(find("effortAdvisor")->property("checked").toBool());
      find("advisorModel")->setProperty("text", "Other");
      QVERIFY(!find("effortAdvisor")->property("checked").toBool());
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("advisorText"));
      QVERIFY(!workspace.modelSettings()["automaticAdvisor"].toBool());
      QVERIFY(!workspace.modelSettings()["effortAdvisor"].toBool());
      command(main, "/advisor");
      QTRY_VERIFY(find("advisorModel"));
      QVERIFY(!find("askAdvisor")->isEnabled());
      find("advisorModel")->setProperty("text", "Reviewer");
      QVERIFY(QMetaObject::invokeMethod(find("effortAdvisor"), "click"));
      QVERIFY(QMetaObject::invokeMethod(find("saveAdvisor"), "click"));
      QTRY_VERIFY(workspace.modelSettings()["effortAdvisor"].toBool());
      QVERIFY(!workspace.modelSettings()["automaticAdvisor"].toBool());
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("advisorModel"));
      // With a saved advisor the question receives focus directly. Its
      // whole input, not just the caret, must clear the fixed footer.
      const auto normal = appearance.preferences();
      auto large = normal;
      large["interfacePx"] = 22;
      QCOMPARE(appearance.save(large), QString{});
      const auto size = window->size();
      window->resize(820, 670);
      command(main, "/advisor");
      QTRY_VERIFY(find("effortAdvisor"));
      QVERIFY(find("effortAdvisor")->property("checked").toBool());
      auto *bar = find("formScrollBar");
      auto *model = find("advisorModel");
      auto *question = find("advisorText");
      QVERIFY(bar && model && question);
      QTRY_VERIFY(bar->property("size").toReal() < 1);
      const auto inView = [bar](QQuickItem *item) {
        // TextArea's boundingRect can cover just the text. Include
        // the whole editor even when the question is still empty.
        const auto top = item->mapToItem(bar, QPointF{}).y();
        return item->hasActiveFocus() && top >= -1 &&
               top + item->height() <= bar->height() + 1;
      };
      QTRY_VERIFY(inView(question));
      model->forceActiveFocus(Qt::BacktabFocusReason);
      QTRY_VERIFY(inView(model));
      const auto scroll = bar->property("position").toReal();
      question->forceActiveFocus(Qt::MouseFocusReason);
      QCOMPARE(bar->property("position").toReal(), scroll);
      model->forceActiveFocus(Qt::MouseFocusReason);
      question->forceActiveFocus(Qt::TabFocusReason);
      QTRY_VERIFY(inView(question));
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("advisorModel"));
      window->resize(size);
      QCOMPARE(appearance.save(normal), QString{});
      main->forceActiveFocus();
      QTest::keyClick(window, Qt::Key_Escape);
      QVERIFY(!find("promptQuery"));
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(find("promptQuery"));
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(find("confirmBranch"));
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("confirmBranch"));
      QCOMPARE(workspace.messages().size(), 2);
      const auto project = workspace.activeId();
      const auto oldId = workspace.activeProject()["sessionId"].toString();
      command(main, "/rewind only");
      QTRY_VERIFY(find("promptQuery"));
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(find("confirmBranch"));
      QVERIFY(QMetaObject::invokeMethod(find("confirmBranch"), "click"));
      QTRY_VERIFY(workspace.activeProject()["sessionId"].toString() != oldId);
      QTRY_COMPARE(main->property("text").toString(), "Only in main");
      QCOMPARE(workspace.messages().size(), 1);
      QCOMPARE(sends.count(), 0);
      QVERIFY(workspace.selectSession(project, oldId));
      QTRY_COMPARE(workspace.messages().size(), 2);
      return;
    }
    if (check == WindowCheck::Names) {
      const auto find = [&](const char *name) {
        return visibleItem(window->contentItem(), name);
      };
      auto *main = find("requestComposer");
      auto *side = find("sideChatComposer");
      QVERIFY(main && side);
      QSignalSpy mainSends(main, SIGNAL(submitRequested()));
      QSignalSpy sideSends(side, SIGNAL(submitRequested()));
      const auto command = [&](QQuickItem *editor, const QString &text) {
        editor->forceActiveFocus();
        editor->setProperty("text", text);
        QTest::keyClick(window, Qt::Key_Return);
      };
      command(main, "/rename Reading @");
      QTRY_VERIFY(find("chatNameField"));
      auto *name = find("chatNameField");
      QTRY_VERIFY(name->hasActiveFocus());
      QCOMPARE(name->property("text").toString(), "Reading @");
      name->setProperty("text", "   ");
      QVERIFY(!find("saveChatName")->isEnabled());
      QTest::keyClick(window, Qt::Key_Escape);
      QCOMPARE(workspace.activeProject()["sessionTitle"].toString(),
               "Before the fork");
      QTRY_VERIFY(main->hasActiveFocus());
      command(main, "/rename");
      QTRY_VERIFY(name->hasActiveFocus());
      QCOMPARE(name->property("selectedText").toString(), "Before the fork");
      name->setProperty("text", "Reading <notes>");
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_COMPARE(workspace.activeProject()["sessionTitle"].toString(),
                   "Reading <notes>");
      main->setProperty("text", "Keep this draft");
      command(side, "/rename Glossary");
      QTRY_VERIFY(name->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_COMPARE(workspace.sideChat()->title(), "Glossary");
      QTRY_VERIFY(side->hasActiveFocus());
      QCOMPARE(workspace.draft(), "Keep this draft");
      QVERIFY(workspace.createProject("Journal", directory.filePath("book")));
      const auto journal = workspace.activeId();
      QTRY_COMPARE(window->property("lastProject").toString(), journal);
      command(main, "/resume reaD Notes");
      QTRY_VERIFY(find("chatSwitchQuery"));
      auto *filter = find("chatSwitchQuery");
      auto *rows = find("chatSwitchRows");
      QVERIFY(rows && filter->hasActiveFocus());
      QCOMPARE(filter->property("text").toString(), "reaD Notes");
      QCOMPARE(rows->property("count").toInt(), 1);
      QTRY_VERIFY(rows->property("currentItem").value<QQuickItem *>());
      auto *row = rows->property("currentItem").value<QQuickItem *>();
      QTRY_VERIFY(row->property("implicitContentHeight").toReal() > 0);
      QVERIFY(row->property("availableHeight").toReal() >=
              row->property("implicitContentHeight").toReal());
      QTest::keyClick(window, Qt::Key_F2);
      QTRY_VERIFY(name->hasActiveFocus());
      QCOMPARE(name->property("selectedText").toString(), "Reading <notes>");
      name->setProperty("text", "Reading list");
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(!name->isVisible());
      QCOMPARE(workspace.activeId(), journal);
      command(main, "/resume LIST notes");
      QTRY_VERIFY(filter->hasActiveFocus());
      QCOMPARE(rows->property("count").toInt(), 1);
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_COMPARE(workspace.activeProject()["sessionTitle"].toString(),
                   "Reading list");
      QTRY_COMPARE(main->property("text").toString(), "Keep this draft");
      QCOMPARE(mainSends.count(), 0);
      QCOMPARE(sideSends.count(), 0);
      return;
    }
    if (check == WindowCheck::Coordination) {
      // Capturing each theme can outlast the independent memory idle timer.
      QVERIFY(workspace.updateMemorySettings(true, false));
      test::ModelServer model;
      QVERIFY(model.Tcp.listen(QHostAddress::LocalHost));
      auto config = workspace.modelSettings();
      config["model"] = "local";
      config["protocol"] = "responses";
      config["url"] =
          QString("http://127.0.0.1:%1/responses").arg(model.Tcp.serverPort());
      QVERIFY(workspace.updateModelSettings(config, {}, false, {}));
      const auto project = workspace.activeId();
      const auto find = [&](const QString &name) {
        return visibleItem(window->contentItem(), name);
      };
      const auto work = [&] {
        return workspace.activeProject()["coordination"].toMap();
      };
      const auto press = [&](const QString &name) {
        QTRY_VERIFY2(find(name), qPrintable(name));
        QVERIFY(waitForFrame(*window));
        auto *item = find(name);
        QVERIFY(item && item->isEnabled());
        item->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(item->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Space);
      };
      const auto join = [&](int mode) {
        press("coordinationButton");
        QTRY_VERIFY(find("coordinationMode"));
        QCOMPARE(find("coordinationMode")->property("currentIndex").toInt(), 0);
        QVERIFY(find("coordinationMode")->setProperty("currentIndex", mode));
        QTRY_VERIFY(find("coordinationTopic"));
        find("coordinationTopic")->setProperty("text", "CSV check");
        press("saveCoordination");
        QTRY_VERIFY(!find("coordinationMode"));
      };
      QVERIFY(!workspace.activeProject().contains("collaboration"));
      press("coordinationButton");
      press("openCollaboration");
      QTRY_VERIFY(find("collabServer"));
      QCOMPARE(find("collabChannel")->property("text").toString(), "general");
      QVERIFY(!find("collabConnect")->isEnabled());
      captureSheet(*window, engine, appearance, "collaboration");
      find("collabToken")->setProperty("text", "not-a-real-token");
      press("collabClose");
      QTRY_VERIFY(!find("collabServer"));
      press("coordinationButton");
      press("openCollaboration");
      QTRY_VERIFY(find("collabToken"));
      QVERIFY(find("collabToken")->property("text").toString().isEmpty());
      test::ModelServer channel;
      QVERIFY(channel.Tcp.listen(QHostAddress::LocalHost));
      find("collabServer")
          ->setProperty(
              "text",
              QString("http://127.0.0.1:%1").arg(channel.Tcp.serverPort()));
      find("collabToken")->setProperty("text", QString(64, 'a'));
      QVERIFY(channel.Requests.isEmpty());
      press("collabConnect");
      QTRY_COMPARE(channel.Requests.size(), 1);
      const QJsonObject incoming{
          {"id", 1},           {"seq", 1},
          {"sender", "ci"},    {"body", "Build 42: <b>ready</b>"},
          {"kind", "message"}, {"reply_to", 0},
          {"answered", false}};
      channel.sendJson(channel.Sockets.first(),
                       {{"actor", "alice"},
                        {"owner", ""},
                        {"channel", "general"},
                        {"board", QString(32, 'b')},
                        {"has_more", false},
                        {"next_cursor", 1},
                        {"messages", QJsonArray{incoming}}});
      QTRY_COMPARE(channel.Requests.size(), 2); // live poll
      QTRY_VERIFY(find("collabDraft"));
      QVERIFY(find("collabDraft")->property("text").toString().isEmpty());
      QVERIFY(workspace.draft().isEmpty());
      QVERIFY(!find("collabAgentOptions")); // A human token is inbox-only.
      find("collabDraft")->setProperty("text", "Reviewed");
      captureSheet(*window, engine, appearance, "collaboration-channel");
      press("collabSend");
      QTRY_COMPARE(channel.Requests.size(), 3);
      QCOMPARE(channel.Requests.last()["body"].toString(), "Reviewed");
      channel.sendJson(channel.Sockets.last(),
                       {{"id", 2}, {"sender", "alice"}});
      QTRY_COMPARE(
          workspace.activeProject()["collaboration"].toMap()["sent"].toInt(),
          1);
      press("collabDisconnect");
      QTRY_VERIFY(find("collabServer"));
      test::ModelServer agents;
      QVERIFY(agents.Tcp.listen(QHostAddress::LocalHost));
      find("collabServer")
          ->setProperty(
              "text",
              QString("http://127.0.0.1:%1").arg(agents.Tcp.serverPort()));
      find("collabToken")->setProperty("text", QString(64, 'c'));
      press("collabConnect");
      QTRY_COMPARE(agents.Requests.size(), 1);
      QJsonObject page{{"actor", "ci"},           {"owner", "alice"},
                       {"channel", "general"},    {"board", QString(32, 'b')},
                       {"has_more", false},       {"next_cursor", 0},
                       {"messages", QJsonArray{}}};
      agents.sendJson(agents.Sockets.last(), page);
      QTRY_COMPARE(agents.Requests.size(), 2);
      QVERIFY(!find("collabAgentPeer"));
      press("collabAgentOptions");
      QTRY_VERIFY(find("collabAgentPeer"));
      QTRY_VERIFY(find("collabAgentWait"));
      QVERIFY(find("collabAgentWait")->property("checked").toBool());
      QVERIFY(!find("collabAgentEnable")->isEnabled());
      find("collabAgentPeer")->setProperty("text", "docs");
      QTRY_VERIFY(find("collabAgentEnable")->isEnabled());
      QVERIFY(!find("collabAgentBudget"));
      QVERIFY(!find("collabAgentRate"));
      captureSheet(*window, engine, appearance, "collaboration-unlimited");
      press("collabAgentLimited");
      QTRY_VERIFY(find("collabAgentRate"));
      QVERIFY(!find("collabAgentEnable")->isEnabled());
      find("collabAgentRate")->setProperty("text", "1");
      // Type real edits. A new inbox item updates the room object but
      // must not rebind either local limit to its default.
      for (const auto *name : {"collabAgentRounds", "collabAgentBudget"}) {
        auto *field = find(name);
        QVERIFY(field);
        field->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(QMetaObject::invokeMethod(field, "selectAll"));
        QTest::keyClick(window, Qt::Key_2);
        QCOMPARE(field->property("text").toString(), "2");
      }
      page["next_cursor"] = 1;
      page["messages"] = QJsonArray{incoming};
      agents.sendJson(agents.Sockets.last(), page);
      QTRY_COMPARE(agents.Requests.size(), 3);
      QCOMPARE(find("collabAgentRounds")->property("text").toString(), "2");
      QCOMPARE(find("collabAgentBudget")->property("text").toString(), "2");
      // The peer must work even when the manual inbox is not polling.
      // Do not hold a mock inbox request across multiple theme captures.
      press("collabAgentOptions");
      press("collabQuestions");
      QTRY_COMPARE(agents.Requests.size(), 4);
      auto questions = page;
      questions["messages"] = QJsonArray{};
      questions["next_cursor"] = 0;
      agents.sendJson(agents.Sockets.last(), questions);
      QTRY_COMPARE(
          workspace.activeProject()["collaboration"].toMap()["mode"].toString(),
          "questions");
      press("collabAgentOptions");
      QTRY_VERIFY(find("collabAgentBudget"));
      captureSheet(*window, engine, appearance, "collaboration-agents");
      press("collabAgentEnable");
      QTRY_COMPARE(agents.Requests.size(), 5);
      page["peer"] = "docs";
      page["peer_listening"] = false;
      page["messages"] = QJsonArray{};
      agents.sendJson(agents.Sockets.last(), page);
      QTRY_COMPARE(agents.Requests.size(), 6);
      const auto lane = [&] {
        return workspace.activeProject()["collaboration"]
            .toMap()["agent"]
            .toMap();
      };
      QCOMPARE(lane()["maxRounds"].toInt(), 2);
      QVERIFY(lane()["limited"].toBool());
      QCOMPARE(lane()["budgetMicros"].toLongLong(), 2'000'000);
      QTRY_VERIFY(find("collabAgentStart"));
      QVERIFY(!find("collabAgentStart")->isEnabled());
      QVERIFY(model.Requests.isEmpty());
      QTRY_VERIFY(find("collabAgentGoal"));
      find("collabAgentGoal")->setProperty("text", "Review a title");
      captureSheet(*window, engine, appearance, "collaboration-listening");
      press("collabAgentStart");
      QTRY_COMPARE(agents.Requests.size(), 7);
      QTRY_VERIFY(lane()["waitingForPeer"].toBool());
      QVERIFY(!find("collabAgentStart")->isEnabled());
      QVERIFY(model.Requests.isEmpty());
      page["peer_listening"] = true;
      agents.sendJson(agents.Sockets.last(), page);
      QTRY_COMPARE(model.Requests.size(), 1);
      QVERIFY(!model.Requests.first().contains("tools"));
      model.respond(
          0, test::answer(R"({"action":"handoff","body":"Short title?"})"));
      QTRY_COMPARE(agents.Requests.size(), 8);
      auto task = agents.Requests.last();
      QCOMPARE(task["dispatch"].toString(), "task");
      QCOMPARE(task["recipient"].toString(), "docs");
      task["sender"] = "ci";
      task["id"] = 2;
      task["thread_id"] = 0;
      agents.sendJson(agents.Sockets.last(), task);
      QTRY_COMPARE(agents.Requests.size(), 9);
      page["claimed"] = QJsonArray{2};
      agents.sendJson(agents.Sockets.last(), page);
      QTRY_COMPARE(agents.Requests.size(), 10);
      QTRY_VERIFY(find("collabTaskStatus"));
      const auto accepted = find("collabTaskStatus")->property("text");
      QVERIFY(!accepted.toString().isEmpty());
      QCOMPARE(find("collabTaskBrief")->property("text").toString(),
               "Short title?");
      page.remove("claimed");
      page["next_cursor"] = 3;
      page["messages"] = QJsonArray{QJsonObject{{"id", 3},
                                                {"seq", 3},
                                                {"sender", "docs"},
                                                {"recipient", "ci"},
                                                {"dispatch", "result"},
                                                {"kind", "message"},
                                                {"reply_to", 2},
                                                {"thread_id", 2},
                                                {"body", "Local Guide"}}};
      agents.sendJson(agents.Sockets.last(), page);
      QTRY_COMPARE(lane()["completed"].toInt(), 1);
      QCOMPARE(lane()["usedMicros"].toLongLong(), 19);
      QCOMPARE(lane()["rounds"].toInt(), 1);
      QTRY_VERIFY(find("collabTaskResult"));
      QCOMPARE(find("collabTaskResult")->property("text").toString(),
               "Local Guide");
      QVERIFY(find("collabTaskResult")->property("readOnly").toBool());
      QVERIFY(find("collabTaskStatus")->property("text") != accepted);
      captureSheet(*window, engine, appearance, "collaboration-result");
      QTRY_COMPARE(agents.Requests.size(), 11);
      press("collabAgentStop");
      QTRY_VERIFY(find("collabAgentEnable"));
      QVERIFY(find("collabTaskResult"));
      // The form still has a previous price. Disabling the limit must
      // remove both values from the next grant, not submit a zero price.
      press("collabAgentLimited");
      QVERIFY(!find("collabAgentRate"));
      press("collabAgentEnable");
      QTRY_COMPARE(agents.Requests.size(), 12);
      page["messages"] = QJsonArray{};
      page["peer_listening"] = false;
      agents.sendJson(agents.Sockets.last(), page);
      QTRY_COMPARE(agents.Requests.size(), 13);
      QVERIFY(!lane()["limited"].toBool());
      QCOMPARE(lane()["reserveMicros"].toLongLong(), 0);
      QVERIFY(!find("collabTaskResult"));
      QTRY_VERIFY(find("collabAgentGoal"));
      find("collabAgentGoal")->setProperty("text", "Check these words");
      press("collabAgentAssign");
      QTRY_COMPARE(agents.Requests.size(), 14);
      QVERIFY(lane()["waitingForPeer"].toBool());
      page["peer_listening"] = true;
      agents.sendJson(agents.Sockets.last(), page);
      QTRY_COMPARE(agents.Requests.size(), 15);
      task = agents.Requests.last();
      QCOMPARE(task["body"].toString(), "Check these words");
      QCOMPARE(task["dispatch"].toString(), "task");
      task["id"] = 4;
      task["sender"] = "ci";
      task["thread_id"] = 0;
      agents.sendJson(agents.Sockets.last(), task);
      QTRY_COMPARE(lane()["sent"].toInt(), 1);
      QCOMPARE(lane()["rounds"].toInt(), 1);
      QCOMPARE(model.Requests.size(), 1);
      press("collabDisconnect");
      QTRY_VERIFY(find("collabServer"));
      press("collabClose");
      QTRY_VERIFY(!find("collabServer"));
      QVERIFY(!workspace.activeProject().contains("collaboration"));
      join(1);
      QTRY_COMPARE(work()["mode"].toString(), "collaborate");
      const auto peer = work()["peer"].toString();
      workspace.setDraft("Do not share this question");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(model.Requests.size(), 2);
      QVERIFY(workspace.createSession(project));
      QCOMPARE(work()["mode"].toString(), "off");
      QVERIFY(work()["peers"].toList().isEmpty());
      // Wait for the new chat to take focus before sending the next key.
      QTRY_VERIFY(find("coordinationButton") &&
                  !find("coordinationButton")->property("checked").toBool());
      join(2);
      QTRY_COMPARE(work()["mode"].toString(), "verify");
      QTRY_VERIFY(find("coordinationButton") &&
                  find("coordinationButton")->property("hasUpdate").toBool());
      press("coordinationButton");
      const auto row = "workCard:" + peer;
      QTRY_VERIFY(find(row));
      QVERIFY(find(row)->property("text").toString().contains("CSV check"));
      QVERIFY(!find(row)->property("text").toString().contains("question"));
      model.respond(1, test::answer("Done"));
      QTRY_VERIFY(find(row) &&
                  find(row)->property("text").toString().contains("Completed"));
      auto preferences = appearance.preferences();
      preferences["language"] = "zh-CN";
      QCOMPARE(appearance.save(preferences), QString{});
      engine.retranslate();
      QTRY_VERIFY(find("coordinationMode"));
      QCOMPARE(find("coordinationMode")->property("currentIndex").toInt(), 2);
      QCOMPARE(find("coordinationTopic")->property("text").toString(),
               "CSV check");
      captureSheet(*window, engine, appearance, "coordination");
      press("openPeer:" + peer);
      QTRY_COMPARE(work()["peer"].toString(), peer);
      QTRY_VERIFY(!find("coordinationMode"));
      QVERIFY(workspace.activeProject()["sessionId"].toString().isEmpty());
      QCOMPARE(model.Requests.size(), 2);
      return;
    }
    if (check == WindowCheck::PromptTargets) {
      const auto find = [&](const char *name) {
        return visibleItem(window->contentItem(), name);
      };
      const auto click = [&](const char *name) {
        QTRY_VERIFY2(find(name), name);
        QVERIFY(waitForFrame(*window));
        auto *item = find(name);
        QVERIFY(item && item->isEnabled());
        const auto point = item->mapToScene(item->boundingRect().center());
        QTest::mouseClick(window, Qt::LeftButton, {}, point.toPoint());
      };
      const auto open = [&] {
        QVERIFY(QMetaObject::invokeMethod(window, "showSettings"));
        click("settingsPrompt");
        click("promptScopeSession");
      };
      const auto notes = workspace.activeId();
      open();
      QVERIFY(!find("promptProjectPicker"));
      QVERIFY(!find("promptSessionPicker"));
      click("cancelWorkspaceSettings");
      QVERIFY(workspace.renameSession(notes, "", "", "Review"));
      QVERIFY(workspace.createSession(notes));
      const auto hidden = workspace.activeProject()["sessionId"].toString();
      QVERIFY(workspace.archiveSession(notes, hidden));
      QVERIFY(workspace.createSession(notes));
      const auto second = workspace.activeProject()["sessionId"].toString();
      QVERIFY(workspace.renameSession(notes, second, "", "Review"));
      QVERIFY(workspace.createProject("Journal", directory.filePath("book")));
      const auto journal = workspace.activeId();
      QVERIFY(workspace.renameSession(journal, "", "", "Planning"));
      auto *composer = find("requestComposer");
      QVERIFY(composer);
      composer->setProperty("text", "Keep this draft");
      const auto active = workspace.promptSettings();
      open();
      const auto choose = [&](const char *button, const char *query) {
        click(button);
        QTRY_VERIFY(find("promptTargetQuery"));
        auto *filter = find("promptTargetQuery");
        QTRY_VERIFY(filter->hasActiveFocus());
        filter->setProperty("text", query);
        QTRY_VERIFY(find("promptTargetRows"));
        QTRY_COMPARE(find("promptTargetRows")->property("count").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!find("promptTargetQuery"));
      };
      const auto edit = [&](const QString &text) {
        auto *editor = find("additionalInstructions");
        QVERIFY(editor);
        editor->setProperty("text", text);
      };
      const auto text = [&] {
        auto *editor = find("additionalInstructions");
        return editor ? editor->property("text").toString() : QString{};
      };
      const auto selected = [&](const char *name) {
        const auto *item = find(name);
        return item ? item->property("text").toString() : QString{};
      };
      QCOMPARE(selected("promptProjectPicker"), "Journal");
      click("promptProjectPicker");
      QTRY_VERIFY(find("promptTargetQuery"));
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("promptTargetQuery"));
      QCOMPARE(selected("promptProjectPicker"), "Journal");
      choose("promptProjectPicker", "notes");
      QTRY_VERIFY(selected("promptSessionPicker").endsWith("#2"));
      click("promptScopeProject");
      edit("Use the glossary.");
      click("promptScopeSession");
      edit("Check the links.  ");
      click("promptSessionPicker");
      QTRY_VERIFY(find("promptTargetRows"));
      QCOMPARE(find("promptTargetRows")->property("count").toInt(), 2);
      QTest::keyClick(window, Qt::Key_Down);
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(selected("promptSessionPicker").endsWith("#1"));
      QVERIFY(text().isEmpty());
      auto *empty = find("additionalInstructions");
      QVERIFY(empty && !empty->property("canUndo").toBool());
      edit("Write for beginners.");
      click("previewPrompt");
      QTRY_VERIFY(find("promptPreview"));
      QCOMPARE(find("promptPreview")->property("text").toString(),
               "Use the glossary.\n\nWrite for beginners.");
      click("previewPrompt");
      choose("promptProjectPicker", "journal");
      QVERIFY(text().isEmpty());
      choose("promptProjectPicker", "notes");
      QVERIFY(selected("promptSessionPicker").endsWith("#1"));
      QCOMPARE(text(), "Write for beginners.");
      choose("promptSessionPicker", "#2");
      QCOMPARE(text(), "Check the links.  ");
      const auto saved = [&](const QString &id) {
        return workspace.promptSettingsFor(
            {{"projectId", notes}, {"sessionId", id}});
      };
      const auto instruction = [&](const QString &id) {
        return saved(id)["session"].toMap()["text"].toString();
      };
      QVERIFY(instruction("").isEmpty());
      QVERIFY(instruction(second).isEmpty());
      click("saveWorkspaceSettings");
      QTRY_VERIFY(!find("settingsSearch"));
      QCOMPARE(workspace.promptSettings(), active);
      QCOMPARE(workspace.activeId(), journal);
      QCOMPARE(composer->property("text").toString(), "Keep this draft");
      QCOMPARE(instruction(""), "Write for beginners.");
      QCOMPARE(instruction(second), "Check the links.");
      QCOMPARE(saved("")["project"].toMap()["text"].toString(),
               "Use the glossary.");

      open();
      QCOMPARE(selected("promptProjectPicker"), "Journal");
      choose("promptProjectPicker", "notes");
      QVERIFY(selected("promptSessionPicker").endsWith("#2"));
      click("restorePromptInstructions");
      // Both documents are now empty. Even when Qt can reuse the text,
      // Undo in Journal must never recover the prompt from Notes.
      QTRY_VERIFY(find("additionalInstructions")->property("canUndo").toBool());
      choose("promptProjectPicker", "journal");
      QVERIFY(text().isEmpty());
      QVERIFY(!find("additionalInstructions")->property("canUndo").toBool());
      click("cancelWorkspaceSettings");
      QTRY_VERIFY(!find("settingsSearch"));
      QCOMPARE(instruction(second), "Check the links.");
      QCOMPARE(workspace.promptSettings(), active);

      // Neither opening a background project's menu nor taking its prompt
      // shortcut should activate it. Both projects have a session named "".
      const auto context = [&](bool project) {
        QVERIFY(waitForFrame(*window));
        auto *row = visibleItem(window->contentItem(), "project:" + notes);
        QVERIFY(row);
        if (!project)
          row = visibleItem(row->parentItem(), "session:");
        QVERIFY(row);
        QTest::mouseClick(
            window, Qt::RightButton, {},
            row->mapToScene(row->boundingRect().center()).toPoint());
        QTRY_VERIFY(find(project ? "editProjectPrompt" : "editSessionPrompt"));
        QCOMPARE(workspace.activeId(), journal);
      };
      context(true);
      click("editProjectPrompt");
      QTRY_VERIFY(find("promptScopeProject"));
      QVERIFY(find("promptScopeProject")->property("checked").toBool());
      QCOMPARE(selected("promptProjectPicker"), "Notes");
      QCOMPARE(text(), "Use the glossary.");
      QTRY_VERIFY(find("additionalInstructions")->hasActiveFocus());
      click("cancelWorkspaceSettings");
      QTRY_VERIFY(!find("settingsSearch"));
      context(false);
      click("editSessionPrompt");
      QTRY_VERIFY(find("promptScopeSession"));
      QVERIFY(find("promptScopeSession")->property("checked").toBool());
      QCOMPARE(selected("promptProjectPicker"), "Notes");
      QVERIFY(selected("promptSessionPicker").endsWith("#1"));
      QCOMPARE(text(), "Write for beginners.");
      click("restorePromptInstructions");
      click("replacePrompt");
      choose("promptProjectPicker", "journal");
      click("saveWorkspaceSettings");
      QTRY_VERIFY(selected("promptSessionPicker").endsWith("#1"));
      QVERIFY(find("additionalInstructions")->hasActiveFocus());
      edit("Give one example.");
      click("saveWorkspaceSettings");
      QTRY_VERIFY(!find("settingsSearch"));
      QCOMPARE(instruction(""), "Give one example.");
      QCOMPARE(instruction(second), "Check the links.");
      QCOMPARE(workspace.promptSettings(), active);
      QCOMPARE(composer->property("text").toString(), "Keep this draft");

      // Navigation commands in that same menu still visit the target.
      context(true);
      click("projectAction-folder");
      QTRY_COMPARE(workspace.activeId(), notes);
      QCOMPARE(workspace.activeProject()["sessionId"].toString(), second);
      QTRY_VERIFY(find("projectFileTree"));
      QVERIFY(workspace.selectProject(journal));
      context(true);
      click("projectAction-comment");
      QTRY_COMPARE(workspace.activeId(), notes);
      QTRY_VERIFY(find("sideChatComposer"));
      return;
    }
    if (check == WindowCheck::SwitchChats) {
      const auto find = [&](const char *name) {
        return visibleItem(window->contentItem(), name);
      };
      const auto notes = workspace.activeId();
      const auto original = workspace.activeProject()["sessionId"].toString();
      workspace.setDraft("Notes draft@");
      QVERIFY(workspace.createSession(notes));
      const auto hidden = workspace.activeProject()["sessionId"].toString();
      QVERIFY(workspace.archiveSession(notes, hidden));
      QVERIFY(workspace.createProject("Journal", directory.filePath("book")));
      const auto journal = workspace.activeId();
      workspace.setDraft("Before the fork");
      QVERIFY(workspace.saveRequest(""));
      auto *editor = find("requestComposer");
      QVERIFY(editor);
      editor->forceActiveFocus();
      editor->setProperty("text", "Journal draft");
      QSignalSpy sends(editor, SIGNAL(submitRequested()));
      editor->setProperty("cursorPosition", 5);
      QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
      QTRY_VERIFY(find("restoreDraft"));
      // A parked draft belongs to the input footer, not the transcript.
      const auto *actions = find("requestActions");
      QVERIFY(actions);
      QTRY_VERIFY(find("restoreDraft")->mapToItem(actions, QPointF{}).y() >=
                  actions->height());
      QCOMPARE(workspace.stashedCursor(), 5);
      QVERIFY(editor->property("text").toString().isEmpty());
      editor->setProperty("text", "Interrupt");
      QTRY_COMPARE(find("restoreDraft")->property("text").toString(),
                   "Swap drafts");
      QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
      QTRY_COMPARE(editor->property("text").toString(), "Journal draft");
      QCOMPARE(editor->property("cursorPosition").toInt(), 5);
      auto *title = find("conversationTitle");
      QVERIFY(title);
      const auto titleMark = [title]() {
        for (auto *part : title->parentItem()->childItems()) {
          const auto name = part->property("name").toString();
          if (part->isVisible() && !name.isEmpty())
            return name;
        }
        return QString{};
      };
      // The tree already identifies the project. Only a pinned chat
      // needs a mark of its own next to the title.
      QVERIFY(window->property("projectsVisible").toBool());
      QCOMPARE(titleMark(), QString{});
      QTest::keyClick(window, Qt::Key_B,
                      Qt::ControlModifier | Qt::ShiftModifier);
      QTRY_VERIFY(!window->property("projectsVisible").toBool());
      // No requests: don't open a plain switcher where Return might
      // select an unrelated conversation, even with the rail collapsed.
      QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier | Qt::AltModifier);
      QTRY_COMPARE(window->property("noticeText").toString(),
                   "No conversations need approval.");
      QVERIFY(!find("chatSwitchQuery"));
      QVERIFY(editor->hasActiveFocus());
      QCOMPARE(editor->property("text").toString(), "Journal draft");
      QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);
      QTRY_VERIFY(find("chatSwitchQuery"));
      auto *query = find("chatSwitchQuery");
      auto *rows = find("chatSwitchRows");
      QVERIFY(rows && query->hasActiveFocus());
      QCOMPARE(rows->property("count").toInt(), 2);
      QTRY_VERIFY(find("chatFilter:drafts") &&
                  find("chatFilter:drafts")->property("count").toInt() == 2);
      const int active = rows->property("currentIndex").toInt();
      QTest::keyClick(window, Qt::Key_Up);
      workspace.workspaceChanged();
      QCOMPARE(rows->property("currentIndex").toInt(), 1 - active);
      // Both projects have the original empty ID and the same title. Pin
      // the highlighted background result, not the active conversation.
      const auto pin = [&] {
        QTest::keyClick(window, Qt::Key_P,
                        Qt::ControlModifier | Qt::AltModifier);
      };
      pin();
      QTRY_VERIFY(find("chatFilter:pinned") &&
                  find("chatFilter:pinned")->property("count").toInt() == 1);
      QVERIFY(!workspace.activeProject()["sessionPinned"].toBool());
      QCOMPARE(rows->property("currentIndex").toInt(), 1 - active);
      QTest::keyClick(window, Qt::Key_Tab);
      QTRY_COMPARE(rows->property("count").toInt(), 1);
      QTRY_VERIFY(query->hasActiveFocus());
      pin();
      QTRY_COMPARE(rows->property("count").toInt(), 0);
      QTest::keyClick(window, Qt::Key_Return);
      QVERIFY(query->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(editor->hasActiveFocus());
      QCOMPARE(workspace.activeId(), journal);
      QCOMPARE(workspace.draft(), "Journal draft");
      auto *button = find("switchConversation");
      QCOMPARE(titleMark(), QString{});
      pin();
      QTRY_VERIFY(workspace.activeProject()["sessionPinned"].toBool());
      QTRY_COMPARE(titleMark(), QStringLiteral("pin"));
      QVERIFY(editor->hasActiveFocus());
      QCOMPARE(workspace.draft(), "Journal draft");
      QVERIFY(button);
      QTest::mouseClick(
          window, Qt::LeftButton, {},
          button->mapToScene(button->boundingRect().center()).toPoint());
      QTRY_VERIFY(query->hasActiveFocus());
      query->setProperty("text", "no such title");
      QTRY_COMPARE(rows->property("count").toInt(), 0);
      QTest::keyClick(window, Qt::Key_Return);
      QCOMPARE(workspace.activeId(), journal);
      QVERIFY(query->hasActiveFocus());
      // Identical names and original session ids in two projects. The
      // search combines title and project terms without opening a sidebar.
      query->setProperty("text", "FoRk");
      QTRY_COMPARE(rows->property("count").toInt(), 2);
      query->setProperty("text", "FoRk notES");
      QTRY_COMPARE(rows->property("count").toInt(), 1);
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_COMPARE(workspace.activeId(), notes);
      QCOMPARE(workspace.activeProject()["sessionId"].toString(), original);
      QTRY_VERIFY(editor->hasActiveFocus());
      QCOMPARE(editor->property("text").toString(), "Notes draft@");
      QVERIFY(!window->property("projectsVisible").toBool());
      QCOMPARE(sends.count(), 0);
      QVERIFY(workspace.selectProject(journal));
      QCOMPARE(workspace.draft(), "Journal draft");
      return;
    }
    if (check == WindowCheck::CycleChats) {
      const auto session = [&] {
        return workspace.activeProject()["sessionId"].toString();
      };
      auto *editor = visibleItem(window->contentItem(), "requestComposer");
      QVERIFY(editor);
      QSignalSpy sends(editor, SIGNAL(submitRequested()));
      const auto project = workspace.activeId();
      const auto first = session();
      // A recalled question ending in @ is text, not a new attachment.
      QQmlExpression(qmlContext(editor), editor, "insertPrompt('Old draft@')")
          .evaluate();
      QCOMPARE(workspace.draft(), "Old draft@");
      QVERIFY(workspace.createSession(project));
      const auto archived = session();
      QVERIFY(workspace.createSession(project));
      const auto middle = session();
      QVERIFY(workspace.createSession(project));
      const auto newest = session();
      QVERIFY(workspace.archiveSession(project, archived));
      editor->setProperty("text", "New draft");
      editor->forceActiveFocus();
      QTest::keyClick(window, Qt::Key_B,
                      Qt::ControlModifier | Qt::ShiftModifier);
      QTRY_VERIFY(!window->property("projectsVisible").toBool());
      // Use physical Control even on macOS, where Command+Tab switches apps.
#ifdef Q_OS_MACOS
      constexpr auto control = Qt::MetaModifier;
#else
      constexpr auto control = Qt::ControlModifier;
#endif
      QTest::keyClick(window, Qt::Key_Tab, control);
      QTRY_COMPARE(session(), middle);
      QVERIFY(editor->hasActiveFocus());
      QVERIFY(editor->property("text").toString().isEmpty());
      QTest::keyClick(window, Qt::Key_Tab, control);
      QTRY_COMPARE(session(), first);
      QCOMPARE(editor->property("text").toString(), "Old draft@");
      QCOMPARE(editor->property("cursorPosition"), editor->property("length"));
      QTest::keyClick(window, Qt::Key_Tab, control);
      QTRY_COMPARE(session(), newest);
      QCOMPARE(editor->property("text").toString(), "New draft");
      QTest::keyClick(window, Qt::Key_Tab, control | Qt::ShiftModifier);
      QTRY_COMPARE(session(), first);
      QVERIFY(editor->hasActiveFocus());
      QCOMPARE(editor->property("text").toString(), "Old draft@");
      QCOMPARE(workspace.draft(), "Old draft@");
      QCOMPARE(sends.count(), 0);
      // A new @ entered by the user still requests context.
      editor->setProperty("text", "New @");
      QTRY_COMPARE(editor->property("text").toString(), "New ");
      return;
    }
    if (check == WindowCheck::Caption) {
      const auto find = [window](const char *name) {
        return visibleItem(window->contentItem(), name);
      };
      const auto center = [](QQuickItem *item) {
        return item->mapToScene(item->boundingRect().center()).toPoint();
      };
      auto *toggle = find("projectSidebarToggle");
      auto *close = find("windowControl-close");
      auto *title = find("conversationTitle");
      auto *editor = find("requestComposer");
      QVERIFY(toggle && close && title && editor);
      const QPoint corner(window->width() - 18, 18);
      QTRY_COMPARE(center(close), corner);
      const auto checkCaption = [&](const QString &page) {
        const auto captures =
            qEnvironmentVariable("NEVERD_HARNESS_UI_CAPTURES");
        for (const auto *id :
             {"windowControl-minimize", "windowControl-maximize",
              "windowControl-close"}) {
          auto *button = find(id);
          QVERIFY(button);
          auto *face = button->property("background").value<QQuickItem *>();
          QVERIFY(face);
          QCOMPARE(face->size(), QSizeF(24, 24));
          QCOMPARE(center(button), center(face));
          if (captures.isEmpty())
            continue;
          button->setProperty("hoverEnabled", true);
          QTest::mouseMove(window, center(button));
          QTRY_VERIFY(button->property("hovered").toBool());
          QVERIFY(waitForFrame(*window));
          QVERIFY(window->grabWindow().save(captures + "/" + page + "-" + id +
                                            ".png"));
        }
        if (!captures.isEmpty())
          QTest::mouseMove(window, {window->width() / 2, window->height() / 2});
      };
      checkCaption("main");
      captureSheet(*window, engine, appearance, "workspace");
      QVERIFY(!QTest::currentTestFailed());
      QCOMPARE(center(toggle), QPoint(18, 18));
      QCOMPARE(center(title).y(), corner.y());
      auto *brand = find("projectBrand");
      auto *goal = find("goalButton");
      auto *files = find("projectFilesButton");
      auto *dialog = window->findChild<QObject *>("goalEditor");
      QVERIFY(brand && goal && files && dialog);
      QCOMPARE(brand->property("text").toString(), "NeverD Harness");
      QCOMPARE(brand->mapToScene({0, 0}).x(), 40);
      QCOMPARE(center(brand).y(), corner.y());
      QCOMPARE(goal->property("glyph").toString(), "bookmark");
      QVERIFY(goal->property("text").toString().isEmpty());
      QCOMPARE(goal->property("hint").toString(), "Set a persistent goal…");
      QCOMPARE(goal->size(), files->size());
      QCOMPARE(center(goal).y(), center(files).y());
      goal->forceActiveFocus(Qt::TabFocusReason);
      QTest::keyClick(window, Qt::Key_Space);
      QTRY_VERIFY(dialog->property("opened").toBool());
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!dialog->property("visible").toBool());
      const auto start = title->mapToScene({0, 0}).x();
      editor->forceActiveFocus();
      editor->setProperty("text", "Keep this draft");
      QTest::mouseClick(window, Qt::LeftButton, {}, center(toggle));
      QTRY_VERIFY(!find("projectSidebar") && !find("projectSidebarResize"));
      QTRY_VERIFY(title->mapToScene({0, 0}).x() < start);
      QVERIFY(title->mapToScene({0, 0}).x() >= toggle->width());
      QCOMPARE(center(close), corner);
      QVERIFY(window->property("sideOpen").toBool());
      QVERIFY(editor->hasActiveFocus());
      QTest::keyClick(window, Qt::Key_B,
                      Qt::ControlModifier | Qt::ShiftModifier);
      QTRY_VERIFY(find("projectSidebar") && find("projectSidebarResize"));
      QTRY_COMPARE(title->mapToScene({0, 0}).x(), start);
      QVERIFY(editor->hasActiveFocus());
      QCOMPARE(editor->property("text").toString(), "Keep this draft");
      QVERIFY(window->property("sideOpen").toBool());
      QTest::keyClick(window, Qt::Key_Comma, Qt::ControlModifier);
      QTRY_VERIFY(find("settingsSearch"));
      QTRY_VERIFY(find("windowControl-close") != close);
      auto *settingsClose = find("windowControl-close");
      QVERIFY(settingsClose);
      QTRY_COMPARE(center(settingsClose), corner);
      checkCaption("settings");
      QVERIFY(!QTest::currentTestFailed());
      QVERIFY(!toggle->isEnabled());
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("settingsSearch"));
      QTest::keyClick(window, Qt::Key_B, Qt::ControlModifier);
      QTRY_VERIFY(!window->property("sideOpen").toBool());
      // Hiding preserves the sole tab. Closing that tab must also dismiss
      // the pane, without reopening a tabless, unclosable file view.
      QTest::keyClick(window, Qt::Key_B, Qt::ControlModifier);
      QTRY_VERIFY(find("closeSidebarTab") && find("sideChatComposer"));
      QTest::mouseClick(window, Qt::LeftButton, {},
                        center(find("closeSidebarTab")));
      QTRY_VERIFY(!window->property("sideOpen").toBool());
      QTRY_VERIFY(editor->hasActiveFocus());
      QCOMPARE(editor->property("text").toString(), "Keep this draft");
      QTest::keyClick(window, Qt::Key_B, Qt::ControlModifier);
      QTRY_VERIFY(find("openProjectFilesView"));
      QVERIFY(!window->property("sideOpen").toBool());
      if (!qEnvironmentVariableIsEmpty("NEVERD_HARNESS_UI_CAPTURES"))
        QTRY_VERIFY_WITH_TIMEOUT(
            window->property("noticeText").toString().isEmpty(), 8000);
      captureSheet(*window, engine, appearance, "views-menu");
      const auto *theme =
          engine.singletonInstance<QObject *>("NeverD.Harness", "Theme");
      QVERIFY(theme);
      const auto checkInk = [&](const char *name) {
        auto *entry = find(name);
        QVERIFY2(entry, name);
        QCOMPARE(entry->property("ink"), theme->property("secondary"));
        QCOMPARE(entry->property("highlightedInk"),
                 theme->property("menuSelectionText"));
      };
      for (const auto *name :
           {"openProjectFilesView", "sideView-comment", "sideView-sync",
            "sideView-outline", "sideView-link", "sideView-review",
            "sideView-bookmark"})
        checkInk(name);
      QTest::keyClick(window, Qt::Key_Escape);
      auto *menu = window->findChild<QObject *>("projectContextMenu");
      QVERIFY(menu);
      window->setProperty("menuObject", "example");
      QVERIFY(QMetaObject::invokeMethod(menu, "open"));
      QTRY_VERIFY(find("projectAction-float"));
      for (const auto *name :
           {"projectAction-float", "projectAction-open", "projectAction-sync",
            "projectAction-bookmark", "projectAction-comment"})
        checkInk(name);
      QTest::keyClick(window, Qt::Key_Escape);
      window->setProperty("menuObject", "");
      QVERIFY(QMetaObject::invokeMethod(menu, "open"));
      QTRY_VERIFY(find("projectAction-list_remove"));
      checkInk("projectAction-list_remove");
      QTest::keyClick(window, Qt::Key_Escape);
      auto *sessions = window->findChild<QObject *>("sessionContextMenu");
      QVERIFY(sessions && QMetaObject::invokeMethod(sessions, "open"));
      QTRY_VERIFY(find("pinSession"));
      checkInk("pinSession");
      checkInk("renameSession");
      checkInk("editSessionPrompt");
      checkInk("projectAction-archive");
      auto *trash = find("projectAction-trash");
      QVERIFY(trash);
      QCOMPARE(trash->property("ink"), theme->property("error"));
      QTest::keyClick(window, Qt::Key_Escape);
      window->resize(800, 560);
      auto prefs = appearance.preferences();
      prefs["sidebarWidth"] = 350;
      QVERIFY(appearance.save(prefs).isEmpty());
      QTRY_COMPARE(title->property("text").toString(),
                   QString("Before the fork"));
      // Large UI text and a saved wide sidebar must not push Search into
      // the projects column or Send beyond the composer.
      prefs["interfacePx"] = 28;
      prefs["sidebarWidth"] = 520;
      QVERIFY(appearance.save(prefs).isEmpty());
      auto *sidebar = find("projectSidebar");
      auto *send = find("requestSend");
      QVERIFY(sidebar && send);
      QTRY_VERIFY(sidebar->width() > 350);
      QTRY_VERIFY(close->height() > 36);
      QTRY_COMPARE(goal->size(), files->size());
      QVERIFY(goal->property("text").toString().isEmpty());
      QCOMPARE(center(close).y(), center(toggle).y());
      const auto *tools = close->parentItem();
      QVERIFY(tools->mapToScene({0, 0}).x() > sidebar->width());
      const auto *actions = find("requestActions");
      QVERIFY(actions);
      QTRY_COMPARE(actions->width(), actions->parentItem()->width());
      QTRY_VERIFY(actions->width() < 360);
      QVERIFY(!find("toolAccessButton"));
      for (const char *name :
           {"requestScope", "composerModel", "quickEffort"}) {
        auto *control = find(name);
        QVERIFY(control);
        if (control->isVisible()) {
          QVERIFY(control->mapToItem(actions, QPointF{}).x() >= 0);
          QVERIFY(control->mapToItem(actions, {control->width(), 0}).x() <=
                  actions->width());
        }
      }
      QVERIFY(send->mapToItem(actions, {send->width(), 0}).x() <=
              actions->width());

      // When a long scope pushes the model to a second row, Send belongs
      // beside it, not on an otherwise empty third row.
      prefs["sidebarWidth"] = 232;
      QVERIFY(appearance.save(prefs).isEmpty());
      QTRY_VERIFY(actions->width() > 440);
      auto *model = find("composerModel");
      auto *effort = find("quickEffort");
      QVERIFY(model && effort);
      QTRY_COMPARE(center(model).y(), center(send).y());
      QCOMPARE(center(effort).y(), center(send).y());
      return;
    }
    if (check == WindowCheck::Resize) {
      auto *grip = window->findChild<QQuickItem *>("projectSidebarResize");
      auto *sidebar = window->findChild<QQuickItem *>("projectSidebar");
      QVERIFY(grip && sidebar);
      checkRailDivider(engine, grip);
      const auto center = [&grip] {
        return grip->mapToScene(grip->boundingRect().center()).toPoint();
      };
      const auto drag = [&](int dx) {
        const auto start = center() + QPoint(3, 0);
        QTest::mousePress(window, Qt::LeftButton, {}, start);
        QTest::mouseMove(window, start + QPoint(dx / 2, 0));
        QCoreApplication::processEvents();
        QTest::mouseMove(window, start + QPoint(dx, 0));
        QTest::mouseRelease(window, Qt::LeftButton, {}, start + QPoint(dx, 0));
      };
      const auto original = sidebar->width();
      drag(90);
      QTRY_COMPARE(sidebar->width(), original + 90);
      drag(-40);
      QTRY_COMPARE(sidebar->width(), original + 50);
      HarnessAppearance reloaded(directory.path(), QFont("Sans Serif", 11));
      QCOMPARE(reloaded.preferences()["sidebarWidth"].toInt(), original + 50);
      QTest::keyClick(window, Qt::Key_B,
                      Qt::ControlModifier | Qt::ShiftModifier);
      QTRY_VERIFY(!sidebar->isVisible());
      QTest::keyClick(window, Qt::Key_B,
                      Qt::ControlModifier | Qt::ShiftModifier);
      QTRY_VERIFY(sidebar->isVisible());
      QTRY_COMPARE(sidebar->width(), original + 50);
      drag(500);
      QTRY_VERIFY(sidebar->width() > original + 50);
      const auto wide = sidebar->width();
      window->resize(1100, 760);
      QTRY_VERIFY(sidebar->width() < wide);
      window->resize(1280, 760);
      QTRY_COMPARE(sidebar->width(), wide);
      drag(-480);
      QTRY_VERIFY(sidebar->width() < original);
      QVERIFY(sidebar->width() >= 200);
      QTest::mouseDClick(window, Qt::LeftButton, {}, center());
      QTRY_COMPARE(sidebar->width(), original);
      QCOMPARE(appearance.preferences()["sidebarWidth"].toInt(), 0);

      // The other edge moves in the opposite direction. Hiding the dock
      // or temporarily floating it must not reset either stored width.
      grip = window->findChild<QQuickItem *>("detailsResize");
      auto *details = window->findChild<QQuickItem *>("detailsPanel");
      QVERIFY(grip && details && details->isVisible());
      // The idle, configured composer has neither a status nor a rate.
      // Send still follows the trailing edge when the dock gets wider.
      auto *side = visibleItem(details, "sideChatComposer");
      auto *send = visibleItem(details, "sideSend");
      QVERIFY(side && send);
      auto *box = side->property("commandAnchor").value<QQuickItem *>();
      QVERIFY(box);
      const auto inset = [&] {
        return box->width() -
               send->mapToItem(box, send->boundingRect().topRight()).x();
      };
      QTRY_COMPARE(inset(), 10);
      const auto preferred = details->width();
      drag(-88);
      QTRY_COMPARE(details->width(), preferred + 88);
      QTRY_COMPARE(inset(), 10);
      QCOMPARE(sidebar->width(), original);
      HarnessAppearance saved(directory.path(), QFont("Sans Serif", 11));
      QCOMPARE(saved.preferences()["detailsWidth"].toInt(), preferred + 88);
      QTest::keyClick(window, Qt::Key_B, Qt::ControlModifier);
      QTRY_VERIFY(!grip->isVisible());
      QTest::keyClick(window, Qt::Key_B, Qt::ControlModifier);
      QTRY_VERIFY(grip->isVisible());
      QTRY_COMPARE(details->width(), preferred + 88);
      // A laptop window can still fit three compact columns. A saved
      // wide rail must not cover Send, or rewrite its preferred width.
      auto *mainSend = window->findChild<QQuickItem *>("requestSend");
      QVERIFY(mainSend);
      const auto beside = [&] {
        return !details->property("floating").toBool() &&
               mainSend->mapToItem(details, {mainSend->width(), 0}).x() <= 0;
      };
      window->resize(980, 680);
      QTRY_VERIFY(beside());
      QCOMPARE(appearance.preferences()["detailsWidth"].toInt(),
               preferred + 88);
      window->resize(900, 680);
      QTRY_VERIFY(details->property("floating").toBool());
      QTRY_COMPARE(details->width(), preferred + 88);
      // Reclaim the projects column before covering the conversation.
      QTest::keyClick(window, Qt::Key_B,
                      Qt::ControlModifier | Qt::ShiftModifier);
      QTRY_VERIFY(!sidebar->isVisible());
      QTRY_VERIFY(beside());
      QTest::keyClick(window, Qt::Key_B,
                      Qt::ControlModifier | Qt::ShiftModifier);
      QTRY_VERIFY(sidebar->isVisible() &&
                  details->property("floating").toBool());
      QTRY_COMPARE(details->width(), preferred + 88);
      drag(40);
      QTRY_COMPARE(details->width(), preferred + 48);
      window->resize(1280, 760);
      QTRY_VERIFY(!details->property("floating").toBool());
      QTRY_COMPARE(details->width(), preferred + 48);
      QTest::mouseDClick(window, Qt::LeftButton, {}, center());
      QTRY_COMPARE(details->width(), preferred);
      QCOMPARE(appearance.preferences()["detailsWidth"].toInt(), 0);
      return;
    }
    for (const auto *name : {"requestComposer", "sideChatComposer"}) {
      auto *editor = window->findChild<QQuickItem *>(name);
      QVERIFY(editor);
      auto *dialog = editor->findChild<QObject *>("compactConversationDialog");
      QVERIFY(dialog);
      editor->forceActiveFocus();
      QTRY_VERIFY(editor->hasActiveFocus());
      QSignalSpy sends(editor, SIGNAL(submitRequested()));
      QSignalSpy compacts(editor, SIGNAL(compactRequested()));
      editor->setProperty("text", "/compact");
      QVERIFY(!editor->property("canSubmit").toBool());
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(dialog->property("opened").toBool());
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!dialog->property("visible").toBool());
      QCOMPARE(sends.size(), 0);
      QCOMPARE(compacts.size(), 0);
      QVERIFY(editor->property("text").toString().isEmpty());
    }
    const auto run = [&](const char *name, const QString &argument) {
      auto *editor = window->findChild<QQuickItem *>(name);
      QVERIFY(editor);
      editor->forceActiveFocus();
      QTRY_VERIFY(editor->hasActiveFocus());
      QSignalSpy sends(editor, SIGNAL(submitRequested()));
      // Preserve the old shorthand even with /experts in both menus.
      editor->setProperty("text", "/exp");
      QTest::keyClick(window, Qt::Key_Tab);
      QCOMPARE(editor->property("text").toString(), "/export ");
      editor->setProperty("text", "/expe");
      QTest::keyClick(window, Qt::Key_Tab);
      QCOMPARE(editor->property("text").toString(), "/experts");
      editor->setProperty("text", "/bat");
      QTest::keyClick(window, Qt::Key_Tab);
      QCOMPARE(editor->property("text").toString(), "/batch");
      editor->setProperty("text", "/export" + argument);
      QVERIFY(!editor->property("canSubmit").toBool());
      QTest::keyClick(window, Qt::Key_Return);
      QCOMPARE(sends.count(), 0);
      QTRY_VERIFY(editor->property("text").toString().isEmpty());
    };
    run("sideChatComposer", " exports/侧边 chat@");
    QFile side(directory.filePath("project/exports/侧边 chat@.md"));
    QVERIFY(side.open(QIODevice::ReadOnly));
    const auto branch = side.readAll();
    QVERIFY(branch.contains("Before the fork"));
    QVERIFY(branch.contains("Main conversation"));
    QVERIFY(!branch.contains("Only in main"));

    run("requestComposer", " exports/main notes");
    QFile main(directory.filePath("project/exports/main notes.md"));
    QVERIFY(main.open(QIODevice::ReadOnly));
    const auto transcript = QString::fromUtf8(main.readAll());
    QVERIFY(transcript.contains("Only in main"));
    QVERIFY(!transcript.contains("/export"));
    QCOMPARE(workspace.messages().size(), 2);
    QVERIFY(workspace.sideChat()->messages().isEmpty());
    if (hasIsolatedClipboard()) {
      run("requestComposer", "");
      QCOMPARE(QGuiApplication::clipboard()->text(), transcript);

      // The row menu targets that row, not the empty, newly selected chat.
      QVERIFY(workspace.createSession(workspace.activeId()));
      QTRY_VERIFY(visibleItem(
          window->contentItem(),
          "session:" + workspace.activeProject()["sessionId"].toString()));
      QTRY_VERIFY(visibleItem(window->contentItem(), "session:"));
      auto *row = visibleItem(window->contentItem(), "session:");
      QTest::mouseClick(
          window, Qt::RightButton, {},
          row->mapToScene(row->boundingRect().center()).toPoint());
      QTRY_VERIFY(visibleItem(window->contentItem(), "exportSession"));
      auto *action = visibleItem(window->contentItem(), "exportSession");
      QTest::mouseClick(
          window, Qt::LeftButton, {},
          action->mapToScene(action->boundingRect().center()).toPoint());
      auto *dialog = window->findChild<QObject *>("exportSessionDialog");
      QVERIFY(dialog);
      QTRY_VERIFY(dialog->property("visible").toBool());
      // Exercise the real Save/Replace UI, including the suffix and URL
      // round trip. Declining overwrite must not close the picker.
      const QString name = directory.filePath("示例 #1 %23 + & [A]");
      QFile saved(name + ".md");
      QVERIFY(saved.open(QIODevice::NewOnly | QIODevice::WriteOnly));
      QCOMPARE(saved.write("first"), 5);
      saved.close();
      const auto find = [&](const char *id) {
        return visibleItem(window->contentItem(), id);
      };
      QTRY_VERIFY(find("pickerName"));
      auto *field = find("pickerName");
      field->forceActiveFocus();
      QInputMethodEvent input;
      input.setCommitString(name);
      QCoreApplication::sendEvent(field, &input);
      QCOMPARE(field->property("text").toString(), name);
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(find("pickerDecline"));
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!find("pickerDecline"));
      QVERIFY(dialog->property("visible").toBool());
      QVERIFY(saved.open(QIODevice::ReadOnly));
      QCOMPARE(saved.readAll(), "first");
      saved.close();
      QTest::keyClick(window, Qt::Key_Return);
      QTRY_VERIFY(find("pickerConfirm"));
      QVERIFY(QMetaObject::invokeMethod(find("pickerConfirm"), "click"));
      QTRY_VERIFY(!dialog->property("visible").toBool());
      QCOMPARE(dialog->property("selectedFile").toUrl().toLocalFile(),
               saved.fileName());
      QVERIFY(saved.open(QIODevice::ReadOnly));
      QCOMPARE(QString::fromUtf8(saved.readAll()), transcript);
      QVERIFY(workspace.messages().isEmpty());
    }
    QVERIFY(workspace.prepareClose());
  }

private slots:
  void streamingReplyKeepsSelectionAndCopyControl() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/MarkdownView.qml");
    QQmlComponent component(&engine, QUrl::fromLocalFile(path));
    QQuickWindow window;
    window.resize(520, 400);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *edit = qobject_cast<QQuickItem *>(root.get());
    QVERIFY(edit);
    edit->setParentItem(window.contentItem());
    edit->setWidth(500);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    edit->setProperty("streaming", true);
    const QString start = "Summary of `sample.id`\n\n```python\nprint(42)";
    edit->setProperty("source", start);
    auto *renderer = edit->findChild<MarkdownDocument *>();
    QVERIFY(renderer);
    // Repeater delegates have a visual parent, not an owning QObject
    // relationship to the TextEdit.
    const auto copy = [&]() -> QQuickItem * {
      for (auto *item : edit->childItems())
        if (item->objectName() == "copyCodeButton")
          return item;
      return nullptr;
    };
    QTRY_VERIFY(copy());
    QPointer<QQuickItem> button(copy());
    QCOMPARE(button->width(), 28);
    QCOMPARE(button->height(), 28);
    QCOMPARE(button->property("glyphSize").toInt(), 14);
    QSignalSpy changes(&renderer->textDocument(),
                       &QTextDocument::contentsChange);
    QVERIFY(QMetaObject::invokeMethod(edit, "select", Q_ARG(int, 0),
                                      Q_ARG(int, 7)));
    // Extending an open fence must not clear and reinsert the prose above
    // it. The copy target includes the latest tokens, not a stale snapshot.
    edit->setProperty("source", start + "\nret");
    QTRY_VERIFY(renderer->textDocument().toPlainText().contains("ret"));
    edit->setProperty("source", start + "\nreturn 9");
    QTRY_VERIFY(renderer->textDocument().toPlainText().contains("return 9"));
    QVERIFY(button && copy() == button);
    QCOMPARE(edit->property("selectedText").toString(), "Summary");
    if (hasIsolatedClipboard()) {
      renderer->copyCodeAt(
          renderer->textDocument().find("return").selectionStart());
      QCOMPARE(QGuiApplication::clipboard()->text(), "print(42)\nreturn 9");
    }
    QVERIFY(!changes.isEmpty());
    for (const auto &change : changes)
      QVERIFY(change[0].toInt() >= 7);
    edit->setWidth(280);
    edit->setProperty("source", start +
                                    "\n```\n\n| Name | Value |\n| --- | ---: |"
                                    "\n| `size` | 42 |\n\nA last paragraph.");
    QTRY_VERIFY(
        renderer->textDocument().toPlainText().contains("last paragraph"));
    QCOMPARE(edit->property("selectedText").toString(), "Summary");
    QCOMPARE(renderer->inlineCodeRects().size(), 2);
    QCOMPARE(renderer->tableRules().size(), 1);
    QVERIFY(button && copy() == button);
    QTRY_VERIFY(button->x() < edit->width());
    edit->setProperty("canReference", true);
    auto quote = [&]() -> QQuickItem * {
      for (auto *item : edit->childItems())
        if (item->objectName() == "quoteCodeButton")
          return item;
      return nullptr;
    };
    QTRY_VERIFY(quote());
    QCOMPARE(quote()->size(), button->size());
    QCOMPARE(quote()->y(), button->y());
    QCOMPARE(qAbs(quote()->x() - button->x()), button->width());
    QVERIFY(button->x() + button->width() <= edit->width());
    edit->setProperty("streaming", false);
    edit->setProperty("source", "No longer code");
    QTRY_VERIFY(!copy());
  }

  void liveProgressUsesTheMatchingRun() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA(
                                         "../ui/ChatTranscript.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *list = qobject_cast<QQuickItem *>(root.get());
    QQuickWindow window;
    window.resize(330, 360);
    list->setParentItem(window.contentItem());
    list->setSize(window.size());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QVariantMap entry{{"id", "a"},
                      {"runId", "live"},
                      {"role", "assistant"},
                      {"status", "running"},
                      {"text", ""}};
    QVariantMap run{{"id", "live"},
                    {"revision", 0},
                    {"steps", 1},
                    {"finishedTools", 0},
                    {"activeTools", 0}};
    bool judging = false, delegating = false;
    QVariantList additions;
    qint64 workerOutputAtMs = -1;
    const auto publish = [&] {
      const auto children = [&](const QString &name) {
        if (!delegating)
          return QVariantList{};
        QVariantList tasks{QVariantMap{{"runId", "live"},
                                       {"depth", 1},
                                       {"label", "first"},
                                       {"state", "succeeded"}}};
        if (workerOutputAtMs >= 0)
          tasks.append(QVariantMap{{"runId", "live"},
                                   {"depth", 1},
                                   {"label", "batch_check"},
                                   {"state", "running"},
                                   {"modelOutputAtMs", workerOutputAtMs},
                                   {"steps", 1}});
        tasks.append(QVariantMap{{"runId", "live"},
                                 {"depth", 1},
                                 {"label", name},
                                 {"state", "queued"}});
        return tasks;
      };
      const QVariantMap side{
          {"progress", children("side_check")},
          {"contextUsage",
           QVariantMap{{"run", run}, {"judgingEffort", judging}}}};
      auto backend = side;
      backend["progress"] = children(QString(64, 'm'));
      backend["sideChat"] = side;
      list->setProperty("backend", backend);
      list->setProperty("sourceMessages", QVariantList{entry} + additions);
    };
    const auto progress = [&]() -> QString {
      auto *label = visibleItem(list, "publicRunProgress");
      return label ? label->property("text").toString() : QString{};
    };
    const auto effort = [&]() -> QString {
      auto *label = visibleItem(list, "answerEffort");
      return label ? label->property("text").toString() : QString{};
    };
    publish();
    QTRY_COMPARE(progress(), "Waiting for the model…");
    QVERIFY(effort().isEmpty());
    entry["createdAt"] = QDateTime::currentDateTimeUtc().addSecs(-125).toString(
        Qt::ISODateWithMs);
    run["lastActivityAtMs"] = QDateTime::currentMSecsSinceEpoch() - 65000;
    run["quietAfterMs"] = 15000;
    publish();
    QTRY_VERIFY(progress().contains("No update for 1m "));
    // Storage appends the steer. The reply stays at the bottom of the
    // view, with the same live clock.
    const QVariantMap steer{{"id", "s"},
                            {"role", "user"},
                            {"inputKind", "steer"},
                            {"status", "pending"},
                            {"text", "Use the shorter example."}};
    list->setProperty("sourceMessages", QVariantList{entry, steer});
    const auto shown = engine.newQObject(list).property("messages");
    QCOMPARE(shown.property(0).property("id").toString(), "s");
    QCOMPARE(shown.property(1).property("id").toString(), "a");
    QTRY_VERIFY(progress().contains("No update for 1m "));
    run["receiving"] = true;
    run["lastActivityAtMs"] = QDateTime::currentMSecsSinceEpoch();
    publish();
    QTRY_COMPARE(progress(), "Receiving model output…");
    entry["text"] = "A **longer** example";
    publish();
    QTRY_COMPARE(progress(), "Writing reply…");
    // The last output signal may still be from the previous stream.
    additions = {steer};
    entry["text"] = "";
    publish();
    QTRY_COMPARE(progress(), "Update received");
    QTRY_VERIFY(visibleItem(list, "steerPreview"));
    QVERIFY(visibleItem(list, "steerPreview")
                ->property("text")
                .toString()
                .contains("A longer example"));
    run["activeTools"] = 1;
    publish();
    QTRY_VERIFY(progress().contains("Running"));
    auto saved = steer;
    saved["status"] = "saved";
    additions = {saved};
    run["activeTools"] = 0;
    run["receiving"] = false;
    publish();
    QTRY_COMPARE(progress(), "Update received");
    run["receiving"] = true;
    publish();
    QTRY_COMPARE(progress(), "Model responding to update…");
    entry["text"] = "Shorter";
    publish();
    QTRY_COMPARE(progress(), "Writing reply…");
    entry["status"] = "succeeded";
    publish();
    QTRY_VERIFY(!visibleItem(list, "steerPreview"));
    QTRY_VERIFY(!visibleItem(list, "steerReply:s"));
    saved["steerReply"] = "I'll shorten the example.";
    additions = {saved};
    publish();
    QTRY_VERIFY(visibleItem(list, "steerReply:s"));
    entry["status"] = "running";
    additions.clear();
    entry["text"] = "";
    publish();
    judging = true;
    publish();
    QTRY_COMPARE(effort(), "Choosing reasoning effort…");
    judging = false;
    run["effort"] = QVariantMap{{"level", "high"}, {"reason", "judge"}};
    publish();
    QTRY_COMPARE(effort(),
                 "Effort: Auto → High · Model assessment: complex task");
    run["effort"] = QVariantMap{
        {"level", "high"}, {"reason", "judge"}, {"judgeModel", "Reviewer"}};
    publish();
    QTRY_VERIFY(effort().contains("Advisor: Reviewer"));
    run["effort"] = QVariantMap{{"level", "max"}, {"reason", "deep"}};
    publish();
    QTRY_COMPARE(
        effort(),
        "Effort: Auto → Maximum · Explicit request for deep reasoning");
    run["effort"] = QVariantMap{{"level", "medium"}, {"reason", "read"}};
    publish();
    QTRY_COMPARE(effort(),
                 "Effort: Auto → Medium · Explicit project file read");
    run["effort"] = QVariantMap{{"level", "medium"}, {"reason", "fallback"}};
    publish();
    QTRY_VERIFY(effort().contains("No valid assessment"));
    run["effort"] = QVariantMap{{"level", "high"}, {"reason", "history"}};
    publish();
    QTRY_COMPARE(effort(), "Effort: Auto → High · Historical task feedback");
    run["effort"] = QVariantMap{
        {"level", "high"}, {"reason", "complex"}, {"reviewTokens", 700}};
    publish();
    QTRY_COMPARE(effort(), "Effort: Auto → High · Complex or multi-part "
                           "question · Soft reasoning target: 700 tokens");
    run["effort"] = QVariantMap{
        {"level", "default"}, {"reason", "chat"}, {"preferred", "medium"}};
    publish();
    QTRY_VERIFY(effort().contains("Auto → Provider default"));
    QVERIFY(effort().contains("\nNo confirmed support for Medium"));
    list->setWidth(1800);
    QTRY_VERIFY(effort().contains(" · No confirmed support for Medium"));
    list->setWidth(window.width());
    QTRY_VERIFY(effort().contains("\nNo confirmed support for Medium"));
    run["effort"] = QVariantMap{{"level", "max"}, {"reason", "manual"}};
    publish();
    QTRY_COMPARE(effort(), "Effort: Maximum · Manual selection");
    const QVariantMap opening{{"level", "low"}, {"reason", "short"}};
    run["effort"] = opening;
    publish();
    QTRY_COMPARE(effort(), "Effort: Auto → Low · Short opening message");
    QVERIFY(!visibleItem(list, "executionToggle"));
    entry["text"] = "Hello";
    publish();
    QTRY_COMPARE(progress(), "Writing reply…");
    run["activeTools"] = 1;
    run["tool"] = "read_subagent";
    run["waitingForExpert"] = "rows";
    publish();
    QTRY_VERIFY(progress().contains("Waiting for expert rows…"));
    run.remove("waitingForExpert");
    run["revision"] = 1;
    run["activeTools"] = 3;
    run["tool"] = "read_project_file";
    delegating = true;
    auto prefs = appearance.preferences();
    for (auto *name : {"dark", "hc-dark", "light", "hc-light"}) {
      prefs["theme"] = name;
      QVERIFY(appearance.save(prefs).isEmpty());
      list->setProperty("sideContext", appearance.light());
      publish();
      QTRY_COMPARE(effort(), "Effort: Auto → Low · Short opening message");
      QTRY_VERIFY(progress().contains("× 2"));
      QVERIFY(progress().contains("Subtasks finished: 1/2"));
      QTRY_VERIFY(visibleItem(list, "subagentName"));
      const auto *child = visibleItem(list, "subagentName");
      QTRY_COMPARE(child->property("text").toString(),
                   appearance.light() ? QString("side_check")
                                      : QString(64, 'm'));
      QTRY_VERIFY(child->width() <= 0.4 * list->width());
      QVERIFY(progress().contains("Steps: 1"));
      QTRY_VERIFY(visibleItem(list, "runElapsed") &&
                  visibleItem(list, "runElapsed")
                      ->property("text")
                      .toString()
                      .startsWith("2m "));
      QVERIFY(visibleItem(list, "executionToggle"));
    }
    // Two pending delegations, but only one is executing. The active
    // worker has not received model output until its first decoded delta.
    run["activeTools"] = 2;
    run["tool"] = "spawn_subagent";
    workerOutputAtMs = 0;
    publish();
    QTRY_VERIFY(progress().contains("Subtasks finished: 1/3"));
    QVERIFY(progress().contains("Queued: 1"));
    QVERIFY(!progress().contains("× 2"));
    const auto childActivity = [&] {
      auto *item = visibleItem(list, "subagentActivity");
      return item ? item->property("text").toString() : QString{};
    };
    QTRY_COMPARE(childActivity(), "Waiting for the model…");
    workerOutputAtMs = QDateTime::currentMSecsSinceEpoch();
    publish();
    QTRY_COMPARE(childActivity(), "Receiving model output…");
    // Another worker still sends deltas. Its output must not keep this
    // worker in the receiving phase, or mark the entire run as silent.
    run["lastActivityAtMs"] = workerOutputAtMs;
    workerOutputAtMs -= 65000;
    publish();
    QTRY_COMPARE(childActivity(), "Waiting for the model…");
    QVERIFY(!progress().contains("No update for"));
    run["lastActivityAtMs"] = workerOutputAtMs;
    publish();
    QTRY_VERIFY(progress().contains("No update for"));
    run["lastActivityAtMs"] = QDateTime::currentMSecsSinceEpoch();
    workerOutputAtMs = -1;
    // A streaming side answer owns its Copy button. No orphan tools row
    // below the execution log, even when the effort description wraps.
    delegating = false;
    entry["text"] = "A reply in progress";
    list->setProperty("sideContext", true);
    publish();
    QTRY_VERIFY(visibleItem(list, "copyMessage:a"));
    const auto *copy = visibleItem(list, "copyMessage:a");
    const auto *effortLabel = visibleItem(list, "answerEffort");
    QVERIFY(effortLabel && visibleItem(list, "publicRunProgress"));
    QTRY_VERIFY(copy->mapToItem(effortLabel, QPointF{}).x() >=
                effortLabel->width());
    QTRY_VERIFY(
        copy->mapToItem(visibleItem(list, "publicRunProgress"), QPointF{}).y() <
        0);
    QCOMPARE(copy->opacity(), 1.0);
    list->setWidth(760);
    const auto *status = visibleItem(list, "publicRunProgress");
    const auto *details = visibleItem(list, "executionToggle");
    QVERIFY(status && details);
    QTRY_COMPARE(status->property("lineCount").toInt(), 1);
    QTRY_VERIFY(details->mapToItem(status, QPointF{}).x() -
                    status->property("contentWidth").toReal() <
                24);
    list->setWidth(330);
    run["activeTools"] = 0;
    run["finishedTools"] = 2;
    run["failedTools"] = 1;
    run["revision"] = 4;
    const QVariantMap finalChoice{
        {"level", "high"}, {"reason", "failure"}, {"first", opening}};
    run["effort"] = finalChoice;
    publish();
    QTRY_VERIFY(progress().contains("Failed: 1"));
    QTRY_COMPARE(effort(), "Effort: Auto → High · Tool failure");
    run["id"] = "other";
    delegating = true;
    run["lastActivityAtMs"] = QDateTime::currentMSecsSinceEpoch() - 65000;
    publish();
    QTRY_COMPARE(progress(), "Writing reply…");
    QVERIFY(!visibleItem(list, "subagentName"));
    QTRY_VERIFY(effort().isEmpty());
    QVERIFY(!visibleItem(list, "runElapsed"));
    entry["status"] = "succeeded";
    entry["createdAt"] = "2026-01-05T12:32:15Z";
    list->setProperty("allowQuote", true);
    // A finished reply has one compact line of tools when there is room.
    // At side-pane width the timing must wrap rather than cover the log.
    list->setWidth(760);
    entry["turnUsage"] = QVariantMap{
        {"hasExecution", true}, {"executionRows", 9}, {"effort", finalChoice},
        {"input", 120},         {"output", 32},       {"elapsedMs", 65000}};
    publish();
    QTRY_VERIFY(progress().isEmpty());
    QTRY_COMPARE(effort(), "Effort: Auto → High · Tool failure");
    QTRY_VERIFY(visibleItem(list, "usageToggle"));
    auto *usage = visibleItem(list, "usageToggle");
    auto *log = visibleItem(list, "executionToggle");
    QVERIFY(log);
    const auto center = [](QQuickItem *item) {
      return item->mapToScene(item->boundingRect().center());
    };
    QTRY_VERIFY(qAbs(center(log).y() - center(usage).y()) < 1);
    QVERIFY(usage->mapToItem(log, QPointF{}).x() >= log->width());
    // Crossing the width of a timestamp used to make it alternate between
    // visible and hidden indefinitely. Exercise the intermediate sizes too.
    for (const int w : {380, 404, 428, 452, 476}) {
      list->setWidth(w);
      QTest::qWait(25);
      const auto *button = visibleItem(list, "copyMessage:a");
      QVERIFY(button &&
              button->mapToItem(list, QPointF{}).x() + button->width() <=
                  list->width());
    }
    list->setWidth(260);
    QTRY_VERIFY(usage->mapToItem(log, QPointF{}).y() >= log->height());
    QVERIFY(QMetaObject::invokeMethod(usage, "click"));
    QTRY_VERIFY(visibleItem(list, "turnUsage"));
    QTRY_VERIFY(visibleItem(list, "turnUsage")
                    ->property("text")
                    .toString()
                    .contains("First request: Effort: Auto → Low"));
    QVERIFY(QMetaObject::invokeMethod(usage, "click"));
    prefs["language"] = "zh-CN";
    QVERIFY(appearance.save(prefs).isEmpty());
    engine.retranslate();
    QTRY_COMPARE(effort(), "推理：自动 → 高 · 工具调用失败");
    QVERIFY(useEnglish(appearance).isEmpty());
    engine.retranslate();
    list->setWidth(760);
    QTRY_VERIFY(qAbs(center(log).y() - center(usage).y()) < 1);
    entry["turnUsage"] = QVariantMap{{"hasExecution", false}};
    publish();
    QVERIFY(!visibleItem(list, "executionToggle"));
    QTRY_VERIFY(effort().isEmpty());

    // The same clock should reach a reader above the tail without a second
    // status bar or a jump back to the streaming text.
    entry["status"] = "running";
    entry["createdAt"] = QDateTime::currentDateTimeUtc().addSecs(-125).toString(
        Qt::ISODateWithMs);
    entry["text"] = QString("Earlier paragraph.\n\n").repeated(70);
    run["id"] = "live";
    delegating = false;
    publish();
    QTRY_VERIFY(list->property("contentHeight").toReal() > list->height());
    list->setProperty("followTail", false);
    QVERIFY(QMetaObject::invokeMethod(list, "positionViewAtBeginning"));
    QTRY_VERIFY(visibleItem(list, "jumpToLatest"));
    const auto activity = [&] {
      return list->findChild<QQuickItem *>("jumpToLatest")
          ->property("activity")
          .toString();
    };
    QTRY_VERIFY(activity().contains("No update for"));
    QVERIFY(activity().contains("Steps: 1"));
    run["lastActivityAtMs"] = QDateTime::currentMSecsSinceEpoch();
    publish();
    QTRY_VERIFY(!activity().contains("No update for"));
    QVERIFY(list->property("atYBeginning").toBool());
    QVERIFY(!list->property("followTail").toBool());
  }

  void expandedDelegationsTrackTheLiveQueue() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine);
    const auto path = QFINDTESTDATA("../ui/ExecutionView.qml");
    component.setData(
        R"(
import QtQuick
ExecutionView {
    width: 420; columnWidth: width
    property bool admitted: false
    property int reads: 0
    active: true; runId: "live"
    usage: ({run: {id: runId, revision: 1}})
    progress: [{runId, depth: 1, label: "check", taskName: "check", state: admitted ? "running" : "queued"},
               {runId: "old", depth: 1, label: "check", taskName: "check", state: "running"}]
    backend: QtObject {
        property string toolAccess: "full"
        function execution(id) {
            reads++
            return [{id:"a", tool:"followup_subagent", name:"followup_subagent",
                     arguments:{task_name:"check"}, state:"running"}]
        }
    }
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("QueueTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *view = qobject_cast<QQuickItem *>(root.get());
    QCOMPARE(view->property("reads").toInt(), 0);
    view->setProperty("expanded", true);
    const auto text = [view](const char *id) {
      const auto *item = visibleItem(view, id);
      return item ? item->property("text").toString() : QString{};
    };
    QTRY_COMPARE(text("executionRow:a"), "Subtask · check");
    QTRY_COMPARE(text("executionState:a"), "Queued");
    view->setProperty("detailId", "a");
    QVERIFY(!visibleItem(view, "followupSubagent:a"));
    view->setProperty("admitted", true);
    QTRY_COMPARE(text("executionState:a"), "Running");
    QCOMPARE(view->property("reads").toInt(), 1);
  }

  void toolTipFollowsContrastWithoutAWindowFrame() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(
        &engine, QUrl::fromLocalFile(QFINDTESTDATA("../ui/ThemedToolTip.qml")));
    std::unique_ptr<QObject> tip(component.create());
    QVERIFY2(tip, qPrintable(component.errorString()));
    tip->setProperty("pathLeaf", "chapter.txt");
    tip->setProperty("text", "C:\\notes\\chapter.txt");
    QCOMPARE(tip->property("directory").toString(), "C:\\notes\\");
    for (const auto *label : {"mychapter.txt", "notes/chapter.txt · 12345678",
                              "Close · chapter.txt"}) {
      tip->setProperty("text", label);
      QVERIFY(tip->property("directory").toString().isEmpty());
    }
    QQmlExpression border(qmlContext(tip.get()), tip.get(),
                          "background.border.width");
    auto preferences = appearance.preferences();
    for (auto *name : {"dark", "hc-dark", "light", "hc-light"}) {
      preferences["theme"] = name;
      QVERIFY(appearance.save(preferences).isEmpty());
      QCOMPARE(border.evaluate().toInt(), appearance.highContrast() ? 1 : 0);
      QVERIFY2(!border.hasError(), qPrintable(border.error().toString()));
      const auto *face = tip->property("background").value<QQuickItem *>();
      QVERIFY(face);
      QCOMPARE(face->property("color").value<QColor>(),
               appearance.chromeColor("ToolTipBase", appearance.themeMode()));
    }
  }

  void compactFacesKeepTheWindowAndProjectTargets() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/WindowControl.qml");
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
Row {
  WindowControl {
    kind: "minimize"
    frame: ({shadowMargin: 10, maximized: false})
    appWindow: ({active: true})
  }
  ActionButton { glyph: "folder"; width: 34; height: 34 }
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("CaptionTest.qml")));
    QQuickWindow window;
    window.resize(150, 90);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *row = qobject_cast<QQuickItem *>(root.get());
    QVERIFY(row && row->childItems().size() == 2);
    row->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *caption = row->childItems().first();
    auto *tool = row->childItems().last();
    QCOMPARE(caption->size(), QSizeF(36, 36));
    auto *content = caption->property("contentItem").value<QQuickItem *>();
    QVERIFY(content && !content->childItems().isEmpty());
    const auto *glyph = content->childItems().first();
    for (auto kind : {"minimize", "maximize", "close"}) {
      caption->setProperty("kind", kind);
      QCOMPARE(glyph->property("name").toString(), QString(kind));
      QCOMPARE(glyph->size(), QSizeF(14, 14));
      auto *background = caption->property("background").value<QQuickItem *>();
      QVERIFY(background);
      QCOMPARE(background->size(), QSizeF(24, 24));
      QCOMPARE(background->property("radius").toReal(), 5.);
    }

    // Painting a smaller face must not shrink the QML pointer target.
    for (auto *button : {caption, tool}) {
      const QSizeF expected(24, 24);
      // The offscreen platform does not always advertise hover support.
      button->setProperty("hoverEnabled", true);
      auto *face = button->property("background").value<QQuickItem *>();
      QVERIFY(face);
      const auto edge = button->mapToScene({2, 2}).toPoint();
      QTest::mouseMove(&window, edge);
      QTRY_VERIFY(button->property("hovered").toBool());
      QCOMPARE(face->size(), expected);
      QCOMPARE(face->mapToItem(button, face->boundingRect().center()),
               button->boundingRect().center());
      auto *body = button->property("contentItem").value<QQuickItem *>();
      QVERIFY(body && !body->childItems().isEmpty());
      const auto *icon = body->childItems().first();
      QCOMPARE(icon->mapToItem(button, icon->boundingRect().center()),
               button->boundingRect().center());
      QTest::mousePress(&window, Qt::LeftButton, {}, edge);
      QVERIFY(button->property("down").toBool());
      QCOMPARE(face->size(), expected);
      QTest::mouseRelease(&window, Qt::LeftButton, {}, {120, 70});
    }
    // A hidden page must not reappear with a red Close under an old pointer.
    QTest::mouseMove(&window, caption->mapToScene({18, 18}).toPoint());
    QTRY_VERIFY(caption->property("hovered").toBool());
    caption->setVisible(false);
    QTest::mouseMove(&window, {120, 70});
    caption->setVisible(true);
    QTRY_VERIFY(!caption->property("hovered").toBool());
    // Toggle state is a neutral face, not a second input focus ring.
    // Keep keyboard focus visible even on an already selected tool.
    QQmlExpression ring(qmlContext(tool), tool, "background.border.width");
    QQmlExpression ink(qmlContext(tool), tool, "background.border.color");
    auto prefs = appearance.preferences();
    const auto *theme =
        engine.singletonInstance<QObject *>("NeverD.Harness", "Theme");
    QVERIFY(theme);
    for (const auto *choice : {"dark", "light", "hc-dark", "hc-light"}) {
      prefs["theme"] = choice;
      QVERIFY(appearance.save(prefs).isEmpty());
      caption->forceActiveFocus(Qt::OtherFocusReason);
      tool->setProperty("checked", false);
      checkButtonInk(tool, theme->property("secondary"));
      tool->forceActiveFocus(Qt::TabFocusReason);
      QTRY_VERIFY(tool->property("visualFocus").toBool());
      checkButtonInk(tool, theme->property("text"));
      tool->setEnabled(false);
      checkButtonInk(tool, theme->property("disabledText"));
      tool->setEnabled(true);
      caption->forceActiveFocus(Qt::OtherFocusReason);
      tool->setProperty("checked", true);
      checkButtonInk(tool, tool->property("foreground"));
      QCOMPARE(ring.evaluate().toInt(), appearance.highContrast() ? 1 : 0);
      const auto *face = tool->property("background").value<QQuickItem *>();
      QVERIFY(face);
      QTRY_VERIFY(face->property("color").value<QColor>().alpha() > 0);
      tool->forceActiveFocus(Qt::TabFocusReason);
      QTRY_COMPARE(ring.evaluate().toInt(), 1);
      const auto outline = ink.evaluate().value<QColor>();
      QVERIFY(!ring.hasError() && !ink.hasError() && outline.alpha() > 0);
      if (!appearance.highContrast()) {
        QCOMPARE(outline.red(), outline.blue());
        QTRY_COMPARE(face->property("color").value<QColor>().red(),
                     face->property("color").value<QColor>().blue());
      }
    }
    tool->setProperty("checked", false);
    // A text command still needs its whole row.
    tool->setWidth(110);
    tool->setProperty("text", "Open folder");
    auto *face = tool->property("background").value<QQuickItem *>();
    QTRY_COMPARE(face->size(), tool->size());
  }

  void fileIconsFollowNamesAndThemes() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/Icon.qml");
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
import NeverD.Harness
Icon {
  property string file
  property string language
  property string document
  name: document ? Theme.objectGlyph(file, document) : Theme.fileGlyph(file, language)
  color: Theme.rowSelectedText
  readonly property string outline: fileIcon ? fileIcon[0] : ""
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("FileIconTest.qml")));
    std::unique_ptr<QObject> icon(component.create());
    QVERIFY2(icon, qPrintable(component.errorString()));

    const struct {
      const char *path;
      const char *name;
    } cases[] = {{"src/main.CPP", "_cpp"},
                 {"src\\lib\\detail.hpp", "_cpp_1"},
                 {"readme.md", "_info"},
                 {"docs/Notes.md", "_markdown"},
                 {"CMakeLists.txt", "_makefile_3"},
                 {".gitignore", "_git"},
                 {"shelf.json", "_json"},
                 {"tsconfig.json", "_tsconfig"},
                 {"app.spec.ts", "_typescript_1"},
                 {"lib.ts", "_typescript"},
                 {"Dockerfile.dev", "_docker"},
                 {"src/main.rs", "_rust"},
                 {"art.svg", "_svg"},
                 {"controls/Chooser.QML", "_qml"},
                 {"docs/names.xsl", "_xml"},
                 {"theme.diff", "_patch"},
                 {"change.PATCH", "_patch"},
                 {"src.py/constructor", "_default"},
                 {"book.__proto__", "_default"},
                 {"plain", "_default"}};
    for (const auto &entry : cases) {
      icon->setProperty("file", entry.path);
      QCOMPARE(icon->property("name").toString(), entry.name);
      QVERIFY2(icon->property("outline").toString().startsWith('M'),
               entry.path);
    }
    // A detected language (for example via a shebang) also identifies
    // a file with no suffix. An explicit name still wins.
    for (const auto &value : syntax::languages()) {
      const auto language = value.toMap();
      const auto id = language.value("id").toString();
      icon->setProperty("file", "run");
      icon->setProperty("language", id);
      const auto glyph = icon->property("name").toString();
      QVERIFY2(glyph != "_default", qPrintable(id));
      QVERIFY2(icon->property("outline").toString().startsWith('M'),
               qPrintable(id));
      icon->setProperty("language", "");
      icon->setProperty("file", "main" + language.value("detail").toString());
      QCOMPARE(icon->property("name").toString(), glyph);
    }
    // An analysis object knows the actual document kind. This does not
    // change the suffix-first policy for unrelated project files.
    const struct {
      const char *path;
      const char *kind;
      const char *glyph;
    } documents[] = {
        {"drop.bin", "lua", "_lua"},       {"data.jar", "java", "_java"},
        {"main.pyc", "python", "_python"}, {"app.js", "web", "_javascript"},
        {"test.dat", "wasm", "_wasm"},     {"sample.dll", "cil", "_asm"}};
    for (const auto &entry : documents) {
      icon->setProperty("file", entry.path);
      icon->setProperty("document", entry.kind);
      QCOMPARE(icon->property("name").toString(), entry.glyph);
      QVERIFY(icon->property("outline").toString().startsWith('M'));
    }
    icon->setProperty("document", "");
    icon->setProperty("language", "python");
    icon->setProperty("file", "main.cpp");
    QCOMPARE(icon->property("name").toString(), "_cpp");
    icon->setProperty("language", "");

    // A selected row still shows the file's ink except in high contrast,
    // where only the shape changes against the system selection.
    auto prefs = appearance.preferences();
    QStringList previous;
    for (const auto *choice : {"dark", "light", "hc-dark", "hc-light"}) {
      prefs["theme"] = choice;
      QVERIFY(appearance.save(prefs).isEmpty());
      QStringList colors, shapes;
      for (const auto *sample :
           {"main.cpp", "reading.py", "NOTES.md", "shelf.json"}) {
        icon->setProperty("file", sample);
        const auto ink = icon->property("paint").value<QColor>();
        QVERIFY(ink.isValid() && ink.alpha() == 255);
        if (appearance.highContrast())
          QCOMPARE(ink, icon->property("color").value<QColor>());
        colors.append(ink.name());
        shapes.append(icon->property("outline").toString());
      }
      QCOMPARE(shapes.removeDuplicates(), 0);
      if (!appearance.highContrast()) {
        QCOMPARE(colors.removeDuplicates(), 0);
        QVERIFY(colors != previous);
        previous = colors;
        const auto ink = [&](const char *file) {
          icon->setProperty("file", file);
          return icon->property("paint").value<QColor>();
        };
        QVERIFY(ink("a.cpp") != ink("a.cs"));
        QVERIFY(ink("b.java") != ink("b.kt"));
      }
    }
  }

  void conversationUsesWorkbenchSurfaces() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    auto *theme =
        engine.singletonInstance<QObject *>("NeverD.Harness", "Theme");
    QVERIFY(theme);
    const auto color = [theme](const char *name) {
      return theme->property(name).value<QColor>();
    };
    auto prefs = appearance.preferences();
    for (const auto *choice :
         {"dark", "light", "hc-dark", "hc-light", "system"}) {
      prefs["theme"] = choice;
      QVERIFY(appearance.save(prefs).isEmpty());
      const int mode = appearance.themeMode();
      if (!appearance.light() && !appearance.highContrast()) {
        QCOMPARE(color("projectBackground"), QColor("#151616"));
        QCOMPARE(color("conversationBackground"), QColor("#171818"));
        // Original palette inputs still determine control and selection ink.
        const auto page = color("content");
        const auto rail = color("navigationSurface");
        QVERIFY(page.red() < appearance.chromeColor("Base", mode).red());
        QVERIFY(rail.red() > page.red());
        QVERIFY(rail.red() < appearance.chromeColor("Window", mode).red());
        QVERIFY(color("rowSelected").red() > rail.red() + 12);
        QVERIFY(color("rowSelectedText").red() > color("text").red());
        QVERIFY(color("text").red() >
                appearance.chromeColor("Text", mode).red());
        QCOMPARE(rail.red(), rail.green());
        QCOMPARE(rail.red(), rail.blue());
      } else {
        QCOMPARE(color("content"), appearance.chromeColor("Base", mode));
        QCOMPARE(color("projectBackground"), color("navigationSurface"));
        QCOMPARE(color("conversationBackground"), color("content"));
        QCOMPARE(color("navigationSurface"),
                 appearance.chromeColor("Window", mode));
        QCOMPARE(color("text"), appearance.chromeColor("Text", mode));
      }
      QCOMPARE(color("raised"), appearance.chromeColor("ChatInput", mode));
      QCOMPARE(color("focusBorder"), appearance.chromeColor("Focus", mode));
      // The workbench accent still belongs to links and selection, not
      // the full-width perimeter of a text field.
      const auto neutral = [](QColor ink) {
        return ink.isValid() && ink.alpha() && ink.red() == ink.green() &&
               ink.red() == ink.blue();
      };
      QVERIFY(neutral(color("fieldActive")));
      // A utility list sits on a sheet, not on the conversation. Its
      // selected file must still stand out from a hovered neighbour.
      const auto paper = color("toolPaper");
      const auto selected = color("toolRowSelected");
      if (appearance.light() || appearance.highContrast()) {
        QCOMPARE(paper, color("content"));
        QCOMPARE(selected, color("rowSelected"));
      } else {
        QVERIFY(neutral(paper) && paper.alpha() == 255);
        QVERIFY(paper.lightness() > color("background").lightness());
        QVERIFY(paper.lightness() < color("fieldActive").lightness());
        const auto hover = color("hover");
        const auto over =
            paper.red() * (1 - hover.alphaF()) + hover.red() * hover.alphaF();
        QVERIFY(neutral(selected) && selected.red() > over);
      }
      // A full-height split must read more quietly than a selected row,
      // regardless of which window surface is behind it.
      const auto line = color("navigationLine");
      if (appearance.highContrast()) {
        QCOMPARE(line, appearance.chromeColor("Separator", mode));
        QCOMPARE(color("sectionLine"), line);
      } else {
        QVERIFY(neutral(line));
        QCOMPARE(line.alpha(), 255);
        const auto rail = color("navigationSurface").lightness();
        const auto selected = color("rowSelected").lightness();
        QVERIFY(line.lightness() > std::min(rail, selected));
        QVERIFY(line.lightness() < std::max(rail, selected));
        QVERIFY(neutral(color("sectionLine")));
        QVERIFY(color("sectionLine").alpha() < color("softLine").alpha());
      }
      // The shared role is already softened in the regular themes.
      QCOMPARE(color("error"), appearance.chromeColor("IconError", mode));
      if (appearance.light() || appearance.highContrast()) {
        QCOMPARE(color("prose"), appearance.themeColor("CodeDefault", mode));
      } else {
        QVERIFY(color("rowSelectedText").lightness() >
                color("prose").lightness());
        QVERIFY(color("prose").lightness() > color("text").lightness());
        QVERIFY(color("navigationText").lightness() >
                color("secondary").lightness());
      }
      const auto fileInk = [theme](const QString &glyph) {
        QVariant result;
        QMetaObject::invokeMethod(theme, "fileInk",
                                  Q_RETURN_ARG(QVariant, result),
                                  Q_ARG(QVariant, glyph));
        return result.value<QColor>();
      };
      QCOMPARE(color("folderInk"), appearance.chromeColor("IconFolder", mode));
      QCOMPARE(fileInk("folder"),
               appearance.chromeColor("RowIconFolder", mode));
      QCOMPARE(fileInk("open"), fileInk("folder"));
      if (appearance.highContrast()) {
        QCOMPARE(fileInk("open"), color("text"));
        QCOMPARE(fileInk("folder"), color("text"));
        QCOMPARE(color("composerActive"), color("raised"));
        QCOMPARE(color("fieldActive"), color("raised"));
        QCOMPARE(color("draftLine"), color("inputLine"));
        QCOMPARE(color("pickerEdge"), color("focusBorder"));
        QCOMPARE(color("pickerRow"), color("rowSelected"));
        continue;
      }
      QVERIFY(fileInk("folder").isValid());
      QVERIFY(fileInk("open") != color("activityInk"));
      QVERIFY(fileInk("folder") != color("folderInk"));
      QVERIFY(fileInk("folder") != color("draftInk"));
      QVERIFY(fileInk("folder") != color("attention"));
      QVERIFY(color("composerActive") != color("composer"));
      QVERIFY(neutral(color("draftLine")));
      // No focus stripe: depth distinguishes the field from its neighbours.
      const int edge = color("draftLine").red();
      for (const auto *role : {"composer", "composerActive"})
        QVERIFY(qAbs(edge - color(role).red()) < 52);
      // A popup must separate from its rail by its paper; no luminous
      // outer rim, and no colored stripe on the active row.
      const QColor popup = color("pickerPaper");
      QVERIFY(popup.isValid() && neutral(popup));
      QVERIFY(popup != color("surface"));
      QVERIFY(color("pickerEdge").lightness() <= popup.lightness());
      QCOMPARE(color("menuSelection"), color("pickerRow"));
      QVERIFY(color("pickerRow") != popup && neutral(color("pickerRow")));
      QCOMPARE(color("fieldLine"), color("fieldPaper"));
      QVERIFY(neutral(color("fieldPaper")));
      QVERIFY(color("fieldPaper") != color("navigationSurface"));
      QVERIFY(color("fieldActive").red() > color("fieldPaper").red());
      // Large fills must not pick up the hue of the activity icon.
      for (const char *role :
           {"composer", "composerActive", "raised", "userBubble", "replyHeader",
            "inlineCode", "tableRule", "primary", "rowSelected"}) {
        const QColor fill = color(role);
        QVERIFY2(fill.isValid() && fill.alpha() == 255, role);
        QVERIFY2(qAbs(fill.blue() - fill.red()) <= 1 &&
                     qAbs(fill.green() - fill.red()) <= 1,
                 role);
      }
    }
  }

  void choiceFitsAfterAFontOrLanguageChange() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    auto prefs = appearance.preferences();
    prefs["language"] = "en";
    prefs["interfacePx"] = 13;
    QVERIFY(appearance.save(prefs).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/ChoiceField.qml");
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
import NeverD.Harness
ChoiceField {
    width: fittingWidth
    font.pointSize: Theme.smallPointSize
    model: [qsTranslate("GitHistoryDialog", "Message"),
            qsTranslate("GitHistoryDialog", "Author")]
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("SizedChoice.qml")));
    QQuickWindow window;
    window.resize(400, 100);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *picker = qobject_cast<QQuickItem *>(root.get());
    QVERIFY(picker);
    picker->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *caption = picker->property("contentItem").value<QQuickItem *>();
    QVERIFY(caption);
    const auto original = picker->width();
    prefs["interfacePx"] = 22;
    QVERIFY(appearance.save(prefs).isEmpty());
    QTRY_VERIFY(picker->width() > original);
    QTRY_VERIFY(!caption->property("truncated").toBool());

    // Same number of choices, different text and advances.
    prefs["language"] = "zh-CN";
    QVERIFY(appearance.save(prefs).isEmpty());
    engine.retranslate();
    QTRY_COMPARE(caption->property("text").toString(), "提交说明");
    QTRY_VERIFY(!caption->property("truncated").toBool());

    // In settings a narrow field can fit its caption but not the padding
    // and check in its popup. The list can use the room beside the field.
    window.resize(400, 260);
    picker->setWidth(96);
    picker->setX(window.width() - picker->width());
    picker->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(&window, Qt::Key_Space);
    auto *popup = picker->property("popup").value<QObject *>();
    QVERIFY(popup);
    QTRY_VERIFY(popup->property("opened").toBool());
    auto *list = popup->property("contentItem").value<QQuickItem *>();
    QVERIFY(list);
    QTRY_VERIFY(list->width() > picker->width());
    const auto x = list->mapToScene({0, 0}).x();
    QVERIFY(x >= 0 && x + list->width() <= window.width());
    auto *row = list->property("currentItem").value<QQuickItem *>();
    QVERIFY(row);
    auto *text = row->property("contentItem").value<QQuickItem *>();
    QVERIFY(text);
    QCOMPARE(text->property("lineCount").toInt(), 1);
    QVERIFY(!text->property("truncated").toBool());
    QTest::keyClick(&window, Qt::Key_Escape);
    QVERIFY(useEnglish(appearance).isEmpty());
  }

  void choiceKeepsHighlightedRowInView() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/ChoiceField.qml");
    QQmlComponent component(&engine, QUrl::fromLocalFile(path));
    QQuickWindow window;
    window.resize(370, 420);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *choice = qobject_cast<QQuickItem *>(root.get());
    QVERIFY(choice);
    choice->setParentItem(window.contentItem());
    choice->setWidth(310);
    QStringList sessions;
    for (int i = 0; i < 67; ++i) {
      const QString title = i % 4 == 2 ? QString("A long chapter ").repeated(6)
                                       : QString("Notes ");
      sessions << title + QString::number(i);
    }
    choice->setProperty("model", sessions);
    choice->setProperty("currentIndex", 61);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    choice->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(&window, Qt::Key_Space);
    auto *popup = choice->property("popup").value<QObject *>();
    QVERIFY(popup);
    QTRY_VERIFY(popup->property("opened").toBool());
    auto *list = popup->property("contentItem").value<QQuickItem *>();
    QVERIFY(list);
    const auto checkRow = [&](int expected) {
      QCoreApplication::processEvents();
      QCOMPARE(choice->property("currentIndex").toInt(), 61);
      QCOMPARE(choice->property("highlightedIndex").toInt(), expected);
      auto *row = list->property("currentItem").value<QQuickItem *>();
      QVERIFY(row);
      QCOMPARE(row->property("index").toInt(), expected);
      const auto y = row->mapToItem(list, QPointF()).y();
      QVERIFY(y >= -1 && y + row->height() <= list->height() + 1);
    };
    checkRow(61);
    for (int i = 0; i < 35; ++i)
      QTest::keyClick(&window, Qt::Key_Up);
    checkRow(26);
    for (int i = 0; i < 40; ++i)
      QTest::keyClick(&window, Qt::Key_Down);
    checkRow(66);

    // Switch from a wheel glide to the keyboard without moving the mouse.
    // Delegates passing underneath the pointer must not retake the cursor.
    const auto point =
        list->mapToScene(list->boundingRect().center()).toPoint();
    QTest::mouseMove(&window, point);
    QTest::mouseMove(&window, point + QPoint(2, 0));
    const auto before = list->property("contentY").toReal();
    QWheelEvent wheel(point, window.mapToGlobal(point), {}, {0, 360},
                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(&window, &wheel);
    QVERIFY(list->property("contentY").toReal() < before);
    const int expected = choice->property("highlightedIndex").toInt() - 1;
    QTest::keyClick(&window, Qt::Key_Up);
    QTRY_VERIFY(!list->property("scrolling").toBool());
    checkRow(expected);
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_VERIFY(!popup->property("visible").toBool());
    QCOMPARE(choice->property("currentIndex").toInt(), expected);
  }

  void memorySourcesStayWithTheirEntry() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine);
    const auto path = QFINDTESTDATA("../ui/MemoryView.qml");
    component.setData(
        R"(
import QtQuick
MemoryView {
    width: 288
    height: 380
    backend: QtObject {
        property string activeId: "here"
        property string selectedObjectId: ""
        property var selectedObject: ({})
        property string memoryStatus: "Ready"
        property bool useMemory: true
        property bool generateMemory: true
        property bool memoryWorking: false
        property bool sharing: false
        property var memory: []
        property var sharedMemory: []
        property var projectMemory: [{
            id: "test", originProjectId: "there", title: "Proof",
            state: "active", automatic: true, category: "procedure",
            text: "First entry. ".repeat(6),
            source: { createdAt: "Today", runId: "last", quote: "Keep <b>literal</b>.",
                      evidence: [{ tool: "document_".repeat(8), address: "0x1000", id: "other" }] }
        }]
    }
})",
        QUrl::fromLocalFile(path).resolved(QUrl("TestMemory.qml")));
    QQuickWindow window;
    window.resize(288, 380);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *view = qobject_cast<QQuickItem *>(root.get());
    QVERIFY(view);
    view->setParentItem(window.contentItem());
    window.show();
    window.requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    const auto find = [&](const char *name) { return visibleItem(view, name); };
    auto *toggle = find("memorySource");
    QVERIFY(toggle && find("memoryTitle"));
    QCOMPARE(find("memoryTitle")->property("text").toString(), "Proof");
    QVERIFY(!find("memoryQuote"));
    toggle->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(&window, Qt::Key_Space);
    QTRY_VERIFY(find("memoryQuote") && find("memoryReference"));
    auto *quote = find("memoryQuote");
    QCOMPARE(quote->property("text").toString(), "Keep <b>literal</b>.");
    auto *link = find("memoryReference");
    QVERIFY(!link->isEnabled());
    QVERIFY(link->property("wrapLabel").toBool());
    const auto bounds = [view](QQuickItem *item) {
      return item->mapRectToItem(view, item->boundingRect());
    };
    QTRY_VERIFY(bounds(link).left() >= 0 &&
                bounds(link).right() <= view->width());
    QTRY_VERIFY(bounds(toggle).top() >= 0 &&
                bounds(quote).bottom() <= view->height());
    QTRY_VERIFY(bounds(link).bottom() <= view->height());
    QVERIFY(waitForFrame(window));
    const QImage frame = window.grabWindow();
    const auto scale = window.devicePixelRatio();
    for (const char *name : {"memoryEdit", "memoryForget"}) {
      auto *action = find(name);
      QVERIFY(action && bounds(action).left() >= 0 &&
              bounds(action).right() <= view->width());
      // An extra software layer can leave a working but empty button at
      // 2x. Sample inside the face, away from the hover edge and focus ring.
      const QRectF face = bounds(action).adjusted(4, 4, -4, -4);
      const QRect box =
          QRectF(face.topLeft() * scale, face.size() * scale).toAlignedRect();
      QVERIFY(frame.rect().contains(box));
      const int fill = qGray(frame.pixel(box.topLeft()));
      int ink = 0;
      for (int y = box.top(); y <= box.bottom(); ++y)
        for (int x = box.left(); x <= box.right(); ++x)
          if (qAbs(qGray(frame.pixel(x, y)) - fill) > 30)
            ++ink;
      QVERIFY2(ink > 5, name);
    }
    QVERIFY(toggle->hasActiveFocus());
    QTest::keyClick(&window, Qt::Key_Space);
    QTRY_VERIFY(!find("memoryQuote") && !find("memoryReference"));
    QVERIFY(toggle->hasActiveFocus());
  }

  void formFocusChangesTheSurfaceNotTheEdges() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine);
    const auto path = QFINDTESTDATA("../ui/Field.qml");
    component.setData(
        R"(
import QtQuick
Column {
    Field { objectName: "name"; width: 240 }
    ChoiceField { objectName: "picker"; width: 240; model: ["One", "Two"] }
    NoteField { objectName: "note"; width: 240; height: 56 }
    Row {
        ActionButton { objectName: "cancel"; compactFace: true; text: "Cancel" }
        ActionButton { objectName: "save"; compactFace: true; primary: true; text: "Save" }
    }
    ActionButton { objectName: "source"; text: "Show source" }
    // Model a tall fallback line even on hosts without the bundled Arabic font.
    ActionButton { objectName: "tall"; compactFace: true; text: "إلغاء"; font.pixelSize: 36 }
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("FormFocus.qml")));
    QQuickWindow window;
    window.resize(280, 260);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *panel = qobject_cast<QQuickItem *>(root.get());
    QVERIFY(panel);
    panel->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto prefs = appearance.preferences();
    for (const auto *mode : {"dark", "light", "hc-dark", "hc-light"}) {
      prefs["theme"] = mode;
      QVERIFY(appearance.save(prefs).isEmpty());
      for (const auto *name : {"name", "picker", "note"}) {
        auto *input = panel->findChild<QQuickItem *>(name);
        QVERIFY(input);
        auto *face = input->property("background").value<QQuickItem *>();
        QVERIFY(face);
        panel->forceActiveFocus();
        QTest::mouseMove(&window, QPoint(260, 110));
        QTRY_VERIFY(!input->property("hovered").toBool());
        const auto edge = [&] {
          return QQmlProperty(face, "border.color").read().value<QColor>();
        };
        const auto paper = [&] {
          return face->property("color").value<QColor>();
        };
        const QColor idle = edge();
        const QColor resting = paper();
        const auto size = face->size();
        input->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY(input->hasActiveFocus());
        QCOMPARE(face->size(), size);
        QCOMPARE(edge() != idle, appearance.highContrast());
        const QColor focus = edge();
        if (!appearance.highContrast())
          QTRY_VERIFY(paper() != resting);
        const auto active = paper();
        QTest::mouseMove(&window, input->mapToScene({20, 12}).toPoint());
        QTRY_VERIFY(input->property("hovered").toBool());
        QCOMPARE(edge(), focus);
        QCOMPARE(paper(), active);
        QCOMPARE(QQmlProperty(face, "border.width").read().toInt(),
                 appearance.highContrast() ? 2 : 1);
        QTRY_VERIFY(evenInputEdges(window, face));
        QTest::mouseMove(&window, QPoint(260, 110));
        panel->forceActiveFocus();
        QTRY_COMPARE(edge(), idle);
        QTRY_COMPARE(paper(), resting);
        input->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_COMPARE(paper(), active);
        QCOMPARE(edge(), focus);
        panel->forceActiveFocus();
      }
      for (const auto *name : {"source", "cancel", "save"}) {
        auto *button = panel->findChild<QQuickItem *>(name);
        QVERIFY(button);
        auto *face = button->property("background").value<QQuickItem *>();
        QVERIFY(face);
        const auto borderWidth = [&] {
          return QQmlProperty(face, "border.width").read().toInt();
        };
        const int idleWidth = appearance.highContrast() ? 1 : 0;
        QCOMPARE(borderWidth(), idleWidth);
        button->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY(button->property("visualFocus").toBool());
        QCOMPARE(borderWidth(), 1);
        const auto ring =
            QQmlProperty(face, "border.color").read().value<QColor>();
        if (appearance.highContrast()) {
          QCOMPARE(ring,
                   appearance.chromeColor("Focus", appearance.themeMode()));
        } else {
          QCOMPARE(ring.alpha(), 255);
          QVERIFY(ring.red() == ring.green() && ring.green() == ring.blue());
          QVERIFY(ring != face->property("color").value<QColor>());
        }
        panel->forceActiveFocus();
        button->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(!button->property("visualFocus").toBool());
        QCOMPARE(borderWidth(), idleWidth);
        panel->forceActiveFocus();
      }
    }
    // A fallback script can have a taller line box than the Latin UI font.
    auto *tall = panel->findChild<QQuickItem *>("tall");
    QVERIFY(tall);
    auto *face = tall->property("background").value<QQuickItem *>();
    QVERIFY(face);
    const auto caption = tall->property("implicitContentHeight").toReal();
    QVERIFY(caption > 0);
    QTRY_VERIFY(face->height() >= caption);
  }

  void welcomeActionsGiveUpKeysBeforeLabels() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    WorkspaceClient workspace(directory.path());
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    QQmlComponent component(
        &engine, QUrl::fromLocalFile(QFINDTESTDATA("../ui/Conversation.qml")));
    QQuickWindow window;
    window.resize(1080, 736);
    std::unique_ptr<QObject> root(component.createWithInitialProperties(
        {{"backend", QVariant::fromValue(&workspace)}, {"previewLabel", ""}}));
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *pane = qobject_cast<QQuickItem *>(root.get());
    QVERIFY(pane);
    pane->setParentItem(window.contentItem());
    pane->setSize(window.size());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *create = visibleItem(pane, "welcomeCreate");
    auto *open = visibleItem(pane, "welcomeOpen");
    QVERIFY(create && open);
    QSignalSpy newProject(pane, SIGNAL(createRequested()));
    QSignalSpy openProject(pane, SIGNAL(openRequested()));
    const auto press = [&](QQuickItem *item) {
      QTest::mouseClick(
          &window, Qt::LeftButton, {},
          item->mapToScene(item->boundingRect().center()).toPoint());
    };
    for (auto *button : {create, open}) {
      auto *hint = visibleItem(button, "welcomeKey");
      QVERIFY(hint);
      QVERIFY(button->width() <= qCeil(button->implicitWidth()));
      const auto *caption =
          button->property("contentItem").value<QQuickItem *>();
      QVERIFY(caption && caption->x() + caption->width() < hint->x());
      QCOMPARE(hint->property("text").toString(),
               workspace.shortcutText(button == create ? "Ctrl+N" : "Ctrl+O"));
      press(button);
    }
    QCOMPARE(newProject.size(), 1);
    QCOMPARE(openProject.size(), 1);
    QCOMPARE(create->y(), open->y());
    const auto textWidth = create->property("bareWidth").toReal() +
                           open->property("bareWidth").toReal();
    // Leave a gap and page margins, but no room for both shortcuts.
    pane->setWidth(textWidth + 64);
    QTRY_VERIFY(!visibleItem(pane, "welcomeKey"));
    QCOMPARE(create->y(), open->y());
    pane->setWidth(200);
    QTRY_VERIFY(!visibleItem(pane, "welcomeKey"));
    QTRY_VERIFY(open->y() >= create->y() + create->height());
    for (auto *button : {create, open})
      QVERIFY(button->width() >= button->implicitWidth());
    pane->setSize(window.size());
    QTRY_VERIFY(visibleItem(pane, "welcomeKey"));
    QTRY_COMPARE(create->y(), open->y());
    captureSheet(window, engine, appearance, "welcome");
    auto prefs = appearance.preferences();
    // A minimum-size desktop, first with the project strip and then
    // with the details pane open. The caption is above the conversation.
    auto *intro = visibleItem(pane, "welcomeIntroduction");
    auto *title = visibleItem(pane, "welcomeTitle");
    auto *note = visibleItem(pane, "welcomeNote");
    QVERIFY(intro && title && note);
    const auto bounds = [](QQuickItem *item) {
      return item->mapRectToScene(item->boundingRect());
    };
    // Switch in place: a missing resource must not leave an empty gap
    // or make the actions move as the palette changes.
    auto *mark = visibleItem(pane, "welcomeMark");
    QVERIFY(mark);
    const auto markSize = mark->size();
    QVERIFY(!markSize.isEmpty());
    for (const QString theme : {"dark", "light", "hc-dark", "hc-light"}) {
      auto changed = prefs;
      changed["theme"] = theme;
      QCOMPARE(appearance.save(changed), QString{});
      QVERIFY(waitForFrame(window));
      QVERIFY(mark->isVisible());
      QCOMPARE(mark->size(), markSize);
      QVERIFY(bounds(mark).bottom() <= bounds(intro).top());
      auto *image = mark->property("item").value<QObject *>();
      QVERIFY(image);
      QCOMPARE(image->property("source").toUrl().fileName(),
               theme.endsWith("light") ? "brand-light.svg" : "brand.svg");
    }
    for (auto language : {"de", "fr", "ru", "zh-CN"}) {
      auto large = prefs;
      large["language"] = language;
      large["interfacePx"] = 28;
      large["conversationPx"] = 28;
      QCOMPARE(appearance.save(large), QString{});
      engine.retranslate();
      for (const auto size : {QSize(548, 444), QSize(340, 280)}) {
        pane->setSize(size);
        QVERIFY(waitForFrame(window));
        QVERIFY(bounds(intro).top() >= 0);
        QVERIFY(bounds(intro).height() > 0);
        QVERIFY(bounds(title).top() >= 0);
        QVERIFY(bounds(intro).bottom() <= bounds(create).top());
        QVERIFY(bounds(open).bottom() <= pane->height());
        if (size.width() == 548)
          QVERIFY(bounds(note).bottom() <= bounds(intro).bottom() + 1);
        else
          QVERIFY(!mark->isVisible());
      }
    }
    pane->setSize(window.size());
    prefs["language"] = "ar";
    prefs["theme"] = "hc-dark";
    QCOMPARE(appearance.save(prefs), QString{});
    engine.retranslate();
    QVERIFY(QQmlProperty(pane, "LayoutMirroring.enabled", qmlContext(pane))
                .write(true));
    QVERIFY(
        QQmlProperty(pane, "LayoutMirroring.childrenInherit", qmlContext(pane))
            .write(true));
    QTRY_VERIFY(create->x() > open->x());
    for (auto *button : {create, open}) {
      auto *hint = visibleItem(button, "welcomeKey");
      const auto *caption =
          button->property("contentItem").value<QQuickItem *>();
      QVERIFY(hint && caption);
      QTRY_VERIFY(hint->x() + hint->width() < caption->x());
    }
    QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
    QTRY_VERIFY(!visibleItem(pane, "welcomeKey"));
    QVERIFY(!mark->isVisible());
    QVERIFY(!mark->property("item").value<QObject *>());
    QVERIFY(create->isVisible() && open->isVisible());
  }

  void conversationActionHierarchy() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine);
    const auto path = QFINDTESTDATA("../ui/ActionButton.qml");
    component.setData(
        R"(
import QtQuick
import NeverD.Harness
Row {
    property color paper: Theme.content
    property color over: Theme.buttonHover
    property color pressed: Theme.pressed
    property color edge: Theme.primaryBorder
    ActionButton { primary: true; text: "Save" }
    ActionButton { primary: true; round: true; glyph: "send" }
    ActionButton { text: "Cancel" }
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("ActionTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *row = qobject_cast<QQuickItem *>(root.get());
    const auto buttons = row->childItems();
    QCOMPARE(buttons.size(), 3);
    const auto face = [](QQuickItem *button) {
      return button->property("background")
          .value<QQuickItem *>()
          ->property("color")
          .value<QColor>();
    };
    auto prefs = appearance.preferences();
    for (const auto *theme : {"dark", "light", "hc-dark", "hc-light"}) {
      prefs["theme"] = theme;
      QVERIFY(appearance.save(prefs).isEmpty());
      auto *save = buttons[0];
      auto *send = buttons[1];
      const QColor paper = row->property("paper").value<QColor>();
      QCOMPARE(face(save), face(send));
      QCOMPARE(save->property("foreground"), send->property("foreground"));
      if (appearance.highContrast()) {
        QVERIFY(row->property("edge").value<QColor>() != paper);
      } else {
        QCOMPARE(save->property("foreground").value<QColor>(), paper);
        QVERIFY(qAbs(face(save).lightness() - paper.lightness()) > 180);
        const auto over = row->property("over").value<QColor>();
        const auto down = row->property("pressed").value<QColor>();
        QTRY_VERIFY(face(buttons[2]).alpha() < over.alpha());
        QVERIFY(over.alpha() < down.alpha());
      }
      send->setProperty("down", true);
      QVERIFY(face(save) != face(send));
      send->setProperty("down", false);
      send->setEnabled(false);
      QVERIFY(face(save) != face(send));
      send->setEnabled(true);
    }
  }

  void findInConversation() { checkFind(FindCheck::Literal); }
  void findWhileSettlingAtEnd() { checkFind(FindCheck::PendingTail); }
  void findBySpeakerAndCase() { checkFind(FindCheck::Filters); }
  void findFromSelectedCode() { checkFind(FindCheck::SelectedCode); }
  void findAndReturnToReading() { checkFind(FindCheck::Return); }
  void findAtEndUsesResizedViewport() { checkFind(FindCheck::Tail); }

private:
  enum class FindCheck {
    Literal,
    Filters,
    SelectedCode,
    Return,
    Tail,
    PendingTail
  };
  static void checkFind(FindCheck check) {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine);
    const auto path = QFINDTESTDATA("../ui/ChatTranscript.qml");
    component.setData(R"(
import QtQuick
import QtQuick.Layouts
ColumnLayout {
    width: 350; height: 360
    property alias position: bar.current
    property alias count: bar.matchCount
    property alias session: bar.sessionKey
    property alias draft: draftInput.text
    property alias streaming: list.streaming
    property string selected: bar.highlight?.body?.selectedText || ""
    property bool pendingTail: false
    Connections {
        target: list
        function onFollowTailChanged() {
            if (!list.followTail && pendingTail) {
                pendingTail = false
                Qt.callLater(list.positionViewAtEnd)
            }
        }
    }
    function start() { bar.open() }
    ChatFindBar {
        id: bar
        transcript: list
        editor: draftInput
        sessionKey: "first"
        Layout.fillWidth: true
    }
    ChatTranscript {
        id: list
        Layout.fillWidth: true
        Layout.fillHeight: true
        cacheBuffer: 0
        property string streaming: "Working"
        messages: [
            {id:"u", role:"user", text:"Find A+B.", status:"saved"},
            {id:"a", role:"assistant", text:"**a+b**\n\n~~~cpp\na+b\n~~~\n\n" + "Long line\n\n".repeat(55), status:"succeeded"},
            {id:"r", role:"assistant", text:streaming, status:"running"}
        ]
    }
    TextInput { id: draftInput; objectName: "draft"; text: "Keep me" }
}
)",
                      QUrl::fromLocalFile(path).resolved(QUrl("FindTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *item = qobject_cast<QQuickItem *>(root.get());
    QQuickWindow window;
    window.resize(350, 360);
    item->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const auto query = [&] { return visibleItem(item, "findInChat"); };
    const auto eval = [item](const QString &exp) {
      return QQmlExpression(qmlContext(item), item, exp).evaluate();
    };
    QVERIFY(!query());
    if (check == FindCheck::Tail) {
      eval("list.cacheBuffer = 20000; list.positionViewAtEnd()");
      QTRY_VERIFY(eval("list.atYEnd && !!list.itemAtIndex(2)").toBool());
      eval("list.itemAtIndex(2).messageBody.forceActiveFocus(); "
           "list.itemAtIndex(2).messageBody.selectAll()");
      QVERIFY(QMetaObject::invokeMethod(item, "start"));
      QTRY_COMPARE(item->property("selected").toString(), "Working");
      // Opening the bar takes a row out of the viewport. The end must
      // still be visible without a floating button over the last reply.
      QTRY_VERIFY(eval("list.height < 320 && list.atYEnd").toBool());
      QVERIFY(!visibleItem(item, "jumpToLatest"));
      QVERIFY(!visibleItem(item, "returnToReading"));
      return;
    }
    if (check == FindCheck::SelectedCode) {
      eval("list.followTail = false; list.positionViewAtBeginning()");
      QTRY_VERIFY(eval("!!list.itemAtIndex(1)").toBool());
      eval(R"(
        const body = list.itemAtIndex(1).messageBody
        const offset = body.getText(0, body.length).lastIndexOf("a+b")
        body.forceActiveFocus()
        body.select(offset, offset + 3)
      )");
      QCOMPARE(window.activeFocusItem()->property("selectedText").toString(),
               "a+b");
      QVERIFY(QMetaObject::invokeMethod(item, "start"));
      QTRY_VERIFY(query() && query()->hasActiveFocus());
      QCOMPARE(query()->property("text").toString(), "a+b");
      QCOMPARE(item->property("position").toInt(), 2);
      QTRY_COMPARE(item->property("selected").toString(), "a+b");
      QVERIFY(!visibleItem(item, "returnToReading"));
      QTest::keyClick(&window, Qt::Key_F3);
      QTRY_COMPARE(item->property("selected").toString(), "A+B");
      QTest::keyClick(&window, Qt::Key_F3, Qt::ShiftModifier);
      QTRY_COMPARE(item->property("selected").toString(), "a+b");
      QCOMPARE(item->property("position").toInt(), 2);
      QTest::keyClick(&window, Qt::Key_Up);
      QCOMPARE(item->property("position").toInt(), 1);
      QTest::keyClick(&window, Qt::Key_Down);
      QCOMPARE(item->property("position").toInt(), 2);
      QTest::keyClick(&window, Qt::Key_Escape);
      // Don't silently turn a selection spanning paragraphs into a
      // single-line query with different text.
      eval("list.itemAtIndex(1).messageBody.forceActiveFocus(); "
           "list.itemAtIndex(1).messageBody.select(0, 12)");
      QVERIFY(QMetaObject::invokeMethod(item, "start"));
      QTRY_VERIFY(query() && query()->hasActiveFocus());
      QVERIFY(query()->property("text").toString().isEmpty());
      QCOMPARE(item->property("draft").toString(), "Keep me");
      return;
    }
    if (check == FindCheck::Return) {
      eval("list.followTail = false; list.positionViewAtBeginning()");
      QTRY_VERIFY(eval("list.itemAtIndex(1)?.height > 1000").toBool());
      eval("list.contentY = list.originY + 680");
      QTRY_COMPARE(eval("list.visibleLine()?.id").toString(), "a");
      const int start = eval("list.visibleLine().start").toInt();
      QVERIFY(start > 100);
      const auto lineY = [&] {
        return eval(QString("list.lineY(list.itemAtIndex(1).messageBody, %1)")
                        .arg(start))
            .toReal();
      };
      const auto before = lineY();
      QVERIFY(QMetaObject::invokeMethod(item, "start"));
      QTRY_VERIFY(query() && query()->hasActiveFocus());
      query()->setProperty("text", "a+b");
      QTRY_COMPARE(item->property("selected").toString(), "A+B");
      QTest::keyClick(&window, Qt::Key_Return);
      QTRY_COMPARE(item->property("selected").toString(), "a+b");
      QTest::keyClick(&window, Qt::Key_Escape);
      auto *back = visibleItem(item, "returnToReading");
      QVERIFY(back && QMetaObject::invokeMethod(back, "click"));
      QTRY_VERIFY(eval("!list.destination && !!list.itemAtIndex(1)").toBool());
      QTRY_VERIFY(qAbs(lineY() - before) < 2);
      QVERIFY(!visibleItem(item, "returnToReading"));
      QCOMPARE(item->property("draft").toString(), "Keep me");
      return;
    }
    if (check == FindCheck::PendingTail) {
      // Complete the last queued follow between positioning the virtualized
      // first row and marking it. The search must not lose the selection.
      eval("list.positionViewAtEnd()");
      QTRY_VERIFY(eval("list.atYEnd && !list.itemAtIndex(0)").toBool());
      item->setProperty("pendingTail", true);
    }
    QVERIFY(QMetaObject::invokeMethod(item, "start"));
    QTRY_VERIFY(query() && query()->hasActiveFocus());
    query()->setProperty("text", "a+b");
    QTRY_COMPARE(item->property("count").toInt(), 3);
    QTRY_COMPARE(item->property("selected").toString(), "A+B");
    if (check == FindCheck::PendingTail) {
      QVERIFY(!item->property("pendingTail").toBool());
      QVERIFY(waitForFrame(window));
      QCOMPARE(item->property("selected").toString(), "A+B");
      QVERIFY(eval("bar.inView(list.itemAtIndex(0).messageBody, 5)").toBool());
      return;
    }
    if (check == FindCheck::Filters) {
      auto *menu = item->findChild<QObject *>("chatFindOptions");
      QVERIFY(menu);
      const auto find = [&](const QString &id) {
        return visibleItem(window.contentItem(), id);
      };
      const auto click = [&](const QString &id) {
        // A menu item is visible a frame before its final position.
        if (id == "findReplies" || id == "findQuestions" ||
            id == "findMatchCase")
          QTRY_VERIFY(menu->property("opened").toBool());
        QVERIFY(waitForFrame(window));
        auto *button = find(id);
        QVERIFY2(button, qPrintable(id));
        const auto center = button->mapToScene(button->boundingRect().center());
        QTest::mouseClick(&window, Qt::LeftButton, {}, center.toPoint());
        QCoreApplication::processEvents();
      };
      // The same literal occurs in a question, prose and fenced code.
      QTest::keyClick(&window, Qt::Key_Down, Qt::AltModifier);
      click("findReplies");
      QTRY_COMPARE(item->property("count").toInt(), 2);
      QTRY_COMPARE(item->property("selected").toString(), "a+b");
      QTRY_VERIFY(query()->hasActiveFocus());
      QTest::keyClick(&window, Qt::Key_Return);
      QTRY_COMPARE(item->property("position").toInt(), 1);
      auto *filter = visibleItem(item, "findOptions");
      QVERIFY(filter);
      QCOMPARE(filter->width(), 28);
      QCOMPARE(filter->property("glyphSize").toInt(), 14);
      click("findOptions");
      click("findMatchCase");
      // Changing options must not move a still-matching code hit.
      QTRY_COMPARE(item->property("position").toInt(), 1);
      item->setProperty("streaming", "A+B a+b");
      QTRY_COMPARE(item->property("count").toInt(), 3);
      QCOMPARE(item->property("position").toInt(), 1);
      click("findOptions");
      click("findQuestions");
      QTRY_COMPARE(item->property("count").toInt(), 0);
      QTRY_VERIFY(item->property("selected").toString().isEmpty());
      click("clearSearch");
      QTRY_VERIFY(query()->hasActiveFocus());
      QVERIFY(query()->property("text").toString().isEmpty());
      query()->setProperty("text", "A+B");
      QTRY_COMPARE(item->property("count").toInt(), 1);
      QTRY_COMPARE(item->property("selected").toString(), "A+B");
      QTest::keyClick(&window, Qt::Key_Escape);
      QTRY_VERIFY(!query());
      QVERIFY(QMetaObject::invokeMethod(item, "start"));
      QTRY_VERIFY(query() && query()->hasActiveFocus());
      query()->setProperty("text", "a+b");
      QTRY_COMPARE(item->property("count").toInt(), 5);
      QCOMPARE(item->property("draft").toString(), "Keep me");
      return;
    }
    QInputMethodEvent preedit("mo", {});
    QCoreApplication::sendEvent(query(), &preedit);
    QVERIFY(query()->property("inputMethodComposing").toBool());
    QTest::keyClick(&window, Qt::Key_G, Qt::ControlModifier);
    QCOMPARE(item->property("position").toInt(), 0);
    QInputMethodEvent finished;
    QCoreApplication::sendEvent(query(), &finished);
    QTest::keyClick(&window, Qt::Key_Return, Qt::ShiftModifier);
    QTRY_COMPARE(item->property("position").toInt(), 2);
    QTRY_COMPARE(item->property("selected").toString(), "a+b");
    QTest::keyClick(&window, Qt::Key_G, Qt::ControlModifier);
    QTRY_COMPARE(item->property("position").toInt(), 0);
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_COMPARE(item->property("position").toInt(), 1);
    item->setProperty("streaming", "More a+b");
    QTRY_COMPARE(item->property("count").toInt(), 4);
    QCOMPARE(item->property("position").toInt(), 1);
    query()->setProperty("text", "**");
    QTRY_COMPARE(item->property("count").toInt(), 0);
    QTest::keyClick(&window, Qt::Key_Escape);
    QTRY_VERIFY(!query());
    QVERIFY(visibleItem(item, "draft")->hasActiveFocus());
    QCOMPARE(item->property("draft").toString(), "Keep me");
    QVERIFY(QMetaObject::invokeMethod(item, "start"));
    QTRY_VERIFY(query() && query()->property("text").toString().isEmpty());
    item->setProperty("session", "second");
    QTRY_VERIFY(!query());
  }

private slots:
  void filterConversationActivity() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine);
    const auto path = QFINDTESTDATA("../ui/ConversationPicker.qml");
    component.setData(
        R"(
import QtQuick
Item {
    width: 480; height: 36
    property string choice: ""
    ConversationPicker {
        id: picker
        backend: ({ activeId: "a", activeProject: {sessionId:""} })
        onChosen: entry => choice = entry.projectId
    }
    function pending() {
        picker.browse([
            {projectId:"a", sessionId:"", project:"Book", title:"Chapter", status:"running"},
            {projectId:"b", sessionId:"", project:"Notes", title:"Chapter", status:"waiting"}
        ], "", "waiting")
    }
    function browse() {
        picker.browse([
            {projectId:"a", sessionId:"", project:"Book", title:"Chapter", status:"running"},
            {projectId:"b", sessionId:"", project:"Notes", title:"Chapter", status:"waiting", pinned:true, hasDraft:true},
            {projectId:"c", sessionId:"", project:"Book", title:"Index", status:"running"}
        ], "chapt")
    }
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("ActivityTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    QQuickWindow window;
    window.resize(480, 480);
    qobject_cast<QQuickItem *>(root.get())->setParentItem(window.contentItem());
    window.show();
    window.requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    QVERIFY(QMetaObject::invokeMethod(root.get(), "browse"));
    const auto find = [&](const char *id) {
      return visibleItem(window.contentItem(), id);
    };
    QTRY_VERIFY(find("chatSwitchQuery") &&
                find("chatSwitchQuery")->hasActiveFocus());
    auto *input = find("chatSwitchQuery");
    auto *rows = find("chatSwitchRows");
    QVERIFY(rows);
    QTRY_COMPARE(rows->property("count").toInt(), 2);
    auto *drafts = find("chatFilter:drafts");
    QVERIFY(drafts);
    QTest::mouseClick(
        &window, Qt::LeftButton, {},
        drafts->mapToScene(drafts->boundingRect().center()).toPoint());
    QTRY_COMPARE(rows->property("count").toInt(), 1);
    QVERIFY(input->hasActiveFocus());
    auto *running = find("chatFilter:running");
    QVERIFY(running);
    QTest::mouseClick(
        &window, Qt::LeftButton, {},
        running->mapToScene(running->boundingRect().center()).toPoint());
    QTRY_COMPARE(rows->property("count").toInt(), 1);
    QVERIFY(input->hasActiveFocus());
    QTest::keyClick(&window, Qt::Key_Tab);
    QTRY_VERIFY(find("chatFilter:waiting") &&
                find("chatFilter:waiting")->property("checked").toBool());
    QCOMPARE(input->property("text").toString(), "chapt");
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_COMPARE(root->property("choice").toString(), "b");
    QTRY_VERIFY(!find("chatSwitchQuery"));
    root->setProperty("choice", "");
    QVERIFY(QMetaObject::invokeMethod(root.get(), "pending"));
    QTRY_VERIFY(find("chatFilter:waiting") &&
                find("chatFilter:waiting")->property("checked").toBool());
    QCOMPARE(find("chatSwitchRows")->property("count").toInt(), 1);
    QCOMPARE(root->property("choice").toString(), "");
    QTest::keyClick(&window, Qt::Key_Escape);
    QTRY_VERIFY(!find("chatSwitchQuery"));
    QCOMPARE(root->property("choice").toString(), "");
    QVERIFY(QMetaObject::invokeMethod(root.get(), "browse"));
    QTRY_VERIFY(find("chatFilter:all") &&
                find("chatFilter:all")->property("checked").toBool());
    QCOMPARE(find("chatSwitchRows")->property("count").toInt(), 2);
  }

  void replyReadingTools() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine);
    const auto path = QFINDTESTDATA("../ui/ChatTranscript.qml");
    component.setData(
        R"(
import QtQuick
import NeverD.Harness
ChatTranscript {
    id: list
    width: 480; height: 420
    property color neutral: Theme.secondary
    property string attached: ""
    property string visited: ""
    property string draft: ""
    onReuseRequested: prompt => draft = prompt
    property int reads: 0
    backend: QtObject {
        property bool running: false
        property bool reviewBusy: false
        property string toolAccess: "full"
        property var activeProject: ({sessionId: "main"})
        function attachPassage(text, title, side, id, start) { list.attached = id + ":" + start + ":" + text }
        function passageThread(request) { return {} }
        function researchPlan(side) {
            return {steps: [{title: "Rounding", evidence_ids: ["example"]}],
                    questions: ["Which units?"]}
        }
        function openTextLink(link) { list.visited = link }
        function execution(id) {
            list.reads++
            let rows = []
            for (let i = 0; i < 9; ++i)
                rows.push({id: "r" + i, name: "tool", state: i === 1 ? "failed" : "succeeded",
                    elapsedMs: i * 100, arguments: {query:"item " + i}, extra:"internal",
                    result: i === 1 ? {error:"Not found"} : {truncated:true, preview:"OK"}})
            rows[7].taskName = "batch_check"
            rows[7].taskSessionId = "main"
            rows[7].name = "spawn_subagent"
            return rows
        }
    }
    messages: [{id:"a", runId:"run", role:"assistant", status:"succeeded",
        turnUsage:{hasExecution:true, executionRows:9, failedTools:1},
        text:"# First\n\n" + "Some text.\n\n".repeat(25) +
             "## Code sample\n\n```js\nlet a = 1;\nlet b = 2;\n```\n\n" +
             "More text.\n\n".repeat(30) + "## Final\n\nDone [1](nd-evidence:/" + "/example)."}]
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("ReplyTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *list = qobject_cast<QQuickItem *>(root.get());
    QQuickWindow window;
    window.resize(480, 420);
    list->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const auto eval = [list](const QString &exp) {
      return QQmlExpression(qmlContext(list), list, exp).evaluate();
    };
    const auto find = [&](const char *id) { return visibleItem(list, id); };
    const auto click = [&](const char *id) {
      // The delegate exists before the layouts have moved the target.
      QVERIFY(waitForFrame(window));
      auto *button = find(id);
      QVERIFY(button);
      // The execution delegate can precede the transcript's follow timer.
      const auto center = [&] {
        return button->mapToScene(button->boundingRect().center()).toPoint();
      };
      QTRY_VERIFY2(window.contentItem()->contains(center()), id);
      QTest::mouseClick(&window, Qt::LeftButton, {}, center());
    };
    QTRY_VERIFY(eval("count === 1 && atYEnd").toBool() && find("replyOutline"));
    QTRY_VERIFY(find("executionToggle"));
    // A recovered tool failure does not turn the disclosure into an alarm.
    QCOMPARE(find("executionToggle")->property("glyphColor"),
             list->property("neutral"));
    QCOMPARE(find("executionToggle")->property("text").toString(),
             "Execution · 9");
    QCOMPARE(list->property("reads").toInt(), 0);
    click("executionToggle");
    QTRY_VERIFY(find("executionRow:r1") && find("executionRow:r8"));
    QVERIFY(!find("executionRow:r0"));
    QCOMPARE(list->property("reads").toInt(), 1);
    click("executionRow:r7");
    QTRY_VERIFY(find("followupSubagent:r7"));
    QCOMPARE(list->property("draft").toString(), "");
    click("followupSubagent:r7");
    const auto draft = list->property("draft").toString();
    QVERIFY(draft.contains("followup_subagent"));
    QVERIFY(draft.contains("batch_check"));
    QVERIFY(!draft.contains("object_id"));
    QVERIFY(!draft.contains("item 7"));
    eval("backend.activeProject = ({sessionId:'other'})");
    QTRY_VERIFY(!find("followupSubagent:r7"));
    click("executionRow:r7");
    // Copy exactly one displayed call or the failed subset, not other
    // history, non-public fields or a second synchronous read.
    const auto copied = [] {
      return QJsonDocument::fromJson(
                 QGuiApplication::clipboard()->text().toUtf8())
          .toVariant();
    };
    if (hasIsolatedClipboard()) {
      click("copyExecution:r8");
      const auto single = copied().toMap();
      QCOMPARE(single["arguments"].toMap()["query"].toString(), "item 8");
      QVERIFY(single["result"].toMap()["truncated"].toBool());
      QCOMPARE(single["elapsedMs"].toInt(), 800);
      QVERIFY(!single.contains("extra"));
    }
    QVERIFY(!find("executionReason:r1"));
    click("failedExecutions");
    QTRY_VERIFY(find("executionRow:r1") && !find("executionRow:r8"));
    QTRY_VERIFY(find("executionReason:r1"));
    QCOMPARE(find("executionReason:r1")->property("text").toString(),
             "Not found");
    if (hasIsolatedClipboard()) {
      click("copyFailedExecutions");
      const auto failures = copied().toList();
      QCOMPARE(failures.size(), 1);
      QCOMPARE(failures.first().toMap()["state"].toString(), "failed");
      QCOMPARE(failures.first().toMap()["result"].toMap()["error"].toString(),
               "Not found");
    }
    click("failedExecutions");
    QTRY_VERIFY(find("executionRow:r8"));
    click("executionRange");
    QTRY_VERIFY(find("executionRow:r0"));
    click("executionRow:r1");
    QTRY_VERIFY(find("executionDetail:r1"));
    click("executionToggle");
    QTRY_VERIFY(!find("executionRow:r1"));
    QCOMPARE(list->property("reads").toInt(), 1);
    // From a collapsed log, the failure count is a direct shortcut. It
    // does not need to load the whole transcript a second time to filter.
    QTRY_VERIFY(eval("atYEnd").toBool() && find("openFailedExecutions"));
    click("openFailedExecutions");
    QTRY_VERIFY(find("executionReason:r1") && !find("executionRow:r8"));
    QCOMPARE(list->property("reads").toInt(), 2);
    click("executionToggle");
    QTRY_VERIFY(!find("executionRow:r1") && eval("atYEnd").toBool());

    click("replyOutline");
    QTRY_VERIFY(window.activeFocusItem() &&
                window.activeFocusItem()->objectName() == "replyOutlineSearch");
    QTest::keyClick(&window, Qt::Key_J);
    QTest::keyClick(&window, Qt::Key_S);
    // Collapsing the execution log hides its rows before the next layout
    // updates the scroll extent. Measure the departure at the actual jump.
    QTRY_VERIFY(eval("atYEnd").toBool());
    const auto departure = list->property("contentY").toReal();
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_VERIFY(find("returnToReading") && !eval("atYEnd").toBool());
    QTRY_VERIFY(find("quoteCodeButton"));
    const auto pos =
        eval("itemAtIndex(0).messageBody.panelData[0].position").toInt();
    QVERIFY(pos > 0);
    eval("itemAtIndex(0).messageBody.select(0, 5)");
    click("quoteCodeButton");
    QTRY_COMPARE(list->property("attached").toString(),
                 QString("a:%1:let a = 1;\nlet b = 2;").arg(pos));
    QCOMPARE(eval("itemAtIndex(0).messageBody.selectedText").toString(),
             "First");
    click("returnToReading");
    QTRY_VERIFY(!find("returnToReading"));
    QTRY_VERIFY(qAbs(list->property("contentY").toReal() - departure) < 1);

    // The live UI docks navigation outside the clipped reading area.
    // The empty host must be able to grow when the first button appears.
    QQuickItem dock(window.contentItem());
    dock.setY(380);
    dock.setHeight(36);
    list->setHeight(370);
    list->setProperty("navigationDock", QVariant::fromValue(&dock));
    QTRY_VERIFY(visibleItem(&dock, "replyOutline"));
    QTRY_VERIFY(list->property("navigationWidth").toReal() > 0);
    dock.setWidth(list->property("navigationWidth").toReal());
    const auto *outline = visibleItem(&dock, "replyOutline");
    QTRY_VERIFY(outline->mapToScene(QPointF()).y() >= list->height());
    QVERIFY(!find("replyOutline"));
    // Evidence is searchable by its surrounding prose and follows the
    // original rendered link rather than guessing from the label.
    auto *map = visibleItem(&dock, "conversationMap");
    QVERIFY(map);
    QVERIFY(QMetaObject::invokeMethod(map, "click"));
    QTRY_VERIFY(window.activeFocusItem() &&
                window.activeFocusItem()->objectName() ==
                    "conversationMapSearch");
    window.activeFocusItem()->setProperty("text", "done example rounding");
    auto *rows = visibleItem(window.contentItem(), "conversationMapRows");
    QVERIFY(rows);
    QTRY_COMPARE(rows->property("count").toInt(), 1);
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_COMPARE(list->property("visited").toString(), "nd-evidence://example");
    QTRY_COMPARE(eval("itemAtIndex(0).messageBody.selectedText").toString(),
                 "1");
    list->setProperty("navigationDock",
                      QVariant::fromValue<QQuickItem *>(nullptr));
  }

  void actionsForSelectedText() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine);
    const auto path = QFINDTESTDATA("../ui/ChatTranscript.qml");
    component.setData(
        R"(
import QtQuick
ChatTranscript {
    id: list
    width: 480; height: 280
    property string attached: ""
    property string followUp: ""
    backend: QtObject {
        property bool running: false
        property bool reviewBusy: false
        function attachPassage(text, title, side, id, start) { list.attached = (side ? "side:" : "main:") + id + ":" + start + ":" + text }
        function createSideChatFromSelection(text) { list.followUp = text }
    }
    messages: [
        {id:"a", role:"assistant", text:"First **passage** here.\n\nSecond line.", status:"succeeded"},
        {id:"b", role:"assistant", text:"More text.\n\n".repeat(30), status:"succeeded"}
    ]
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("SelectionTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *list = qobject_cast<QQuickItem *>(root.get());
    QQuickWindow window;
    window.resize(480, 280);
    list->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const auto eval = [list](const QString &exp) {
      return QQmlExpression(qmlContext(list), list, exp).evaluate();
    };
    QTRY_VERIFY(eval("count == 2 && atYEnd").toBool());
    eval("jumpToPrompt('a')");
    QTRY_VERIFY(eval("atYBeginning").toBool());
    auto *body = eval("itemAtIndex(0).messageBody").value<QQuickItem *>();
    QVERIFY(body);
    const auto find = [&](const char *id) { return visibleItem(list, id); };
    // Find also selects a passage. It must not spawn the pointer actions.
    body->forceActiveFocus();
    eval("itemAtIndex(0).messageBody.select(0, 5)");
    QCOMPARE(body->property("selectedText").toString(), "First");
    QVERIFY(!find("selectionActions"));
    const auto start = textPoint(body, 6);
    const auto end = textPoint(body, 13);
    QVERIFY(end.x() > start.x());
    const auto drag = [&](QPoint from, QPoint to) {
      QTest::mousePress(&window, Qt::LeftButton, {}, from);
      QTest::mouseMove(&window, (from + to) / 2);
      QTest::mouseMove(&window, to);
      QVERIFY(!find("selectionActions"));
      QTest::mouseRelease(&window, Qt::LeftButton, {}, to);
    };
    drag(start, end);
    QTRY_COMPARE(body->property("selectedText").toString(), "passage");
    QTRY_VERIFY(find("copySelected") && find("askSelected"));
    QCOMPARE(find("copySelected")->width(), 28);
    QCOMPARE(find("askSelected")->property("glyphSize").toInt(), 14);
    QVERIFY(find("askSelected")->property("glyphColor").value<QColor>() !=
            find("copySelected")->property("glyphColor").value<QColor>());
    auto *bar = find("selectionActions");
    QTRY_VERIFY(bar->width() > 0);
    QVERIFY(bar->x() >= 0 && bar->x() + bar->width() <= list->width());
    QVERIFY(bar->y() > start.y() && bar->y() + bar->height() <= list->height());
    const auto click = [&](const char *id) {
      auto *button = find(id);
      QVERIFY(button);
      QTest::mouseClick(
          &window, Qt::LeftButton, {},
          button->mapToScene(button->boundingRect().center()).toPoint());
    };
    if (hasIsolatedClipboard()) {
      click("copySelected");
      QTRY_COMPARE(QGuiApplication::clipboard()->text(), "passage");
    }
    QVERIFY(body->hasActiveFocus());
    QTest::keyClick(&window, Qt::Key_Escape);
    QTRY_VERIFY(!bar->isVisible());
    QCOMPARE(body->property("selectedText").toString(), "passage");
    drag(end, start);
    QTRY_VERIFY(bar->isVisible());
    click("askSelected");
    QTRY_COMPARE(list->property("followUp").toString(), "passage");
    QVERIFY(list->property("attached").toString().isEmpty());

    drag(start, end);
    QTRY_VERIFY(bar->isVisible());
    QTest::keyClick(&window, Qt::Key_Tab);
    QTRY_VERIFY(find("quoteSelected") &&
                find("quoteSelected")->hasActiveFocus());
    QTest::keyClick(&window, Qt::Key_Space);
    QTRY_COMPARE(list->property("attached").toString(), "main:a:6:passage");
    QVERIFY(!bar->isVisible());
    list->setProperty("sideContext", true);
    list->setWidth(224);
    QTRY_VERIFY(eval("atYBeginning").toBool());
    drag(start, end);
    QTRY_VERIFY(find("quoteSelected"));
    QVERIFY(!find("askSelected"));
    QTRY_VERIFY(bar->x() >= 0 && bar->x() + bar->width() <= list->width());
    click("quoteSelected");
    QTRY_COMPARE(list->property("attached").toString(), "side:a:6:passage");
    drag(start, end);
    QTRY_VERIFY(bar->isVisible());
    eval("contentY += 20");
    QTRY_VERIFY(!bar->isVisible());
  }

  void quotedPassageAndReadingReturn() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    const auto path = QFINDTESTDATA("../ui/ChatTranscript.qml");
    QQmlComponent component(&engine, QUrl::fromLocalFile(path));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *list = qobject_cast<QQuickItem *>(root.get());
    QQuickWindow window;
    window.resize(440, 240);
    list->setSize(window.size());
    list->setProperty("cacheBuffer", 1200);
    list->setParentItem(window.contentItem());
    QVariantList messages;
    for (int i = 0; i < 32; ++i)
      messages.append(QVariantMap{
          {"id", QString::number(i)},
          {"role", "assistant"},
          {"text", "Same **word** and same word.\n\n" +
                       QString("Long response, several lines of text.\n\n")
                           .repeated(10)}});
    list->setProperty("messages", messages);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const auto eval = [&](const QString &expr) {
      return QQmlExpression(qmlContext(list), list, expr).evaluate();
    };
    QTRY_VERIFY(
        eval("atYEnd && count == 32 && itemAtIndex(31)?.height > height + 105")
            .toBool());
    QTRY_VERIFY(!eval("!!itemAtIndex(0)").toBool());
    eval("followTail = false; contentY -= 105");
    QTRY_VERIFY(eval("!atYEnd").toBool());
    // Anchor by a line in the last reply, not by the list's estimated height.
    const auto line =
        QStringLiteral("itemAtIndex(31).messageBody.mapToItem(null, 0, 0).y");
    const auto before = eval(line).toReal();
    const QString quote =
        QStringLiteral("goToPassage({kind:'selection',text:'word',passage:{"
                       "messageId:'0',start:19}})");
    QVERIFY(eval(quote).toBool());
    QTRY_COMPARE(eval("itemAtIndex(0)?.messageBody.selectionStart").toInt(),
                 19);
    QCOMPARE(eval("itemAtIndex(0).messageBody.selectedText").toString(),
             "word");
    QVERIFY(!visibleItem(list, "selectionActions"));
    QTRY_VERIFY(visibleItem(list, "returnToReading"));
    eval("returnToReading()");
    QTRY_VERIFY(eval("!!itemAtIndex(31)").toBool());
    QTRY_VERIFY(qAbs(eval(line).toReal() - before) < 2);
    QVERIFY(!visibleItem(list, "returnToReading"));
    // A stale quote must not jump to the other occurrence or to another turn.
    QVERIFY(
        !eval("goToPassage({text:'word', passage:{messageId:'0', start:6}})")
             .toBool());
    QVERIFY(
        !eval("goToPassage({text:'word', passage:{messageId:'gone', start:5}})")
             .toBool());
    QVERIFY(qAbs(eval(line).toReal() - before) < 2);
    QVERIFY(eval(quote).toBool());
    QTRY_VERIFY(visibleItem(list, "returnToReading"));
    list->setProperty("sessionKey", "another");
    QVERIFY(!visibleItem(list, "returnToReading"));

    // Sent chips are read-only. A changed source opens the saved quote;
    // a valid one selects the exact rendered range, not the Markdown.
    const QVariantMap anchor{{"messageId", "answer"}, {"start", 5}};
    const QVariantMap saved{{"kind", "selection"},
                            {"title", "Passage"},
                            {"text", "word"},
                            {"passage", anchor}};
    auto stale = saved;
    stale["text"] = "lost";
    const QVariantMap user{{"id", "reply"},
                           {"role", "user"},
                           {"text", "Question"},
                           {"context", QVariantList{stale, saved}}};
    list->setProperty("messages",
                      QVariantList{QVariantMap{{"id", "answer"},
                                               {"role", "assistant"},
                                               {"text", "Same **word**."}},
                                   user});
    QTRY_VERIFY(visibleItem(list, "quotedPassage:1"));
    QVERIFY(!visibleItem(list, "removeReference:0"));
    QVERIFY(QMetaObject::invokeMethod(visibleItem(list, "quotedPassage:0"),
                                      "click"));
    QTRY_VERIFY(visibleItem(window.contentItem(), "referenceText"));
    QCOMPARE(visibleItem(window.contentItem(), "referenceText")
                 ->property("text")
                 .toString(),
             "lost");
    QTest::keyClick(&window, Qt::Key_Escape);
    QTRY_VERIFY(!visibleItem(window.contentItem(), "referenceText"));
    auto *quoteButton = visibleItem(list, "quotedPassage:1");
    QVERIFY(quoteButton);
    quoteButton->forceActiveFocus();
    QTest::keyClick(&window, Qt::Key_F10, Qt::ShiftModifier);
    QTRY_VERIFY(visibleItem(window.contentItem(), "referenceText"));
    QCOMPARE(visibleItem(window.contentItem(), "referenceText")
                 ->property("text")
                 .toString(),
             "word");
    QTest::keyClick(&window, Qt::Key_Escape);
    QTRY_VERIFY(!visibleItem(window.contentItem(), "referenceText"));
    QVERIFY(QMetaObject::invokeMethod(quoteButton, "click"));
    QTRY_COMPARE(eval("itemAtIndex(0)?.messageBody.selectedText").toString(),
                 "word");
    QTRY_VERIFY(
        eval("itemAtIndex(0).messageBody.selectedText === ''").toBool());
    // Rendered ranges tolerate an inserted paragraph, not a new version.
    eval("messages = [{id:'v',role:'assistant',replyVersion:2,"
         "text:'Now **word**.'}]");
    QTRY_VERIFY(eval("itemAtIndex(0)?.entry.id === 'v'").toBool());
    const auto passage = eval("itemAtIndex(0).messageBody.documentModel."
                              "selectPassage('v', 2, 4, 'word')");
    engine.rootContext()->setContextProperty("testPassage", passage);
    eval("messages = [{id:'v',role:'assistant',replyVersion:2,"
         "text:'Introduction.\\n\\nNow **word**.'}]");
    QTRY_VERIFY(eval("itemAtIndex(0).messageBody.length > 20").toBool());
    QVERIFY(!eval("goToPassage({text:'word', passage:Object.assign({}, "
                  "testPassage, {version:1})})")
                 .toBool());
    QVERIFY(eval("goToPassage({text:'word', passage:testPassage})").toBool());
    QTRY_VERIFY(eval("itemAtIndex(0).messageBody.selectionStart > 4 && "
                     "itemAtIndex(0).messageBody.selectedText === 'word'")
                    .toBool());
  }

  void referencePreviewKeepsOriginalText() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    const auto path = QFINDTESTDATA("../ui/ContextChips.qml");
    QQmlComponent component(&engine, QUrl::fromLocalFile(path));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *chips = qobject_cast<QQuickItem *>(root.get());
    QQuickWindow window;
    window.resize(480, 380);
    chips->setWidth(225);
    chips->setParentItem(window.contentItem());
    const auto find = [&](const char *id) {
      return visibleItem(window.contentItem(), id);
    };
    const QString excerpt = "<b>text</b>   remains\n   literal";
    const QVariantMap first{
        {"kind", "selection"}, {"title", "Passage"}, {"text", excerpt}};
    const QVariantMap second{
        {"kind", "selection"}, {"title", "Passage"}, {"text", "Other line"}};
    chips->setProperty("references",
                       QVariantList{first, second, first, second});
    QSignalSpy removed(chips, SIGNAL(removeRequested(int)));
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QTRY_VERIFY(find("reference:0") && find("reference:1"));
    QTRY_VERIFY(chips->height() > 0 &&
                chips->property("contentHeight").toReal() > chips->height());
    QCOMPARE(find("reference:0")->property("text").toString(),
             "<b>text</b> remains literal");
    QCOMPARE(find("reference:1")->property("text").toString(), "Other line");
    QVERIFY(QMetaObject::invokeMethod(find("reference:0"), "click"));
    QTRY_VERIFY(find("referenceText") && find("referenceJson"));
    QCOMPARE(find("referenceText")->property("text").toString(), excerpt);
    QVERIFY(QMetaObject::invokeMethod(find("referenceJson"), "click"));
    QTRY_COMPARE(
        QJsonDocument::fromJson(
            find("referenceText")->property("text").toString().toUtf8())
            .toVariant()
            .toMap(),
        first);
    QTest::keyClick(&window, Qt::Key_Escape);
    QTRY_VERIFY(!find("referenceText"));
    QVERIFY(removed.isEmpty());
    QVERIFY(QMetaObject::invokeMethod(find("removeReference:1"), "click"));
    QCOMPARE(removed.size(), 1);
    QCOMPARE(removed[0][0].toInt(), 1);
  }

  void conversationPreviewsFitAtLargeType_data() {
    QTest::addColumn<bool>("compact");
    QTest::newRow("rewind") << false;
    QTest::newRow("compact") << true;
  }

  void conversationPreviewsFitAtLargeType() {
    QFETCH(bool, compact);
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    auto prefs = appearance.preferences();
    prefs["language"] = "de";
    prefs["interfacePx"] = appearance.sizes().last();
    QCOMPARE(appearance.save(prefs), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    // Main.qml's minimum window and the largest size offered in Appearance.
    // A retained question enables the passage controls without a model call.
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
import QtQuick.Controls.Basic
ApplicationWindow {
    width: 800; height: 560
    font: appearance.interfaceFont
    function preview(compact) {
        if (compact) input.showCompaction()
        else thread.previewBranch("q", true)
    }
    ChatTranscript {
        id: thread
        width: parent.width; height: parent.height - input.height
        readonly property string question: "Was ist in dieser Version anders? ".repeat(12)
        messages: [{id:"q",role:"user",status:"saved",text:question}]
        backend: QtObject {
            property bool running: false
            property bool reviewBusy: false
            property var progress: []
            property var contextUsage: ({tokens:12500, trigger:16000, backgroundSummary:"failed"})
            function previewBranch(id, side) {
                return {revision:"saved", canRewind:true, kept:1, later:2, excerpt:thread.question}
            }
            function previewNextContext(side) {
                return {revision:"saved", session:"main", focusLimit:100,
                    sources:[{id:"q",role:"user",number:1,kind:"full",pinKey:"turn",excerpt:thread.question}]}
            }
            function compactSelected() { return false }
            function setContextProtection() { return false }
        }
    }
    ChatComposer {
        id: input
        anchors.bottom: parent.bottom
        width: parent.width; height: 80
        transcript: thread
        contextUsage: thread.backend.contextUsage
    }
}
)",
        QUrl::fromLocalFile(QFINDTESTDATA("../ui/ChatComposer.qml"))
            .resolved(QUrl("ConversationPreviewTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window);
    window->show();
    QVERIFY(QTest::qWaitForWindowExposed(window));
    auto *sheet = window->findChild<QObject *>(
        compact ? "compactConversationDialog" : "branchPreview");
    QVERIFY(sheet);
    QVERIFY(
        QMetaObject::invokeMethod(window, "preview", Q_ARG(QVariant, compact)));
    QTRY_VERIFY(sheet->property("opened").toBool());
    QVERIFY(waitForFrame(*window));
    const QRectF bounds(
        sheet->property("x").toReal(), sheet->property("y").toReal(),
        sheet->property("width").toReal(), sheet->property("height").toReal());
    // The popup itself can fit while Qt leaves its action below the window.
    QQuickItem *accept = nullptr;
    for (auto *item : sheet->findChildren<QQuickItem *>()) {
      if (item->isVisible() && item->property("primary").toBool()) {
        QVERIFY(!accept);
        accept = item;
      }
    }
    QVERIFY(accept);
    const auto button = accept->mapRectToScene(accept->boundingRect());
    QVERIFY2(bounds.contains(button),
             qPrintable(QString("Action bottom: %1, sheet bottom: %2")
                            .arg(button.bottom())
                            .arg(bounds.bottom())));
    const auto *theme =
        engine.singletonInstance<QObject *>("NeverD.Harness", "Theme");
    QVERIFY(theme);
    const auto gap = theme->property("spaceSmall").toReal();
    const QRectF host(QPointF(), window->size());
    QVERIFY2(host.adjusted(gap, gap, -gap, -gap).contains(bounds),
             qPrintable(QString("Sheet: %1 x %2")
                            .arg(bounds.width())
                            .arg(bounds.height())));
    if (compact) {
      auto *field = visibleItem(window->contentItem(), "compactFocus");
      auto *source = visibleItem(window->contentItem(), "compactSource");
      auto *preview = visibleItem(window->contentItem(), "compactPassageView");
      auto *passage = visibleItem(window->contentItem(), "compactPassage");
      auto *keep = visibleItem(window->contentItem(), "keepPassage");
      auto *bar = visibleItem(window->contentItem(), "formScrollBar");
      QVERIFY(field && source && preview && passage && keep && bar);
      // The selectable viewport should end between lines, not mid-glyph.
      const auto lines = passage->property("lineCount").toInt();
      QVERIFY(lines > 2);
      const auto line = passage->property("contentHeight").toReal() / lines;
      const auto room = preview->height() -
                        passage->property("topPadding").toReal() -
                        passage->property("bottomPadding").toReal();
      QVERIFY(line > 0 && room >= 2 * line &&
              qAbs(room - qRound(room / line) * line) <= 1);
      // Measure against the choice above the passage, so scrolling the
      // surrounding form doesn't count as moving inside the message.
      const auto passageTop = [&] {
        return passage->mapToItem(source, QPointF()).y();
      };
      const auto top = passageTop();
      passage->forceActiveFocus(Qt::TabFocusReason);
      QVERIFY(QMetaObject::invokeMethod(passage, "select", Q_ARG(int, 0),
                                        Q_ARG(int, 9)));
      QTest::keyClick(window, Qt::Key_Tab);
      QTRY_VERIFY(keep->hasActiveFocus());
      QTRY_VERIFY(keep->mapToItem(bar, QPointF()).y() >= -1 &&
                  keep->mapToItem(bar, QPointF()).y() + keep->height() <=
                      bar->height() + 1);
      QCOMPARE(accept->mapRectToScene(accept->boundingRect()), button);
      const auto point = passage->mapToScene({24, 24}).toPoint();
      QWheelEvent scroll(point, window->mapToGlobal(point), {0, -32}, {},
                         Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false);
      QCoreApplication::sendEvent(window, &scroll);
      QTRY_VERIFY(passageTop() < top);
      QCOMPARE(passage->property("selectedText").toString().size(), 9);

      // Escape discarded the preview. The same source is still at index
      // zero, but Keep must no longer target the old, off-screen selection.
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!sheet->property("visible").toBool());
      QVERIFY(QMetaObject::invokeMethod(window, "preview",
                                        Q_ARG(QVariant, compact)));
      QTRY_VERIFY(sheet->property("opened").toBool());
      QVERIFY(waitForFrame(*window));
      QVERIFY(passage->property("selectedText").toString().isEmpty());
      QCOMPARE(passageTop(), top);
      QCOMPARE(bar->property("position").toReal(), 0.);
      QVERIFY(field->hasActiveFocus());
    }
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!sheet->property("visible").toBool());
  }

  void branchOnlyAfterPreview() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    QQmlComponent component(&engine);
    const auto path = QFINDTESTDATA("../ui/ChatTranscript.qml");
    component.setData(
        R"(
import QtQuick
ChatTranscript {
    id: list
    width: 358; height: 470
    property string selected: ""
    property string draft: ""
    onReuseRequested: text => draft = text
    backend: QtObject {
        property bool running: false
        property bool reviewBusy: false
        property var progress: []
        property var contextUsage: ({})
        property var sideChat: ({running:false, progress:[], contextUsage:{}})
        function previewBranch(id, side) {
            return {revision:"stamp", kept:2, omitted:1, summarized:0, excerpt:"Hello 你好", canRewind:id === "q"}
        }
        function branchFromMessage(id, side, revision) {
            list.selected = id + ":" + side + ":" + revision
        }
        function previewThread(id, side) {
            return {revision:"fork", kept:2, omitted:1, excerpt:"Hello 你好"}
        }
        function forkThread(id, side, revision) {
            list.selected = id + ":" + side + ":" + revision
        }
    }
    messages: [
        {id:"q",role:"user",text:"Question",status:"saved"},
        {id:"a",role:"assistant",text:"Hello 你好",status:"succeeded"},
        {id:"r",role:"assistant",text:"Working",status:"running"}
    ]
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("BranchTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *list = qobject_cast<QQuickItem *>(root.get());
    QQuickWindow window;
    window.resize(358, 470);
    list->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const auto confirm = [&] {
      return visibleItem(window.contentItem(), "confirmBranch");
    };
    const auto action = [&](const char *id) {
      return visibleItem(window.contentItem(), id);
    };
    const auto click = [&](const char *id) {
      auto *item = action(id);
      return item && QMetaObject::invokeMethod(item, "click");
    };
    QTRY_VERIFY(action("messageActions:q"));
    // No pointer in the reply. The toolbar belongs to the answer, not
    // to a hover state; streaming still disallows changes.
    QTest::mouseMove(&window, {1, 1});
    QTRY_VERIFY(action("messageActions:a"));
    QCOMPARE(action("messageActions:a")->opacity(), 1.0);
    QVERIFY(!action("editMessage:r"));
    QVERIFY(!action("messageActions:r"));
    QVERIFY(click("messageActions:q"));
    QTRY_VERIFY(action("rewindMessage"));
    QVERIFY(!action("reuseReply"));
    QTest::keyClick(&window, Qt::Key_Escape);
    QTRY_VERIFY(!action("rewindMessage"));
    QVERIFY(!confirm());
    QVERIFY(click("messageActions:q"));
    QTRY_VERIFY(action("rewindMessage"));
    QVERIFY(click("rewindMessage"));
    QTRY_VERIFY(confirm());
    QCOMPARE(confirm()->property("text").toString(), "Rewind");
    QTest::keyClick(&window, Qt::Key_Escape);
    QTRY_VERIFY(!confirm());
    QVERIFY(click("messageActions:q"));
    QTRY_VERIFY(action("branchMessage:q"));
    QVERIFY(click("branchMessage:q"));
    QTRY_VERIFY(confirm());
    QTest::keyClick(&window, Qt::Key_Escape);
    QTRY_VERIFY(!confirm());
    QVERIFY(root->property("selected").toString().isEmpty());
    for (bool side : {false, true}) {
      root->setProperty("sideContext", side);
      QVERIFY(click("messageActions:a"));
      QTRY_VERIFY(action("sourceQuestion"));
      QVERIFY(action("branchMessage:a") && action("forkThread:a"));
      QCOMPARE(action("branchMessage:a")->property("glyph").toString(),
               "graph");
      QCOMPARE(action("forkThread:a")->property("glyph").toString(), "comment");
      QVERIFY(!action("rewindMessage"));
      QVERIFY(click("reuseReply"));
      QTRY_COMPARE(root->property("draft").toString(), "Hello 你好");
      QTRY_VERIFY(!action("reuseReply"));
      QVERIFY(click("messageActions:a"));
      QTRY_VERIFY(action("branchMessage:a"));
      QVERIFY(click("branchMessage:a"));
      QTRY_VERIFY(confirm());
      QVERIFY(confirm()->mapToScene({0, 0}).x() + confirm()->width() <=
              window.width());
      QVERIFY(QMetaObject::invokeMethod(confirm(), "click"));
      QTRY_COMPARE(root->property("selected").toString(),
                   side ? "a:true:stamp" : "a:false:stamp");
      QTRY_VERIFY(!confirm());
      QVERIFY(click("messageActions:a"));
      QTRY_VERIFY(action("forkThread:a"));
      QVERIFY(click("forkThread:a"));
      QTRY_VERIFY(confirm());
      QCOMPARE(confirm()->property("text").toString(), "Fork chat");
      QVERIFY(root->property("selected").toString().endsWith(":stamp"));
      QVERIFY(QMetaObject::invokeMethod(confirm(), "click"));
      QTRY_COMPARE(root->property("selected").toString(),
                   side ? "a:true:fork" : "a:false:fork");
    }
  }

  void recoverOnlyTheLastReply() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine);
    const auto path = QFINDTESTDATA("../ui/ChatTranscript.qml");
    component.setData(
        R"(
import QtQuick
ChatTranscript {
    id: list
    width: 270; height: 540
    property string chosen: ""
    property string kind: "prefix"
    property string unsent: ""
    backend: QtObject {
        property bool running: false
        property bool reviewBusy: false
        property string draft: list.unsent
        property var progress: []
        property var contextUsage: ({})
        property var sideChat: ({running:false, draft:list.unsent, progress:[], contextUsage:{}})
        function prepareReplyRecovery(id,side,repair) {
            list.chosen = id + ":" + side + ":" + repair
            return true
        }
    }
    messages: [
        {id:"q",role:"user",text:"Question",status:"saved"},
        {id:"a",role:"assistant",text:"Hello",status:"interrupted",
         turnUsage:{recovery:list.kind,savedCharacters:5,hasExecution:false}}
    ]
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("ReplyTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *list = qobject_cast<QQuickItem *>(root.get());
    QQuickWindow window;
    window.resize(270, 540);
    list->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QSignalSpy focus(root.get(), SIGNAL(focusComposerRequested()));
    const auto next = [&] { return visibleItem(list, "continueReply"); };
    const auto copy = [&] { return visibleItem(list, "repairReply"); };
    QTRY_VERIFY(next() && copy());
    QVERIFY(QMetaObject::invokeMethod(next(), "click"));
    QTRY_COMPARE(root->property("chosen").toString(), "a:false:false");
    QCOMPARE(focus.size(), 1);
    root->setProperty("unsent", "keep");
    QTRY_VERIFY(!next() && !copy());
    root->setProperty("sideContext", true);
    root->setProperty("unsent", "");
    root->setProperty("kind", "format");
    QTRY_VERIFY(!next() && copy());
    QVERIFY(copy()->mapToScene({0, 0}).x() + copy()->width() <= window.width());
    QVERIFY(QMetaObject::invokeMethod(copy(), "click"));
    QTRY_COMPARE(root->property("chosen").toString(), "a:true:true");
    root->setProperty("kind", "rejected");
    QTRY_VERIFY(!next() && !copy());
  }

  void editMessagesInline() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine);
    const auto path = QFINDTESTDATA("../ui/ChatTranscript.qml");
    component.setData(R"(
import QtQuick
ChatTranscript {
    id: list
    width: 358; height: 470
    property string saved: ""
    backend: QtObject {
        property bool running: false
        function editMessage(id, text, side) {
            if (text === "reject") return false
            list.saved = id + ":" + text
            return true
        }
    }
    messages: [
        {id:"u", role:"user", text:"Question", status:"saved"},
        {id:"a", role:"assistant", text:"**Answer**", status:"succeeded"}
    ]
}
)",
                      QUrl::fromLocalFile(path).resolved(QUrl("EditTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *list = qobject_cast<QQuickItem *>(root.get());
    QQuickWindow window;
    window.resize(358, 470);
    list->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto prefs = appearance.preferences();
    const auto editor = [&] { return visibleItem(list, "messageEditor"); };
    for (const auto *theme : {"dark", "light", "hc-dark", "hc-light"}) {
      prefs["theme"] = theme;
      QVERIFY(appearance.save(prefs).isEmpty());
      QTest::mouseMove(&window, {1, 1});
      for (const auto *name : {"editMessage:a", "copyMessage:a"}) {
        QTRY_VERIFY(visibleItem(list, name));
        QCOMPARE(visibleItem(list, name)->opacity(), 1.0);
        QCOMPARE(visibleItem(list, name)->width(), 28);
        QCOMPARE(visibleItem(list, name)->property("glyphSize").toInt(), 14);
      }
      auto *copy = visibleItem(list, "copyMessage:a");
      auto *edit = visibleItem(list, "editMessage:a");
      QCOMPARE(qAbs(edit->mapToItem(copy, QPointF()).x()), copy->width());
      checkCommandInk(window, engine, edit);
      checkCommandInk(window, engine, copy);
      if (hasIsolatedClipboard() && qstrcmp(theme, "dark") == 0) {
        const auto *colors =
            engine.singletonInstance<QObject *>("NeverD.Harness", "Theme");
        QVERIFY(colors);
        QVERIFY(QMetaObject::invokeMethod(copy, "click"));
        QCOMPARE(copy->property("glyph").toString(), "check");
        checkButtonInk(copy, colors->property("resultInk"));
        QTRY_COMPARE(copy->property("glyph").toString(), "copy");
        checkButtonInk(copy, colors->property("secondary"));
      }
      QTRY_VERIFY(visibleItem(list, "editMessage:u"));
      QVERIFY(QMetaObject::invokeMethod(visibleItem(list, "editMessage:u"),
                                        "click"));
      QTRY_VERIFY(editor() && editor()->hasActiveFocus());
      QCOMPARE(editor()->property("text").toString(), "Question");
      auto *cancel = visibleItem(list, "cancelMessageEdit");
      auto *commit = visibleItem(list, "saveMessage");
      QVERIFY(cancel && commit);
      // A save-only backend has no versioned pair or send capability.
      QVERIFY(!visibleItem(list, "resendMessage"));
      QVERIFY(commit->property("primary").toBool());
      QTRY_COMPARE(cancel->width(), commit->width());
      QCOMPARE(cancel->height(), commit->height());
      QCOMPARE(cancel->y(), commit->y());
      QVERIFY(cancel->width() >= commit->implicitWidth());
      // The text and actions share a single bubble, including in a narrow pane.
      auto *panel = visibleItem(list, "messageEditPanel");
      QVERIFY(panel);
      QTRY_COMPARE(panel->height(), 100);
      const auto faceRect = [&](QQuickItem *button) {
        auto *face = button->property("background").value<QQuickItem *>();
        return face->mapRectToItem(panel, face->boundingRect());
      };
      cancel->setProperty("text", "取消");
      commit->setProperty("text", "保存");
      for (auto *button : {cancel, commit}) {
        auto *face = button->property("background").value<QQuickItem *>();
        QVERIFY(face);
        QTRY_COMPARE(face->width(), 48);
        QCOMPARE(face->height(), button->height() - 8);
        QCOMPARE(face->property("radius").toReal(), 10);
        QCOMPARE(face->mapToItem(button, face->boundingRect().center()),
                 button->boundingRect().center());
      }
      QCOMPARE(faceRect(commit).left() - faceRect(cancel).right(), 6);
      QCOMPARE(panel->width() - faceRect(commit).right(), 12);
      QCOMPARE(panel->height() - faceRect(commit).bottom(), 12);
      // Splitting the sum of two hints would elide the longer translation.
      cancel->setProperty("text", "Cancel editing");
      QTRY_VERIFY(cancel->implicitWidth() > commit->implicitWidth());
      QTRY_COMPARE(cancel->width(), cancel->implicitWidth());
      QCOMPARE(cancel->width(), commit->width());
      QVERIFY(commit->mapToItem(list, QPointF(commit->width(), 0)).x() <=
              list->width());
      const auto width = list->width();
      list->setWidth(2 * cancel->width() +
                     20); // Room for the pair, but not the bubble padding.
      QTRY_VERIFY(commit->y() >= cancel->y() + cancel->height());
      QCOMPARE(cancel->size(), commit->size());
      QCOMPARE(commit->width(), cancel->implicitWidth());
      QVERIFY(panel->boundingRect().contains(faceRect(commit)));
      list->setWidth(width);
      QTRY_COMPARE(commit->y(), cancel->y());
      editor()->setProperty("text", "discard this");
      cancel->forceActiveFocus(Qt::TabFocusReason);
      QTest::keyClick(&window, Qt::Key_Escape);
      QTRY_VERIFY(!editor());
      auto *pencil = visibleItem(list, "editMessage:u");
      QVERIFY(pencil && pencil->hasActiveFocus());
      QTest::keyClick(&window, Qt::Key_Space);
      QTRY_VERIFY(editor() && editor()->hasActiveFocus());
      QCOMPARE(editor()->property("text").toString(), "Question");
      QTest::keyClick(&window, Qt::Key_Escape);
      QTRY_VERIFY(!editor());
      // The transparent margin above the compact face is still clickable.
      QVERIFY(QMetaObject::invokeMethod(pencil, "click"));
      QTRY_VERIFY(editor() && editor()->hasActiveFocus());
      cancel = visibleItem(list, "cancelMessageEdit");
      QVERIFY(cancel);
      QTest::mouseClick(&window, Qt::LeftButton, {},
                        cancel->mapToScene({cancel->width() / 2, 2}).toPoint());
      QTRY_VERIFY(!editor());
      QVERIFY(root->property("saved").toString().isEmpty());
      QVERIFY(QMetaObject::invokeMethod(visibleItem(list, "editMessage:a"),
                                        "click"));
      QTRY_VERIFY(editor() && editor()->hasActiveFocus());
      QCOMPARE(editor()->property("text").toString(), "**Answer**");
      panel = visibleItem(list, "messageEditPanel");
      QVERIFY(panel);
      editor()->setProperty("text", QString("Long line\n").repeated(40));
      QTRY_VERIFY(panel->height() > 100 && panel->height() < list->height());
      auto *footer = visibleItem(list, "saveMessage");
      QVERIFY(footer);
      QTRY_COMPARE(panel->height() - faceRect(footer).bottom(), 12);
      editor()->setProperty("text", "  ");
      auto *save = visibleItem(list, "saveMessage");
      QVERIFY(save && !save->isEnabled());
      editor()->setProperty("text", "reject");
      QVERIFY(QMetaObject::invokeMethod(save, "click"));
      QVERIFY(editor() && editor()->hasActiveFocus());
      QCOMPARE(editor()->property("text").toString(), "reject");
      cancel = visibleItem(list, "cancelMessageEdit");
      QVERIFY(cancel);
      QTRY_COMPARE(cancel->width(), save->width());
      QCOMPARE(cancel->height(), save->height());
      QVERIFY(cancel->mapToItem(list, QPointF()).x() >= 0);
      editor()->setProperty("text", "# New\n你好");
      QTest::keyClick(&window, Qt::Key_Return, Qt::ControlModifier);
      QTRY_VERIFY(!editor());
      pencil = visibleItem(list, "editMessage:a");
      QVERIFY(pencil && pencil->hasActiveFocus());
      QCOMPARE(root->property("saved").toString(), "a:# New\n你好");
      root->setProperty("saved", "");
    }

    // A pending update has no pencil. An edit to a saved one must not
    // suggest its new text was delivered to the original live run.
    QVariantMap update{{"id", "s"},
                       {"role", "user"},
                       {"inputKind", "steer"},
                       {"status", "pending"},
                       {"text", "Shorter."}};
    root->setProperty("messages", QVariantList{update});
    QTRY_VERIFY(visibleItem(list, "copyMessage:s"));
    QVERIFY(!visibleItem(list, "editMessage:s"));
    update["status"] = "saved";
    root->setProperty("messages", QVariantList{update});
    QTRY_VERIFY(visibleItem(list, "editMessage:s"));
    checkCommandInk(window, engine, visibleItem(list, "editMessage:s"));
    QTRY_VERIFY(visibleItem(list, "messageStatus"));
    update["edited"] = true;
    root->setProperty("messages", QVariantList{update});
    QTRY_VERIFY(visibleItem(list, "messageEdited"));
    QCOMPARE(visibleItem(list, "messageEdited")->property("text").toString(),
             "Update · Edited");
    QVERIFY(!visibleItem(list, "messageStatus"));
  }

  void composerToolAccessAndReplyPicker() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/ChatComposer.qml");
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
Item {
    property string toolAccess: "full"
    property bool accept: true
    function updateToolAccess(mode) {
        if (accept) toolAccess = mode
        return accept
    }
    ChatTranscript {
        id: thread
        objectName: "readingThread"
        width: 360; height: 300
        messages: [
            {id:"1", role:"assistant", status:"succeeded", text:"Older\n\n~~~cpp\n  keep indent\n~~~"},
            {id:"2", role:"user", status:"succeeded", text:"Next"},
            {id:"3", role:"assistant", status:"succeeded", text:"**Latest**"},
            {id:"4", role:"assistant", status:"succeeded", inherited:true, text:"Parent"},
            {id:"5", role:"assistant", status:"failed", text:"Failed"},
            {id:"6", role:"assistant", status:"running", text:"Partial"}
        ]
    }
    ChatComposer {
        objectName: "draft"
        width: 360; height: 70; y: 300
        transcript: thread
        conversationKey: "one"
        commands: [copyCommand]
    }
    ToolAccessButton {
        x: 28; y: 372
        mode: parent.toolAccess
        onChosen: value => parent.updateToolAccess(value)
    }
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("ComposerTools.qml")));
    QQuickWindow window;
    window.resize(360, 420);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    qobject_cast<QQuickItem *>(root.get())->setParentItem(window.contentItem());
    auto *editor = root->findChild<QQuickItem *>("draft");
    auto *button = root->findChild<QQuickItem *>("toolAccessButton");
    auto *access = root->findChild<QObject *>("toolAccessMenu");
    auto *picker = root->findChild<QObject *>("replyPicker");
    QVERIFY(editor && button && access && picker);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    // Include the text, the full chevron and the gap in the natural width.
    // The base tool button measures a different, icon-free content item.
    auto *choice = button->property("contentItem").value<QQuickItem *>();
    QVERIFY(choice);
    QTRY_VERIFY(button->property("availableWidth").toReal() >=
                choice->implicitWidth());
    const auto accessWidth = button->width();
    const auto key = [&](Qt::Key k) { QTest::keyClick(&window, k); };
    const auto showMenu = [&] {
      QTest::mouseClick(
          &window, Qt::LeftButton, Qt::NoModifier,
          button->mapToScene(button->boundingRect().center()).toPoint());
    };
    showMenu();
    QTRY_VERIFY(access->property("visible").toBool());
    key(Qt::Key_Down);
    key(Qt::Key_Return);
    QTRY_COMPARE(button->property("mode").toString(), "read-only");
    QCOMPARE(button->width(), accessWidth);
    QVERIFY(button->property("availableWidth").toReal() >=
            choice->implicitWidth());
    root->setProperty("accept", false);
    showMenu();
    QTRY_VERIFY(access->property("visible").toBool());
    key(Qt::Key_Down);
    key(Qt::Key_Return);
    QTRY_VERIFY(!access->property("visible").toBool());
    QCOMPARE(button->property("mode").toString(), "read-only");

    editor->forceActiveFocus();
    QSignalSpy sends(editor, SIGNAL(submitRequested()));
    auto *thread = root->findChild<QQuickItem *>("readingThread");
    QVERIFY(thread);
    QTRY_VERIFY(thread->property("atYEnd").toBool() &&
                thread->property("contentHeight").toReal() > thread->height());
    key(Qt::Key_PageUp);
    QTRY_VERIFY(!thread->property("wheelGliding").toBool());
    QVERIFY(!thread->property("followTail").toBool());
    key(Qt::Key_Home);
    QTRY_VERIFY(thread->property("atYBeginning").toBool());
    key(Qt::Key_PageDown);
    QTRY_VERIFY(!thread->property("atYBeginning").toBool());
    key(Qt::Key_End);
    QTRY_VERIFY(thread->property("followTail").toBool() &&
                thread->property("atYEnd").toBool());
    editor->setProperty("text", "keep my draft");
    key(Qt::Key_Home);
    QCOMPARE(editor->property("cursorPosition").toInt(), 0);
    QVERIFY(thread->property("atYEnd").toBool());
    QSignalSpy rename(editor, SIGNAL(renameRequested(QString)));
    QTest::keyClick(&window, Qt::Key_R, Qt::ControlModifier | Qt::AltModifier);
    QCOMPARE(rename.size(), 1);
    QCOMPARE(editor->property("text").toString(), "keep my draft");
    editor->setProperty("text", "/copy 2");
    key(Qt::Key_Return);
    QTRY_VERIFY(picker->property("visible").toBool());
    // A fenced block keeps its editor glyph when the highlight moves.
    const auto blockMark = [&] {
      return visibleItem(window.contentItem(), "replyMark:code");
    };
    QTRY_VERIFY(blockMark());
    QCOMPARE(blockMark()->property("name").toString(), "_cpp");
    const auto ink = blockMark()->property("paint").value<QColor>();
    QVERIFY(ink.isValid());
    key(Qt::Key_Down);
    QCOMPARE(blockMark()->property("paint").value<QColor>(), ink);
    if (hasIsolatedClipboard()) {
      auto *clipboard = QGuiApplication::clipboard();
      key(Qt::Key_Return);
      QTRY_COMPARE(clipboard->text(), "  keep indent");
      QTRY_VERIFY(editor->hasActiveFocus());
      editor->setProperty("text", "/copy 0");
      key(Qt::Key_Return);
      QCOMPARE(clipboard->text(), "  keep indent");
      QVERIFY(!picker->property("visible").toBool());
      editor->setProperty("text", "unsent draft");
      QTest::keyClick(&window, Qt::Key_C,
                      Qt::ControlModifier | Qt::ShiftModifier);
      QCOMPARE(clipboard->text(), "**Latest**");
      QCOMPARE(editor->property("text").toString(), "unsent draft");
      editor->setProperty("text", "/copy");
      key(Qt::Key_Return);
      QTRY_VERIFY(picker->property("visible").toBool());
    }
    editor->setProperty("conversationKey", "two");
    QTRY_VERIFY(!picker->property("visible").toBool());
    QCOMPARE(sends.count(), 0);
  }

  void promptHistoryAddsTextOnlyAndKeepsTheDraft() {
    // History replaces transient delegates while the window is laying out.
    QTest::failOnWarning(QRegularExpression("invalid context|Qt.callLater:"));
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/ChatComposer.qml");
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
Item {
    ChatTranscript {
        id: thread
        objectName: "thread"
        onFocusComposerRequested: input.forceActiveFocus()
        width: 360; height: 310
        // Force the repeated prompt to be laid out again on return.
        cacheBuffer: 0
        messages: [
            {id:"1", role:"user", text:"Alpha\nbeta @"},
            {id:"2", role:"user", text:"旅行 Notes"},
            {id:"3", role:"assistant", text:"Never a suggestion"},
            {id:"4", role:"user", text:"Parent", inherited:true},
            {id:"5", role:"user", text:"Objective", goalId:"g"},
            {id:"6", role:"user", text:"Pending", status:"pending"},
            {id:"7", role:"user", text:"Alpha\nbeta @"},
            {id:"8", role:"user", text:"Saving", status:"save_pending"},
            {id:"9", role:"assistant", text:"Latest reply"}
        ]
    }
    ChatComposer {
        id: input
        objectName: "draft"
        width: 360; height: 80; y: 330
        transcript: thread
        conversationKey: "one"
        commands: [{key:"history", label:"Prompts", icon:"clock",
                    acceptsText:true, run: query => input.searchPrompts(query)}]
    }
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("RecallTest.qml")));
    QQuickWindow window;
    window.resize(360, 410);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    qobject_cast<QQuickItem *>(root.get())->setParentItem(window.contentItem());
    auto *editor = root->findChild<QQuickItem *>("draft");
    QVERIFY(editor);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    editor->forceActiveFocus();
    auto *history = editor->findChild<QObject *>("promptHistory");
    QVERIFY(history);
    const auto visible = [&] { return history->property("visible").toBool(); };
    const auto draft = [&] { return editor->property("text").toString(); };
    const auto key = [&](Qt::Key k) { QTest::keyClick(&window, k); };
    QSignalSpy sends(editor, SIGNAL(submitRequested()));
    // Direct recall skips unsaved turns and replies, and is one undo step.
    QTest::keyClick(&window, Qt::Key_Up, Qt::ControlModifier);
    QTRY_COMPARE(draft(), QStringLiteral("Alpha\nbeta @"));
    QVERIFY(!visible());
    QTest::keyClick(&window, Qt::Key_Z, Qt::ControlModifier);
    QTRY_VERIFY(draft().isEmpty());

    // Repeating search visits older matches without committing a selection.
    const auto recall = [&] {
      QTest::keyClick(&window, Qt::Key_R, Qt::ControlModifier);
    };
    recall();
    QTRY_VERIFY(visible());
    QTRY_VERIFY(window.activeFocusItem() && window.activeFocusItem() != editor);
    recall();
    QVERIFY(draft().isEmpty());
    editor->setY(124);
    QTRY_COMPARE(history->property("visibleRows").toInt(), 1);
    editor->setY(330);
    QTRY_COMPARE(history->property("visibleRows").toInt(), 2);
    key(Qt::Key_Return);
    QTRY_COMPARE(draft(), QStringLiteral("旅行 Notes"));
    QTest::keyClick(&window, Qt::Key_Up, Qt::ControlModifier);
    QCOMPARE(draft(), QStringLiteral("旅行 Notes"));
    editor->setProperty("text", "");

    key(Qt::Key_Up);
    QTRY_VERIFY(visible());
    QTRY_COMPARE(history->property("matchCount").toInt(), 2);
    key(Qt::Key_PageDown);
    key(Qt::Key_Return);
    QTRY_COMPARE(draft(), QStringLiteral("旅行 Notes"));
    editor->setProperty("text", "");
    key(Qt::Key_Up);
    QTRY_VERIFY(visible());
    key(Qt::Key_Return);
    QTRY_COMPARE(draft(), "Alpha\nbeta @");
    QTRY_VERIFY(editor->hasActiveFocus());
    key(Qt::Key_Up);
    QVERIFY(!visible()); // Non-empty: the normal cursor navigation still works.
    recall();
    QTRY_VERIFY(visible());
    QTRY_VERIFY(window.activeFocusItem() != editor);
    auto *search = window.activeFocusItem();
    QVERIFY(search);
    search->setProperty("text", "missing");
    QTRY_COMPARE(history->property("matchCount").toInt(), 0);
    recall();
    key(Qt::Key_Return);
    QVERIFY(visible());
    key(Qt::Key_Escape);
    QTRY_VERIFY(editor->hasActiveFocus());
    QCOMPARE(draft(), "Alpha\nbeta @");
    // Open a question in context without adding it to a non-empty draft.
    auto *thread = root->findChild<QQuickItem *>("thread");
    QVERIFY(thread);
    QTRY_VERIFY(thread->property("atYEnd").toBool());
    recall();
    QTRY_VERIFY(visible());
    key(Qt::Key_Down);
    QTest::keyClick(&window, Qt::Key_Return, Qt::ControlModifier);
    QTRY_VERIFY(!visible());
    QTRY_VERIFY(editor->hasActiveFocus());
    QQmlExpression first(qmlContext(thread), thread,
                         "indexAt(10, contentY + 10)");
    QTRY_COMPARE(first.evaluate().toInt(), 1);
    QVERIFY(!thread->property("followTail").toBool());
    QCOMPARE(draft(), "Alpha\nbeta @");
    QCOMPARE(sends.count(), 0);

    auto *back = visibleItem(thread, "returnToReading");
    QVERIFY(back);
    QTest::mouseClick(
        &window, Qt::LeftButton, {},
        back->mapToScene(back->boundingRect().center()).toPoint());
    QTRY_VERIFY(thread->property("atYEnd").toBool());
    // The question index keeps both occurrences; Enter jumps, never inserts.
    QTest::keyClick(&window, Qt::Key_O,
                    Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY(visible());
    QTRY_COMPARE(history->property("matchCount").toInt(), 3);
    // Reverse search wraps from the newest occurrence to the oldest.
    QTest::keyClick(&window, Qt::Key_R,
                    Qt::ControlModifier | Qt::ShiftModifier);
    key(Qt::Key_Return);
    QTRY_VERIFY(!visible());
    QTRY_COMPARE(first.evaluate().toInt(), 0);
    QCOMPARE(draft(), "Alpha\nbeta @");
    QCOMPARE(sends.count(), 0);

    // A repeated question points to its newest occurrence. Clicking the
    // arrow must not trigger the result's normal Add to draft action.
    recall();
    QTRY_VERIFY(visible());
    QTRY_VERIFY(visibleItem(window.contentItem(), "jumpToPrompt:7"));
    auto *jump = visibleItem(window.contentItem(), "jumpToPrompt:7");
    QTRY_VERIFY(jump->width() >= 28);
    QVERIFY(jump->height() >= 28);
    QCOMPARE(jump->property("glyphSize").toInt(), 14);
    QTest::mouseClick(
        &window, Qt::LeftButton, {},
        jump->mapToScene(jump->boundingRect().center()).toPoint());
    QTRY_VERIFY(!visible());
    // The newest copy is message 7. The next two rows may extend below
    // the viewport, so reaching this question need not mean reaching the end.
    // Wait for layout and check the requested row is aligned at the top
    // or clamped at the end before checking the message body.
    QQmlExpression newest(qmlContext(thread), thread, R"(
      (() => {
        const row = itemAtIndex(6)
        if (destination || !row || row.entry.id !== "7") return null
        const top = row.y - contentY
        if (top < -1 || top + row.height > height + 1) return null
        return top <= 1 || atYEnd ? row.messageBody : null
      })()
    )");
    const auto questionInView = [&] {
      auto *body = newest.evaluate().value<QQuickItem *>();
      return body && thread->contains(body->mapToItem(
                         thread, body->boundingRect().center()));
    };
    QTRY_VERIFY(questionInView());
    QCOMPARE(thread->property("followTail"), thread->property("atYEnd"));
    QCOMPARE(sends.count(), 0);
    QVERIFY(editor->hasActiveFocus());
    QCOMPARE(draft(), "Alpha\nbeta @");

    recall();
    QTRY_VERIFY(visible());
    key(Qt::Key_Down);
    key(Qt::Key_Tab);
    QTRY_COMPARE(draft(), "Alpha\nbeta @\n旅行 Notes");
    editor->setProperty("text", "/history notes 旅");
    key(Qt::Key_Return);
    QTRY_VERIFY(visible());
    QTRY_COMPARE(history->property("matchCount").toInt(), 1);
    key(Qt::Key_Return);
    QTRY_COMPARE(draft(), "旅行 Notes");
    editor->setProperty("text", "");
    key(Qt::Key_Up);
    QTRY_VERIFY(visible());
    editor->setProperty("conversationKey", "two");
    QTRY_VERIFY(!visible());

    // Filter terms can be far apart. The preview must show the last hit
    // even in a narrow pane. Insertion still uses the unabridged source.
    const QString question = QStringLiteral("First ") +
                             QStringLiteral("long text ").repeated(30) +
                             QStringLiteral("\n<X> & tail");
    thread->setProperty(
        "messages", QVariantList{QVariantMap{
                        {"id", "long"}, {"role", "user"}, {"text", question}}});
    editor->setProperty("text", "/history first <x>");
    key(Qt::Key_Return);
    QTRY_VERIFY(visible());
    QTRY_COMPARE(history->property("matchCount").toInt(), 1);
    const auto line = [&] {
      return visibleItem(window.contentItem(), "promptLine:long");
    };
    QTRY_VERIFY(line() && line()->width() > 0);
    QTRY_VERIFY(line()->property("text").toString().contains("<X>"));
    QVERIFY(!line()->property("text").toString().startsWith("First"));
    const auto preview = [&] {
      return visibleItem(window.contentItem(), "promptPreview");
    };
    QTRY_VERIFY(preview());
    QCOMPARE(preview()->property("text").toString(), question);
    QTRY_VERIFY(preview()->mapToScene(QPointF()).y() >= 0);
    editor->setY(124);
    QTRY_VERIFY(!preview());
    QVERIFY(visible());
    editor->setY(330);
    QTRY_VERIFY(preview());
    key(Qt::Key_Return);
    QTRY_COMPARE(draft(), question);
    QCOMPARE(sends.count(), 0);
  }

  void queuedFollowUpsKeepTheirIdentityWhileEditing() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    const auto path = QFINDTESTDATA("../ui/InputQueue.qml");
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
InputQueue {
    id: queue
    width: 338; height: implicitHeight
    active: true
    side: true
    inputs: [{id: "one", text: "First", objectId: ""},
             {id: "two", text: "Second\n<b>line</b>", objectId: ""}]
    property string lastAction
    property string saved
    property bool writable: false
    backend: QtObject {
        property var sideChat: ({contextUsage: {run: {id: "current", canSteer: true, objectId: ""}}})
        function steerQueuedInput(key, runId, side) {
            if (!side || runId !== "current") return false
            queue.lastAction = key + ":steer"
            return true
        }
        function updateQueuedInput(key, action, text, side) {
            if (!side) return false
            queue.lastAction = key + ":" + action
            if (action === "up" || action === "down") queue.inputs = [queue.inputs[1], queue.inputs[0]]
            if (action === "pause") queue.paused = true
            if (action === "edit") {
                if (!queue.writable) return false
                queue.saved = text
            }
            return true
        }
    }
    onResumeRequested: paused = false
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("QueueTest.qml")));
    QQuickWindow window;
    window.resize(420, 700);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *panel = qobject_cast<QQuickItem *>(root.get());
    QVERIFY(panel);
    panel->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    const auto item = [&](const QString &name) {
      return visibleItem(window.contentItem(), name);
    };
    const auto click = [&](const QString &name) {
      auto *button = item(name);
      QVERIFY(button);
      QTest::mouseClick(
          &window, Qt::LeftButton, {},
          button->mapToScene(button->boundingRect().center()).toPoint());
    };
    QTRY_VERIFY(item("queuedPreview-1"));
    QCOMPARE(item("queuedPreview-1")->property("text"), "Second <b>line</b>");
    QVERIFY(item("steerQueuedInput-1"));
    QCOMPARE(item("steerQueuedInput-1")->property("text"), "Steer");
    click("steerQueuedInput-1");
    QCOMPARE(panel->property("lastAction"), "two:steer");
    QVERIFY(!panel->property("paused").toBool());
    panel->setWidth(180);
    QTRY_VERIFY(item("queuedInputs")->width() <= panel->width());
    QTRY_VERIFY(item("queuedPreview-1")->width() > 0);
    QTRY_COMPARE(item("steerQueuedInput-1")->property("glyph"), "send");
    const auto *toggle = item("toggleQueueDispatch");
    QVERIFY(toggle);
    QVERIFY(toggle->mapRectToScene(toggle->boundingRect()).right() <=
            panel->width());
    panel->setWidth(338);
    QTRY_VERIFY(item("queuedInputs")->width() > 300);
    click("foldQueuedInputs");
    QTRY_VERIFY(!item("queuedInputs"));
    click("foldQueuedInputs");
    QTRY_VERIFY(item("queuedInput-1"));
    auto *preview = item("queuedPreview-1");
    QVERIFY(preview);
    const auto readingWidth = preview->width();
    item("queuedInput-1")->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(item("moveQueuedDown-1"));
    QCOMPARE(item("moveQueuedDown-1")->width(), 28);
    QCOMPARE(item("moveQueuedDown-1")->property("glyphSize").toInt(), 14);
    // Revealing the reorder pair must not change the visible excerpt.
    QTRY_COMPARE(preview->width(), readingWidth);
    QTest::keyClick(&window, Qt::Key_Up, Qt::AltModifier);
    QTRY_COMPARE(panel->property("lastAction"), "two:up");
    QTRY_VERIFY(item("queuedInput-0") &&
                item("queuedInput-0")->hasActiveFocus());
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_COMPARE(panel->property("lastAction"), "two:pause");
    QTRY_VERIFY(item("queuedInputEditor"));
    auto *body = item("queuedInputEditor");
    QTRY_VERIFY(body->hasActiveFocus());
    QCOMPARE(body->property("text"), "Second\n<b>line</b>");
    body->setProperty("text", "  \n");
    QVERIFY(!item("saveQueuedInput")->isEnabled());
    body->setProperty("text", "Revised\nquestion");
    panel->setProperty("active", false);
    QVERIFY(!item("steerQueuedInput-0"));
    QTest::keyClick(&window, Qt::Key_Return, Qt::ControlModifier);
    QTRY_COMPARE(panel->property("lastAction"), "two:edit");
    QVERIFY(body->isVisible());
    QCOMPARE(body->property("text"), "Revised\nquestion");
    panel->setProperty("writable", true);
    click("saveQueuedInput");
    QTRY_COMPARE(panel->property("saved"), "Revised\nquestion");
    QTRY_VERIFY(!item("queuedInputEditor"));
    QVERIFY(panel->property("paused").toBool());
    click("queuedInput-1");
    QTRY_VERIFY(item("queuedInputEditor"));
    QTest::keyClick(&window, Qt::Key_Escape);
    QTRY_VERIFY(!item("queuedInputEditor"));
    QCOMPARE(panel->property("lastAction"), "one:pause");
    click("toggleQueueDispatch");
    QTRY_VERIFY(!panel->property("paused").toBool());
    panel->setProperty("active", true);
    click("toggleQueueDispatch");
    QTRY_VERIFY(panel->property("paused").toBool());
    QCOMPARE(panel->property("lastAction"), "two:pause");
    auto *row = item("queuedInput-0");
    QVERIFY(row);
    QTest::mouseMove(&window,
                     row->mapToScene(row->boundingRect().center()).toPoint());
    QTRY_VERIFY(item("moveQueuedDown-0"));
    click("moveQueuedDown-0");
    QTRY_COMPARE(panel->property("lastAction"), "two:down");
    QTRY_VERIFY(item("queuedInput-1") &&
                item("queuedInput-1")->hasActiveFocus());
    QTest::keyClick(&window, Qt::Key_Return,
                    Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(panel->property("lastAction"), "two:steer");
    QVERIFY(panel->property("paused").toBool());
    QVERIFY(!item("queuedInputEditor"));
    panel->setProperty("inputs",
                       QVariantList{QVariantMap{{"id", "a"},
                                                {"text", "Other scope"},
                                                {"objectId", "other"}},
                                    QVariantMap{{"id", "b"},
                                                {"text", "Recovery"},
                                                {"objectId", ""},
                                                {"textRecovery", true}}});
    QTRY_VERIFY(!item("steerQueuedInput-0") && !item("steerQueuedInput-1"));
  }

  void composerFocusCoversTheEmptyScrollViewAndPadding() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QVERIFY(useEnglish(appearance).isEmpty());
    auto prefs = appearance.preferences();
    prefs["theme"] = "dark";
    QVERIFY(appearance.save(prefs).isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/ChatComposer.qml");
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
import QtQuick.Controls.Basic
ComposerSurface {
    editor: draft
    width: 400; height: 130
    ScrollView {
        x: 14; y: 14; width: 372; height: 62; clip: true
        ChatComposer {
            id: draft
            objectName: "input"
            placeholderText: "Ask a question"
            color: "white"
            background: null
        }
    }
    Button { y: 90; width: 80; height: 32; objectName: "tool" }
    ComposerFocusArea { editor: draft; height: 90 }
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("ComposerTest.qml")));
    QQuickWindow window;
    window.resize(400, 130);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *panel = qobject_cast<QQuickItem *>(root.get());
    QVERIFY(panel);
    panel->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *input = panel->findChild<QQuickItem *>("input");
    auto *tool = panel->findChild<QQuickItem *>("tool");
    QVERIFY(input && tool);
    const auto edge = [&] {
      return QQmlProperty(panel, "border.color").read().value<QColor>();
    };
    auto *theme =
        engine.singletonInstance<QObject *>("NeverD.Harness", "Theme");
    QVERIFY(theme);
    for (const auto &point :
         {QPoint(55, 26), QPoint(215, 70), QPoint(7, 36), QPoint(125, 6)}) {
      panel->forceActiveFocus();
      const QColor idle = edge();
      QCOMPARE(panel->property("color"), theme->property("composer"));
      QTest::mouseClick(&window, Qt::LeftButton, {}, point);
      QTRY_VERIFY(input->hasActiveFocus());
      QCOMPARE(edge(), idle);
      QCOMPARE(panel->property("color"), theme->property("composerActive"));
      auto *caret = input->findChild<QQuickItem *>("composerCaret");
      QVERIFY(caret);
      QTRY_VERIFY(caret->isVisible() && caret->opacity() == 1);
      QVERIFY(caret->width() >= 2);
      QTest::keyClick(&window, Qt::Key_A);
      QCOMPARE(input->property("text").toString(), "a");
      QTest::keyClick(&window, Qt::Key_Backspace);
      QCOMPARE(input->property("text").toString(), "");
    }
    panel->forceActiveFocus();
    for (const auto reason : {Qt::TabFocusReason, Qt::BacktabFocusReason,
                              Qt::ShortcutFocusReason}) {
      input->forceActiveFocus(reason);
      QCOMPARE(edge(), theme->property("draftLine").value<QColor>());
      QCOMPARE(panel->property("color"), theme->property("composerActive"));
      QTRY_VERIFY(evenInputEdges(window, panel));
      panel->forceActiveFocus();
      QCOMPARE(panel->property("color"), theme->property("composer"));
    }
    QSignalSpy clicked(tool, SIGNAL(clicked()));
    QTest::mouseClick(&window, Qt::LeftButton, {}, {35, 105});
    QCOMPARE(clicked.size(), 1);
    panel->forceActiveFocus();
    auto *caret = input->findChild<QQuickItem *>("composerCaret");
    QVERIFY(caret && !caret->isVisible());

    auto *hints = QGuiApplication::styleHints();
    const auto original = hints->cursorFlashTime();
    const auto restore =
        qScopeGuard([&] { hints->setCursorFlashTime(original); });
    hints->setCursorFlashTime(500);
    input->forceActiveFocus();
    const auto captures = qEnvironmentVariable("NEVERD_HARNESS_UI_CAPTURES");
    const auto capture = [&](const QString &name) {
      if (!captures.isEmpty())
        QVERIFY(window.grabWindow().save(captures + "/caret-" + name + ".png"));
    };
    QTRY_VERIFY(caret->isVisible() && caret->opacity() == 1);
    capture("on");
    QTRY_COMPARE(caret->opacity(), 0);
    capture("off");
    QTRY_COMPARE(caret->opacity(), 1);
    QTest::keyClick(&window, Qt::Key_A);
    QTRY_COMPARE(caret->opacity(), 0);
    QTest::keyClick(&window, Qt::Key_Backspace);
    QCOMPARE(input->property("text").toString(), "");
    QTRY_COMPARE(caret->opacity(), 1);
    QTRY_COMPARE(caret->opacity(), 0);
    hints->setCursorFlashTime(0);
    QTRY_COMPARE(caret->opacity(), 1);
    QSignalSpy changes(caret, &QQuickItem::opacityChanged);
    QVERIFY(!changes.wait(350));
    panel->forceActiveFocus();
    QVERIFY(!caret->isVisible());
    capture("blurred");
  }

  void backupKeysBindConfirmationToPreview() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/BackupKeys.qml");
    QVERIFY(!path.isEmpty());
    QQmlComponent component(&engine, QUrl::fromLocalFile(path));
    QQuickWindow window;
    window.resize(400, 360);
    std::unique_ptr<QObject> form(component.createWithInitialProperties(
        {{"backend", QVariantMap{}},
         {"report", QVariantMap{{"recovery", true}}}}));
    QVERIFY2(form, qPrintable(component.errorString()));
    auto *item = qobject_cast<QQuickItem *>(form.get());
    QVERIFY(item);
    item->setParentItem(window.contentItem());
    item->setSize(window.size());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *picker = item->findChild<QQuickItem *>("backupKeyAction");
    auto *key = item->findChild<QQuickItem *>("backupKeyPath");
    auto *folder = item->findChild<QQuickItem *>("backupFolderPath");
    QVERIFY(picker && key && folder);
    QQmlExpression request(QQmlEngine::contextForObject(item), item,
                           "request().join('|')");
    QVERIFY(!item->property("ready").toBool());
    key->setProperty("text", "new.ndkey");
    QCOMPARE(request.evaluate().toString(), "create-backup-key|new.ndkey");
    picker->forceActiveFocus();
    QTest::keyClick(&window, Qt::Key_Down);
    QVERIFY(!item->property("ready").toBool());
    key->setProperty("text", "next.ndkey");
    QCOMPARE(request.evaluate().toString(), "rotate-backups|next.ndkey");
    QTest::keyClick(&window, Qt::Key_Down);
    folder->setProperty("text", "parent");
    QCOMPARE(request.evaluate().toString(), "export-backups|parent");
    QTest::keyClick(&window, Qt::Key_Down);
    QVERIFY(folder->isVisible() && key->isVisible());
    key->setProperty("text", "source.ndkey");
    QVERIFY(!item->property("ready").toBool());
    folder->setProperty("text", "client-backups");
    QCOMPARE(request.evaluate().toString(),
             "preview-import|client-backups|source.ndkey");
    item->setProperty("preview",
                      QVariantMap{{"revision", "token"}, {"available", 0}});
    QVERIFY(!item->property("ready").toBool());
    item->setProperty("preview",
                      QVariantMap{{"revision", "token"}, {"available", 1}});
    QVERIFY(item->property("ready").toBool());
    QCOMPARE(request.evaluate().toString(),
             "import-backups|client-backups|source.ndkey|token");
    key->setProperty("text", "other.ndkey");
    QCOMPARE(request.evaluate().toString(),
             "preview-import|client-backups|other.ndkey");
    item->setProperty("report", QVariantMap{{"rotating", true}});
    QVERIFY(QMetaObject::invokeMethod(item, "start"));
    QVERIFY(item->property("ready").toBool());
    QCOMPARE(request.evaluate().toString(), "resume-rotation");
  }

  void shortApprovalKeepsTheDecisionRowInView() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/ObjectApprovalCard.qml");
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
import QtQuick.Layouts
import NeverD.Harness
Window {
    id: host
    width: 320; height: 275; visible: true
    color: Theme.content
    LayoutMirroring.enabled: appearance.rightToLeft
    LayoutMirroring.childrenInherit: true
    property string pendingId: "sample"
    property string answer: ""
    property int answers: 0
    ColumnLayout {
        anchors.fill: parent
        ObjectApprovalCard {
            Layout.fillWidth: true
            request: ({id: host.pendingId, path: "/notes".repeat(20), project: "Canvas", projectPath: "/books",
                       reason: "Read this section. ".repeat(24)})
            onDecision: (id, allowed, remember) => {
                host.answer = [id, allowed, remember].join(":")
                host.answers++
            }
        }
        Item { Layout.fillWidth: true; Layout.preferredHeight: 85; objectName: "draft" }
    }
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("ApprovalLayout.qml")));
    std::unique_ptr<QObject> owner(component.create());
    QVERIFY2(owner, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(owner.get());
    QVERIFY(window && QTest::qWaitForWindowExposed(window));
    const auto rect = [&](const QString &name) {
      auto *item = visibleItem(window->contentItem(), name);
      return item ? item->mapRectToScene(item->boundingRect()) : QRectF();
    };
    auto *details = visibleItem(window->contentItem(), "approvalDetails");
    QVERIFY(details &&
            details->property("contentHeight").toReal() > details->height());
    auto *pathText = visibleItem(window->contentItem(), "approvalPath");
    QVERIFY(pathText);
    const auto *paper = pathText->property("background").value<QQuickItem *>();
    const auto *theme =
        engine.singletonInstance<QObject *>("NeverD.Harness", "Theme");
    QVERIFY(theme && paper);
    QCOMPARE(paper->property("color").value<QColor>(),
             theme->property("toolPaper").value<QColor>());
    const auto body = rect("approvalDetails");
    const auto decline = rect("denyAnalysisObject");
    const auto allow = rect("approveAnalysisObject");
    const auto draft = rect("draft");
    QVERIFY(body.isValid() && decline.isValid() && allow.isValid() &&
            draft.isValid());
    QVERIFY(body.bottom() <= decline.top());
    QVERIFY(decline.right() <= allow.left());
    QVERIFY(allow.bottom() <= draft.top());
    QVERIFY(draft.bottom() <= window->height());
    const auto arrow = rect("analysisObjectOptions");
    QVERIFY(arrow.isValid() && arrow.left() == allow.right());
    QCOMPARE(arrow.height(), allow.height());
    const auto press = [&](const QString &name) {
      const auto area = rect(name);
      QVERIFY2(area.isValid(), qPrintable(name));
      QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                        area.center().toPoint());
    };
    const auto choice = [&] { return window->property("answer").toString(); };
    const auto count = [&] { return window->property("answers").toInt(); };
    const auto menuOpen = [&] { return rect("allowThisObject").isValid(); };
    press("approveAnalysisObject");
    QCOMPARE(choice(), "sample:true:false");
    press("denyAnalysisObject");
    QCOMPARE(choice(), "sample:false:false");
    QCOMPARE(count(), 2);
    press("analysisObjectOptions");
    QTRY_VERIFY(menuOpen());
    QCOMPARE(count(), 2);
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!menuOpen());
    QCOMPARE(count(), 2);
    // A request replaced while choosing a scope must not inherit a click.
    press("analysisObjectOptions");
    QTRY_VERIFY(menuOpen());
    window->setProperty("pendingId", "second");
    QTRY_VERIFY(!menuOpen());
    QCOMPARE(count(), 2);
    auto *approval =
        visibleItem(window->contentItem(), "approveAnalysisObject");
    QVERIFY(approval);
    approval->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_Down);
    QTRY_VERIFY(menuOpen());
    QTest::keyClick(window, Qt::Key_Return);
    QTRY_COMPARE(choice(), "second:true:false");
    QTRY_VERIFY(!menuOpen());
    QCOMPARE(count(), 3);
    approval->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_Escape);
    QCOMPARE(choice(), "second:false:false");
    QCOMPARE(count(), 4);
    const auto pressAt = rect("approveAnalysisObject").center().toPoint();
    QTest::mousePress(window, Qt::LeftButton, {}, pressAt);
    window->setProperty("pendingId", "third");
    QTest::mouseRelease(window, Qt::LeftButton, {}, pressAt);
    QCOMPARE(count(), 4);
    // Holding a key after deciding on the previous file must not decide
    // on a new request that just took its place.
    approval->forceActiveFocus();
    for (const auto key : {Qt::Key_Return, Qt::Key_Enter, Qt::Key_Escape}) {
      QKeyEvent repeat(QEvent::KeyPress, key, Qt::NoModifier, {}, true);
      QCoreApplication::sendEvent(window, &repeat);
      QCOMPARE(count(), 4);
    }
    QTest::keyClick(window, Qt::Key_Return);
    QCOMPARE(count(), 5);
    QCOMPARE(choice(), "third:true:false");
    window->resize(860, 395);
    QVERIFY(waitForFrame(*window));
    int expected = count();
    for (const auto &[command, answer] :
         {std::pair{"allowThisObject", "third:true:false"},
          std::pair{"denyThisObject", "third:false:false"},
          std::pair{"allowProjectObjects", "third:true:true"},
          std::pair{"denyProjectObjects", "third:false:true"}}) {
      press("analysisObjectOptions");
      QTRY_VERIFY(menuOpen());
      QVERIFY(waitForFrame(*window));
      QCOMPARE(count(), expected);
      QVERIFY(!rect("analysisObjectOptions").intersects(rect(command)));
      press(command);
      QTRY_VERIFY(!menuOpen());
      QCOMPARE(choice(), answer);
      ++expected;
      QCOMPARE(count(), expected);
    }
    press("approveAnalysisObject");
    QCOMPARE(choice(), "third:true:false");
    auto *card =
        visibleItem(window->contentItem(), "analysisObjectApprovalCard");
    QVERIFY(card);
    const auto prefs = appearance.preferences();
    for (const auto *language : {"de", "fr", "ru", "es", "it", "zh-CN", "zh-TW",
                                 "ja", "ko", "ar", "en"}) {
      auto values = prefs;
      values["language"] = language;
      QCOMPARE(appearance.save(values), QString{});
      engine.retranslate();
      window->resize(300, 398);
      QVERIFY(waitForFrame(*window));
      const auto yes = rect("approveAnalysisObject");
      const auto no = rect("denyAnalysisObject");
      const auto more = rect("analysisObjectOptions");
      QVERIFY2(yes.isValid() && no.isValid() && more.isValid(), language);
      QVERIFY2(!yes.intersects(no) && !more.intersects(yes) &&
                   !more.intersects(no) && rect("approvalDetails").isValid(),
               language);
      const auto area = window->contentItem()->boundingRect();
      QVERIFY2(yes.bottom() <= rect("draft").top() && area.contains(yes) &&
                   area.contains(no) && area.contains(more),
               language);
      QCOMPARE(more.center().x() < yes.center().x(), appearance.rightToLeft());
      press("analysisObjectOptions");
      QTRY_VERIFY(menuOpen());
      QVERIFY(waitForFrame(*window));
      for (const auto *item : {"allowThisObject", "denyThisObject",
                               "allowProjectObjects", "denyProjectObjects"})
        QVERIFY2(area.contains(rect(item)) && rect(item).isValid(), language);
      QTest::keyClick(window, Qt::Key_Escape);
      QTRY_VERIFY(!menuOpen());
      QCOMPARE(rect("approveAnalysisObject"), yes);
      QCOMPARE(rect("denyAnalysisObject"), no);
    }
    QCOMPARE(appearance.save(prefs), QString{});
    engine.retranslate();
    if (qEnvironmentVariableIsSet("NEVERD_HARNESS_UI_CAPTURES")) {
      card->setProperty(
          "request",
          QVariantMap{
              {"id", "preview"},
              {"path",
               R"(C:\Projects\Canvas\out\release\runtime\layout\CanvasText.dll)"},
              {"project", "Canvas"},
              {"projectPath", R"(C:\Projects\Canvas)"},
              {"source", "Canvas.exe"},
              {"reason", "Canvas uses this library to lay out text."}});
      captureSheet(*window, engine, appearance, "approval-once");
      auto preview = prefs;
      preview["language"] = "zh-CN";
      preview["interfacePx"] = 14;
      QCOMPARE(appearance.save(preview), QString{});
      engine.retranslate();
      window->resize(1080, 736);
      QVERIFY(waitForFrame(*window));
      press("analysisObjectOptions");
      QTRY_VERIFY(menuOpen());
      captureSheet(*window, engine, appearance, "approval-options");
    }
  }

  void toolSourcesKeepActionsAndNewArgumentsInView() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    const auto path = QFINDTESTDATA("../ui/ToolCenter.qml");
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
import QtQuick.Controls.Basic
ApplicationWindow {
    id: host
    width: 490; height: 620; visible: true
    property int writes: 0
    ToolCenter {
        id: center
        parent: Overlay.overlay
        backend: QtObject {
            signal gatewayTested(int id, var reply)
            signal backupEncryptionFinished(int id, var reply)
            function manageTools(args) {
                if (args[0] !== "list") {
                    host.writes++
                    return {error: "Read-only fixture"}
                }
                return {gateway: "", providers: [
                    {id: "local_documentation_collection_for_workspace_samples", type: "mcp",
                     command: "/projects/tools/local_docs", enabled: true, agent: true, external: false},
                    {id: "colors", type: "mcp", command: "/projects/tools/colors"},
                    {id: "fonts", type: "mcp", command: "/projects/tools/fonts"},
                    {id: "stencils", type: "mcp", command: "/projects/tools/stencils"}
                ]}
            }
        }
    }
    Component.onCompleted: center.open()
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("SourceLayout.qml")));
    std::unique_ptr<QObject> owner(component.create());
    QVERIFY2(owner, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(owner.get());
    QVERIFY(window && QTest::qWaitForWindowActive(window));
    const auto item = [&](const QString &name) {
      return visibleItem(window->contentItem(), name);
    };
    const auto inside = [](QQuickItem *view, QQuickItem *control) {
      return view && control &&
             view->boundingRect().contains(control->mapRectToItem(
                 view, QRectF(0, 0, control->width(), control->height())));
    };
    auto *list = item("toolSources");
    auto *ask = item("askRemoveTool0");
    QTRY_VERIFY(inside(list, ask) && inside(list, item("toolExternal0")));
    QVERIFY(item("toolSourceName0") &&
            item("toolSourceName0")->property("truncated").toBool());

    // Truncating the ID must not turn adjacent sources into identical
    // screen-reader actions. The cue includes the action and the whole ID.
    const auto source = item("toolSourceName0")->property("text").toString();
    for (auto *action : {ask, item("toolExternal0")}) {
      const auto name =
          QQmlExpression(qmlContext(action), action, "Accessible.name")
              .evaluate()
              .toString();
      QVERIFY(name.contains(source));
      QVERIFY(name.contains(action->property("text").toString()));
    }
    const auto trigger = ask->mapRectToScene(ask->boundingRect());
    // Neither a second Space nor Escape should remove the source or close
    // the dialog. Return focus to the same row's non-destructive trigger.
    ask->forceActiveFocus(Qt::TabFocusReason);
    const auto *theme =
        engine.singletonInstance<QObject *>("NeverD.Harness", "Theme");
    QVERIFY(theme);
    auto prefs = appearance.preferences();
    for (const auto *choice :
         {"light", "hc-dark", "hc-light", "system", "dark"}) {
      prefs["theme"] = choice;
      QCOMPARE(appearance.save(prefs), QString{});
      QCOMPARE(list->parentItem()->property("color").value<QColor>(),
               theme->property("toolPaper").value<QColor>());
      QVERIFY(ask->hasActiveFocus());
    }
    auto *hint =
        item("toolSourceName0")->findChild<QObject *>("toolSourceHint0");
    QVERIFY(hint);
    QTRY_VERIFY(hint->property("visible").toBool());
    QCOMPARE(hint->property("text").toString(), source);
    // The popup lives above the list. Scrolling away its anchor must
    // hide it even while a grant below the title retains keyboard focus.
    const auto start = list->property("contentY").toReal();
    auto *title = item("toolSourceName0");
    const auto bottom =
        title->mapRectToItem(list, title->boundingRect()).bottom();
    list->setProperty("contentY", start + bottom + 1);
    QTRY_VERIFY(!inside(list, title) && inside(list, ask));
    QVERIFY(ask->hasActiveFocus());
    QTRY_VERIFY(!hint->property("visible").toBool());
    list->setProperty("contentY", start);
    QTRY_VERIFY(inside(list, title) && hint->property("visible").toBool());
    for (const auto dismiss : {Qt::Key_Space, Qt::Key_Escape}) {
      QTest::keyClick(window, Qt::Key_Space);
      QTRY_VERIFY(!hint->property("visible").toBool());
      QTRY_VERIFY(inside(list, item("cancelRemoveTool0")) &&
                  item("cancelRemoveTool0")->hasActiveFocus() &&
                  inside(list, item("removeTool0")));
      // Inline confirmation can reflow at the same height as the trigger.
      // The original click position must never become destructive.
      auto *remove = item("removeTool0");
      const auto action = [&] {
        return remove->mapRectToScene(remove->boundingRect());
      };
      QTRY_VERIFY(action().right() <= trigger.left() ||
                  action().left() >= trigger.right());
      QTest::keyClick(window, dismiss);
      QTRY_VERIFY(ask->isVisible() && ask->hasActiveFocus());
      QCOMPARE(owner->property("writes").toInt(), 0);
    }

    // A failed grant must leave the saved check state unchanged.
    auto *external = item("toolExternal0");
    QVERIFY(external && !external->property("checked").toBool());
    external->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_Space);
    QCOMPARE(owner->property("writes").toInt(), 1);
    QVERIFY(!external->property("checked").toBool());

    window->resize(550, 504);
    auto *add = item("addMcpServer");
    QVERIFY(add);
    add->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_Space);
    auto *form = item("toolSourceForm");
    auto *append = item("addToolArgument");
    QVERIFY(form && append);
    for (int i = 0; i < 6; ++i) {
      append->forceActiveFocus(Qt::TabFocusReason);
      QTest::keyClick(window, Qt::Key_Space);
      // Before the first layout, the new editor can still be at (0, 0)
      // and appear to fit next to the old Add button.
      QVERIFY(waitForFrame(*window));
      const auto name = QString("toolArgument%1").arg(i);
      QTRY_VERIFY(inside(form, item(name)) && item(name)->hasActiveFocus() &&
                  inside(form, append));
    }

    // Never leave focus on another Remove, or at the top of the form.
    QTest::keyClick(window, Qt::Key_Tab);
    QTRY_VERIFY(item("removeToolArgument5") &&
                item("removeToolArgument5")->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(!item("toolArgument5") && append->hasActiveFocus() &&
                inside(form, append));
    auto *penultimate = item("removeToolArgument3");
    auto *last = item("toolArgument4");
    QVERIFY(penultimate && last);
    penultimate->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(item("toolArgument3") == last && last->hasActiveFocus() &&
                inside(form, last));
    QCOMPARE(owner->property("writes").toInt(), 1);
  }

  void backupActionsUseTheDialogWidth() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    const auto path = QFINDTESTDATA("../ui/ToolCenter.qml");
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
import QtQuick.Controls.Basic
ApplicationWindow {
    width: 800; height: 620; visible: true
    ToolCenter {
        id: center
        parent: Overlay.overlay
        backend: QtObject {
            signal gatewayTested(int id, var reply)
            signal backupEncryptionFinished(int id, var reply)
            function manageTools(args) {
                if (args[0] === "list") return {providers: [], gateway: ""}
                if (args[0] === "backup-overview")
                    return {clients: [], encrypted: true, defaultRetention: 5, maxRetention: 10}
                throw new Error("Unexpected command")
            }
        }
    }
    Component.onCompleted: { center.open(); center.changePage("backups") }
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("BackupActions.qml")));
    std::unique_ptr<QObject> owner(component.create());
    QVERIFY2(owner, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(owner.get());
    QVERIFY(window && QTest::qWaitForWindowExposed(window));
    const auto item = [&](const QString &name) {
      return visibleItem(window->contentItem(), name);
    };
    auto *keys = item("manageBackupKeys");
    auto *protect = item("encryptBackups");
    auto *restore = item("previewRestore");
    auto *clean = item("previewCleanup");
    auto *back = item("toolCenterBack");
    QVERIFY(keys && protect && restore && clean && back);
    const auto center = [](QQuickItem *button) {
      return button->mapToScene(button->boundingRect().center());
    };
    for (const int width : {800, 410, 800}) {
      window->setWidth(width);
      // The first frame may still show the previous overlay geometry.
      QTRY_VERIFY(back->mapToScene(QPointF()).x() > width / 2 &&
                  center(back).x() + back->width() / 2 <= width);
      if (width == 800) {
        QCOMPARE(center(keys).y(), center(protect).y());
        QCOMPARE(center(restore).y(), center(clean).y());
      }
      QVERIFY(!clean->mapRectToScene(clean->boundingRect())
                   .intersects(back->mapRectToScene(back->boundingRect())));
    }
  }

  void toolCenterRegistersExternalClients() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QHash<QByteArray, QByteArray> saved;
    const auto restore = qScopeGuard([&] {
      for (auto i = saved.cbegin(); i != saved.cend(); ++i)
        i.value().isNull() ? qunsetenv(i.key().constData())
                           : qputenv(i.key().constData(), i.value());
    });
    for (const auto *name :
         {"HOME", "USERPROFILE", "APPDATA", "CODEX_HOME", "CLAUDE_CONFIG_DIR",
          "XDG_CONFIG_HOME", "OPENCODE_CONFIG", "PI_CODING_AGENT_DIR",
          "COPILOT_HOME", "PATH"}) {
      saved.insert(name, qgetenv(name));
      QVERIFY(qputenv(name, directory.path().toUtf8()));
    }
    QVERIFY(qunsetenv("OPENCODE_CONFIG"));
    QVERIFY(qputenv("CODEX_HOME", directory.filePath("codex").toUtf8()));
    QVERIFY(
        qputenv("CLAUDE_CONFIG_DIR", directory.filePath("claude").toUtf8()));
    const auto home = directory.filePath("Harness home");
    WorkspaceClient workspace(home);
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    HarnessAppearance appearance(home, QFont("Sans Serif", 11));
    appearance.refresh();
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    engine.rootContext()->setContextProperty("client", &workspace);
    const auto path = QFINDTESTDATA("../ui/ToolCenter.qml");
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
import QtQuick.Controls.Basic
ApplicationWindow {
    width: 800
    height: 640
    visible: true
    ToolCenter { id: center; backend: client; parent: Overlay.overlay }
    Component.onCompleted: center.open()
}
)",
        QUrl::fromLocalFile(path).resolved(QUrl("ToolCenterTest.qml")));
    std::unique_ptr<QObject> owner(component.create());
    QVERIFY2(owner, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(owner.get());
    QVERIFY(window && QTest::qWaitForWindowExposed(window));
    auto *dialog = owner->findChild<QObject *>("toolCenter");
    QVERIFY(dialog);
    auto click = [&](const QString &name) {
      QTRY_VERIFY(visibleItem(window->contentItem(), name));
      // The dialog, its list and the row grid all reflow on resize.
      // Resolve the button only after the new layout has been rendered.
      QVERIFY(waitForFrame(*window));
      auto *button = visibleItem(window->contentItem(), name);
      QVERIFY2(button && button->width() > 0, qPrintable(name));
      auto center = [&] {
        return button->mapToScene(button->boundingRect().center());
      };
      // A client row can be inside the window but clipped by the list.
      // Scroll just enough to expose the whole button before clicking.
      for (auto *pane = button->parentItem(); pane; pane = pane->parentItem()) {
        const auto scroll = pane->property("contentY");
        if (!scroll.isValid())
          continue;
        QTRY_VERIFY(pane->height() >= button->height());
        const auto top = button->mapToItem(pane, QPointF()).y();
        const auto visible =
            qBound(0.0, top, pane->height() - button->height());
        if (top != visible)
          QVERIFY(
              pane->setProperty("contentY", scroll.toReal() + top - visible));
        // A fractional center inside the last pixel can round outside it.
        QTRY_VERIFY2(pane->boundingRect().contains(
                         button->mapRectToItem(pane, button->boundingRect())),
                     qPrintable(name));
        break;
      }
      QTRY_VERIFY2(window->contentItem()->contains(center()), qPrintable(name));
      QSignalSpy pressed(button, SIGNAL(pressed()));
      QTest::mouseClick(window, Qt::LeftButton, {}, center().toPoint());
      QVERIFY2(!pressed.isEmpty(), qPrintable(name));
      QCoreApplication::processEvents();
    };
    // An empty list should fit its hint and actions, not reserve the
    // full height of the client list.
    QTRY_VERIFY(visibleItem(window->contentItem(), "externalClients"));
    const auto emptyHeight = dialog->property("height").toReal();
    QVERIFY(emptyHeight > 0);
    click("addProcessPlugin");
    auto *manifest = visibleItem(window->contentItem(), "browseTool");
    auto *catalog = visibleItem(window->contentItem(), "browseCatalog");
    QVERIFY(manifest && catalog);
    QVERIFY(manifest->property("glyph") != catalog->property("glyph"));
    QVERIFY(manifest->property("hint") != catalog->property("hint"));
    QCOMPARE(manifest->property("glyphSize"), catalog->property("glyphSize"));
    click("toolCenterBack");
    click("externalClients");
    QTRY_VERIFY(dialog->property("height").toReal() > emptyHeight);
    const auto config = directory.filePath("codex/config.toml");
    QVERIFY(!QFileInfo::exists(config));
    QVERIFY(!QFileInfo::exists(directory.filePath("claude/.claude.json")));
    auto status = [&](const QString &client) {
      return workspace.manageTools({"status", client})
          .value("registration")
          .toString();
    };
    const auto copied = dialog->property("gateway").toString();
    QVERIFY(!copied.isEmpty());
    // The row still shows opencode.json. A new .jsonc file must not
    // silently become the destination of this click.
    QVERIFY(QDir(directory.path()).mkdir("opencode"));
    QFile alternate(directory.filePath("opencode/opencode.jsonc"));
    QVERIFY(alternate.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(alternate.write("{}"), 2);
    alternate.close();
    click("connectopencode");
    QVERIFY(!dialog->property("problem").toString().isEmpty());
    QVERIFY(!QFileInfo::exists(directory.filePath("opencode/opencode.json")));
    QVERIFY(alternate.open(QIODevice::ReadOnly));
    QCOMPARE(alternate.readAll(), QByteArray("{}"));
    alternate.close();
    QVERIFY(alternate.remove());
    click("refreshClients");
    click("connectCodex");
    QVERIFY2(dialog->property("problem").toString().isEmpty(),
             qPrintable(dialog->property("problem").toString()));
    QCOMPARE(status("codex"), "connected");
    QTRY_VERIFY(visibleItem(window->contentItem(), "registrationResult"));
    auto test = [&](const QString &name) {
      click(name);
      QCOMPARE(dialog->property("page").toString(), "probe");
      QTRY_VERIFY(visibleItem(window->contentItem(), "retestClient"));
      QCOMPARE(dialog->property("probe").toMap().value("scope").toString(),
               "not-installed");
      auto *list = visibleItem(window->contentItem(), "discoveredTools");
      QVERIFY(list);
      QCOMPARE(list->property("count").toInt(), 0);
      click("toolCenterBack");
      QCOMPARE(dialog->property("page").toString(), "gateway");
    };
    test("testCodex");
    click("restoreCodex");
    QCOMPARE(dialog->property("page").toString(), "history");
    QCOMPARE(status("codex"), "connected");
    auto *diff = visibleItem(window->contentItem(), "restoreDiff");
    QVERIFY(diff);
    QVERIFY(
        diff->property("text").toString().contains("- [mcp_servers.neverd]"));
    click("toolCenterBack");
    QCOMPARE(status("codex"), "connected");
    click("restoreCodex");
    click("confirmRestore");
    QCOMPARE(status("codex"), "missing");
    QVERIFY(!QFileInfo::exists(config));
    QVERIFY(visibleItem(window->contentItem(), "restoreCodex"));
    click("connectCodex");
    QCOMPARE(status("codex"), "connected");
    for (const auto &client : QStringList{"opencode", "omp"}) {
      click("connect" + client);
      QCOMPARE(status(client), "connected");
      test("test" + client);
      click("disconnect" + client);
      QCOMPARE(status(client), "missing");
    }
    // Simulate wide translations even on a compact desktop. The three
    // actions must wrap rather than push the next client's button offscreen.
    for (const auto *id : {"testCodex", "disconnectCodex", "restoreCodex"}) {
      auto *action = visibleItem(window->contentItem(), id);
      QVERIFY2(action, id);
      action->setImplicitWidth(150);
    }
    window->resize(460, 640);
    click("connectClaude");
    QVERIFY2(QFileInfo::exists(directory.filePath("claude/.claude.json")),
             qPrintable(dialog->property("problem").toString()));
    QVERIFY(dialog->property("problem").toString().isEmpty());
    QVERIFY(!dialog->property("registration").toString().isEmpty());
    QTRY_VERIFY(visibleItem(window->contentItem(), "disconnectClaude"));
    test("testClaude");
    click("disconnectCodex");
    QCOMPARE(status("codex"), "missing");
    QCOMPARE(status("claude-code"), "connected");
    click("disconnectClaude");
    QCOMPARE(status("claude-code"), "missing");
    QVERIFY(dialog->property("problem").toString().isEmpty());
    click("restoreClaude");
    QCOMPARE(status("claude-code"), "missing");
    QVERIFY(diff->property("text").toString().startsWith("+ "));
    auto *picker = visibleItem(window->contentItem(), "backupVersion");
    QVERIFY(picker);
    QCOMPARE(picker->property("count").toInt(), 2);
    auto *confirm = visibleItem(window->contentItem(), "confirmRestore");
    QVERIFY(confirm && confirm->isEnabled());
    picker->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_Down);
    QCOMPARE(picker->property("currentIndex").toInt(), 1);
    QVERIFY(!confirm->isEnabled());
    QVERIFY(diff->property("text").toString().isEmpty());
    QTest::keyClick(window, Qt::Key_Up);
    QVERIFY(confirm->isEnabled());
    click("confirmRestore");
    QCOMPARE(status("claude-code"), "connected");
    click("disconnectClaude");
    QCOMPARE(status("claude-code"), "missing");
    click("restoreClaude");
    QCOMPARE(picker->property("count").toInt(), 4);
    picker->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_Down);
    QTest::keyClick(window, Qt::Key_Down);
    QCOMPARE(picker->property("currentIndex").toInt(), 2);
    click("refreshPreview");
    QCOMPARE(picker->property("currentIndex").toInt(), 2);
    QVERIFY(confirm->isEnabled());
    click("confirmRestore");
    QCOMPARE(status("claude-code"), "connected");

    // History actions have their own confirmation. They never write the
    // client file or implicitly restore the selected snapshot.
    QFile claude(directory.filePath("claude/.claude.json"));
    QVERIFY(claude.open(QIODevice::ReadOnly));
    const auto live = claude.readAll();
    claude.close();
    click("restoreClaude");
    QCOMPARE(picker->property("count").toInt(), 5);
    auto *limit = visibleItem(window->contentItem(), "backupRetention");
    QVERIFY(limit);
    QCOMPARE(limit->property("text").toString(), "10");
    limit->setProperty("text", "4");
    click("saveRetention");
    QVERIFY(!confirm->isVisible());
    QVERIFY(visibleItem(window->contentItem(), "historyConfirmation"));
    click("toolCenterBack");
    QCOMPARE(picker->property("count").toInt(), 5);
    click("saveRetention");
    click("confirmHistoryDelete");
    QCOMPARE(picker->property("count").toInt(), 4);
    QCOMPARE(limit->property("text").toString(), "4");
    picker->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_Down);
    QCOMPARE(picker->property("currentIndex").toInt(), 1);
    click("deleteBackup");
    click("confirmHistoryDelete");
    QCOMPARE(picker->property("count").toInt(), 3);
    click("clearOldBackups");
    click("confirmHistoryDelete");
    QCOMPARE(picker->property("count").toInt(), 1);
    QCOMPARE(limit->property("text").toString(), "4");
    auto *cleanup = visibleItem(window->contentItem(), "clearOldBackups");
    QVERIFY(cleanup && !cleanup->isEnabled());
    click("deleteBackup");
    click("confirmHistoryDelete");
    QCOMPARE(picker->property("count").toInt(), 0);
    QVERIFY(!confirm->isEnabled());
    click("toolCenterBack");
    QVERIFY(claude.open(QIODevice::ReadOnly));
    QCOMPARE(claude.readAll(), live);
    claude.close();

    // Changing settings after the row was drawn must not allow stale removal.
    click("connectCodex");
    QTRY_VERIFY(visibleItem(window->contentItem(), "disconnectCodex"));
    QFile file(config);
    QVERIFY(file.open(QIODevice::Append));
    QVERIFY(file.write("enabled = false\n") > 0);
    file.close();
    click("disconnectCodex");
    QCOMPARE(status("codex"), "disabled");
    QVERIFY(!dialog->property("problem").toString().isEmpty());
    QVERIFY(!visibleItem(window->contentItem(), "disconnectCodex"));
    QVERIFY(!visibleItem(window->contentItem(), "connectCodex"));
    click("restoreCodex");
    QVERIFY(!confirm->isEnabled());
    QVERIFY(diff->property("text").toString().isEmpty());
    click("toolCenterBack");
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto protectedConfig = file.readAll();
    file.close();
    click("backupOverview");
    QCOMPARE(dialog->property("page").toString(), "backups");
    click("encryptBackups");
    QVERIFY(visibleItem(window->contentItem(), "confirmEncryption"));
    QVERIFY(!visibleItem(window->contentItem(), "previewRestore"));
    click("toolCenterBack");
    QVERIFY(visibleItem(window->contentItem(), "encryptBackups"));
    QVERIFY(!workspace.manageTools({"backup-overview"})
                 .value("encrypted")
                 .toBool());
    // Break the policy between review and confirmation. The async result
    // must reach the dialog without ever asking for a real credential.
    click("encryptBackups");
    QFile marker(QDir(home).filePath("client-backups/protection"));
    QVERIFY(marker.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(marker.write("broken"), 6);
    marker.close();
    click("confirmEncryption");
    QTRY_VERIFY(visibleItem(window->contentItem(), "backupBatchNotice"));
    click("refreshBackupOverview");
    auto *protection = visibleItem(window->contentItem(), "encryptBackups");
    QVERIFY(protection && !protection->isEnabled());
    click("manageBackupKeys");
    auto *confirmKey = visibleItem(window->contentItem(), "confirmEncryption");
    QVERIFY(confirmKey && !confirmKey->isEnabled());
    click("toolCenterBack");
    // A missing recovery file fails before any system credential operation.
    QVERIFY(marker.open(QIODevice::WriteOnly | QIODevice::Truncate));
    marker.write(R"({"version":3,"wrapped":"invalid"})");
    marker.close();
    click("refreshBackupOverview");
    click("manageBackupKeys");
    auto *keyPath = visibleItem(window->contentItem(), "backupKeyPath");
    QVERIFY(keyPath && !confirmKey->isEnabled());
    keyPath->setProperty("text", directory.filePath("missing.ndkey"));
    QVERIFY(confirmKey->isEnabled());
    click("confirmEncryption");
    QTRY_VERIFY(visibleItem(window->contentItem(), "backupBatchNotice"));
    QVERIFY(!QFileInfo::exists(directory.filePath("missing.ndkey")));
    QVERIFY(marker.remove());
    click("refreshBackupOverview");
    QVERIFY(protection->isEnabled());
    const auto history = [&](const QString &client, const QString &path) {
      return workspace.manageTools({"history", client, path});
    };
    const auto initial = history("codex", config);
    QVERIFY(initial.value("versions").toList().size() > 2);
    auto *totals = visibleItem(window->contentItem(), "backupTotals");
    QVERIFY(totals && !totals->property("text").toString().isEmpty());
    auto *clear = visibleItem(window->contentItem(), "previewCleanup");
    QVERIFY(clear && !clear->isEnabled());
    // A protected client stays in the preview but never participates in
    // the write. Choose a different snapshot for Claude and cancel once.
    auto *previewRestore = visibleItem(window->contentItem(), "previewRestore");
    QVERIFY(previewRestore && !previewRestore->isEnabled());
    for (const auto &action :
         QStringList{"disconnect", "connect", "disconnect"})
      workspace.manageTools({action, "claude-code"});
    click("refreshBackupOverview");
    click("selectBackup-codex");
    click("selectBackup-claude-code");
    QVERIFY(previewRestore->isEnabled());
    auto *choice =
        visibleItem(window->contentItem(), "restoreVersion-claude-code");
    QVERIFY(choice);
    QCOMPARE(choice->property("count").toInt(), 3);
    choice->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_Down);
    QCOMPARE(choice->property("currentIndex").toInt(), 1);
    click("previewRestore");
    auto *apply = visibleItem(window->contentItem(), "confirmBackupBatch");
    QVERIFY(apply && !apply->isEnabled());
    QVERIFY(visibleItem(window->contentItem(), "restoreStatus-codex"));
    QVERIFY(!visibleItem(window->contentItem(), "batchDiff-codex"));
    QVERIFY(!visibleItem(window->contentItem(), "batchDiff-claude-code"));
    click("toolCenterBack");
    choice = visibleItem(window->contentItem(), "restoreVersion-claude-code");
    QVERIFY(choice);
    QCOMPARE(choice->property("currentIndex").toInt(), 1);
    choice->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_Down);
    QCOMPARE(choice->property("currentIndex").toInt(), 2);
    click("previewRestore");
    QVERIFY(apply->isEnabled());
    auto *addition =
        visibleItem(window->contentItem(), "batchDiff-claude-code");
    QVERIFY(addition && addition->property("text").toString().startsWith("+ "));
    QCOMPARE(status("claude-code"), "missing");
    click("confirmBackupBatch");
    QCOMPARE(status("claude-code"), "connected");
    QCOMPARE(status("codex"), "disabled");
    QCOMPARE(history("codex", config), initial);
    QVERIFY(visibleItem(window->contentItem(), "restoreStatus-codex"));
    QVERIFY(visibleItem(window->contentItem(), "restoreStatus-claude-code"));
    QVERIFY(visibleItem(window->contentItem(), "backupBatchNotice"));
    QVERIFY(!previewRestore->isEnabled());
    // A later, independent batch must not turn Undo into "restore latest".
    const auto openPath = directory.filePath("opencode/opencode.json");
    const auto ompPath = directory.filePath("mcp.json");
    const auto latest = [&](const QString &client, const QString &path) {
      return history(client, path)
          .value("versions")
          .toList()
          .value(0)
          .toMap()
          .value("id")
          .toString();
    };
    const auto plan = workspace.manageTools(
        {"preview-backups", "restore", "opencode", openPath,
         latest("opencode", openPath), "omp", ompPath, latest("omp", ompPath)});
    const auto another =
        workspace.manageTools(QStringList{"apply-backups", "restore",
                                          plan.value("revision").toString()} +
                              plan.value("decisions").toStringList());
    QCOMPARE(another.value("updated").toInt(), 2);
    click("refreshBackupOverview");
    click("restoreHistory");
    click("selectAllUndo");
    click("undoClient-omp");
    click("previewUndo");
    QVERIFY(visibleItem(window->contentItem(), "batchDiff-omp"));
    QVERIFY(!visibleItem(window->contentItem(), "batchDiff-opencode"));
    click("toolCenterBack");
    click("previewUndo");
    click("confirmBackupBatch");
    QCOMPARE(status("omp"), "missing");
    QCOMPARE(status("opencode"), "connected");
    click("restoreHistory");
    auto *batches = visibleItem(window->contentItem(), "restoreBatchPicker");
    QVERIFY(batches);
    QCOMPARE(batches->property("count").toInt(), 2);
    batches->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_Down);
    QCOMPARE(batches->property("currentIndex").toInt(), 1);
    auto *excluded = visibleItem(window->contentItem(), "undoClient-codex");
    QVERIFY(excluded && !excluded->isEnabled());
    auto *previewUndo = visibleItem(window->contentItem(), "previewUndo");
    QVERIFY(previewUndo && previewUndo->isEnabled());
    click("undoClient-claude-code");
    QVERIFY(!previewUndo->isEnabled());
    click("undoClient-claude-code");
    QVERIFY(previewUndo->isEnabled());
    click("previewUndo");
    QVERIFY(!visibleItem(window->contentItem(), "restoreStatus-codex"));
    auto *removal = visibleItem(window->contentItem(), "batchDiff-claude-code");
    QVERIFY(removal && removal->property("text").toString().startsWith("- "));
    click("toolCenterBack");
    QCOMPARE(batches->property("currentIndex").toInt(), 1);
    QCOMPARE(status("claude-code"), "connected");
    click("previewUndo");
    click("confirmBackupBatch");
    QCOMPARE(status("claude-code"), "missing");
    QCOMPARE(status("opencode"), "connected");
    QCOMPARE(history("codex", config), initial);
    click("restoreHistory");
    batches->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_Down);
    auto *undo = visibleItem(window->contentItem(), "previewUndo");
    QVERIFY(undo && !undo->isEnabled());
    click("toolCenterBack");
    click("selectAllBackups");
    QVERIFY(clear->isEnabled());
    click("previewCleanup");
    QTRY_VERIFY(visibleItem(window->contentItem(), "confirmBackupBatch"));
    QCOMPARE(history("codex", config), initial);
    click("toolCenterBack");
    QCOMPARE(history("codex", config), initial);
    click("selectAllBackups");
    QVERIFY(!clear->isEnabled());
    click("selectBackup-codex");
    click("selectBackup-claude-code");
    auto *batchLimit = visibleItem(window->contentItem(), "batchRetention");
    QVERIFY(batchLimit);
    batchLimit->setProperty("text", "2");
    click("previewRetention");
    QCOMPARE(history("codex", config), initial);
    click("confirmBackupBatch");
    QCOMPARE(history("codex", config).value("versions").toList().size(), 2);
    QCOMPARE(
        history("claude-code", claude.fileName()).value("retention").toInt(),
        2);
    click("selectBackup-codex");
    click("previewCleanup");
    click("confirmBackupBatch");
    QCOMPARE(history("codex", config).value("versions").toList().size(), 1);
    click("toolCenterBack");
    QCOMPARE(dialog->property("page").toString(), "gateway");
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), protectedConfig);
    file.close();
    QVERIFY(file.remove());
    click("refreshClients");
    QTRY_VERIFY(visibleItem(window->contentItem(), "connectCodex"));
    QVERIFY(dialog->property("problem").toString().isEmpty());
    QCOMPARE(dialog->property("gateway").toString(), copied);
  }

  void sidebarCommandsStayReadableAtLargeSizes() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    WorkspaceClient workspace(directory.path());
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("workspaceBackend", &workspace);
    const auto path = QFINDTESTDATA("../ui/ProjectSidebar.qml");
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
import QtQuick.Controls.Basic
ApplicationWindow {
    width: 520
    height: 640
    font: appearance.interfaceFont
    ProjectSidebar {
        objectName: "rail"
        width: 232
        height: parent.height
        backend: workspaceBackend
    }
}
)",
        QUrl::fromLocalFile(QFileInfo(path).absolutePath() + "/RailTest.qml"));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window);
    window->show();
    QVERIFY(waitForFrame(*window));
    auto *sidebar = visibleItem(window->contentItem(), "rail");
    QVERIFY(sidebar);
    auto prefs = appearance.preferences();
    for (const auto *language : {"de", "fr", "ru", "en", "es", "it", "zh-CN",
                                 "zh-TW", "ja", "ko", "ar"}) {
      prefs["language"] = language;
      for (const auto &[width, pixels] :
           {std::pair{200, 28}, std::pair{232, 28}, std::pair{520, 28},
            std::pair{520, 16}}) {
        prefs["interfacePx"] = pixels;
        QCOMPARE(appearance.save(prefs), QString{});
        engine.retranslate();
        sidebar->setWidth(width);
        QVERIFY(waitForFrame(*window));
        for (const auto *name :
             {"sidebarNewProject", "sidebarOpenProject", "sidebarSettings"}) {
          auto *button = visibleItem(sidebar, name);
          QVERIFY2(button, name);
          auto *body = button->property("contentItem").value<QQuickItem *>();
          QVERIFY(body && !body->childItems().isEmpty());
          const auto *label = body->childItems().last();
          const auto text = button->property("text").toString();
          const auto hint = button->property("hint").toString();
          QVERIFY(!hint.isEmpty());
          QVERIFY2(
              text.isEmpty() || !label->property("truncated").toBool(),
              qPrintable(
                  QString("%1 / %2 / %3").arg(language).arg(width).arg(text)));
          if (button->objectName() != "sidebarSettings")
            QVERIFY(!text.isEmpty());
          if (pixels == 16)
            QCOMPARE(text, hint);
          QCOMPARE(QQmlExpression(qmlContext(button), button, "Accessible.name")
                       .evaluate()
                       .toString(),
                   hint);
        }
      }
    }
  }

  void projectTreeFoldsObjectsAndConversationsSeparately() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/ProjectSidebar.qml");
    QVERIFY(!path.isEmpty());
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
import NeverD.Harness
ProjectSidebar {
    property color activeFill: Theme.rowSelected
    property color hoverFill: Theme.chip
    function switchCounts() {
        const p = backend.projects[0]
        backend.projects = [Object.assign({}, p, {
            sessions: p.sessions.slice(0,1),
            objects: p.objects.concat({id:"b",name:"other.dll",path:"/other.dll"})
        })]
    }
    width: 232
    height: 680
    property string action: ""
    onSessionMenuRequested: (projectId, sessionId, title, busy, origin) => {
        action = projectId + "/" + sessionId + "/" + title + "/" + busy
    }
    backend: QtObject {
        property string activeId: "p"
        property string selectedObjectId: "sample"
        property var activeProject: ({sessionId: "second"})
        property var analysisObjectApprovals: []
        property var unavailableProjects: []
        property var projects: [{id:"p", name:"Study", directory:"/project",
            objects:[{id:"sample",name:"sample.dll",path:"/sample.dll",scriptLanguage:"cil"}],
            sessions:[{id:"second",title:"New topic",running:true},{id:"",title:"Original"}]}]
        function createSession(id) { action = "new:" + id; return true }
        function selectSession(id, session) { action = id + ":" + session; return true }
    }
}
)",
        QUrl::fromLocalFile(QFileInfo(path).absolutePath() + "/TreeTest.qml"));
    QQuickWindow window;
    window.resize(232, 680);
    std::unique_ptr<QObject> tree(component.create());
    QVERIFY2(tree, qPrintable(component.errorString()));
    auto *root = qobject_cast<QQuickItem *>(tree.get());
    QVERIFY(root);
    root->setParentItem(window.contentItem());
    window.show();
    const auto find = [root](const QString &name) {
      return visibleItem(root, name);
    };
    const auto click = [&](const QString &name) {
      auto *item = find(name);
      QVERIFY2(item, qPrintable(name));
      const auto center = item->mapToScene(item->boundingRect().center());
      QTest::mouseClick(&window, Qt::LeftButton, {}, center.toPoint());
      QCoreApplication::processEvents();
    };
    QCoreApplication::processEvents();
    QVERIFY(find("objects:p"));
    QVERIFY(find("object:sample"));
    QCOMPARE(find("object:sample")->property("glyph").toString(), "_asm");
    QVERIFY(find("session:second"));
    const auto checkHeading = [&](const QString &name, int count) {
      auto *item = find(name);
      QVERIFY(item);
      const auto label = item->property("text").toString();
      QCOMPARE(item->property("hint").toString(), label);
      QCOMPARE(QQmlExpression(qmlContext(item), item, "Accessible.name")
                   .evaluate()
                   .toString(),
               label + " (" + QString::number(count) + ")");
      for (const auto *peer : item->parentItem()->childItems())
        QVERIFY(!peer->isVisible() ||
                peer->property("text").toString() != QString::number(count));
    };
    checkHeading("objects:p", 1);
    checkHeading("sessions:p", 2);
    for (const auto *name : {"sidebarNewProject", "sidebarOpenProject",
                             "addObject:p", "newSession:p", "showShortcuts"})
      checkCommandInk(window, engine, find(name));
    const auto *theme =
        engine.singletonInstance<QObject *>("NeverD.Harness", "Theme");
    QVERIFY(theme);
    QVERIFY(find("session:"));
    QCOMPARE(find("session:")->property("glyphColor"),
             theme->property("secondary"));
    QCOMPARE(find("session:second")->property("glyphColor"),
             theme->property("navigationInk"));
    QVERIFY(find("addObject:p") && find("newSession:p"));
    QCOMPARE(find("addObject:p")->mapToScene(QPointF()).x(),
             find("newSession:p")->mapToScene(QPointF()).x());
    // An object and a conversation can stay active together. Both use
    // the quiet navigation fill even as counts change.
    for (const auto *id : {"object:sample", "session:second"}) {
      auto *row = find(id);
      QVERIFY(row->property("selected").toBool());
      auto *face = visibleItem(row, "sidebarRowFace");
      QVERIFY(face);
      QTRY_COMPARE(face->property("color").value<QColor>(),
                   tree->property("activeFill").value<QColor>());
    }
    auto *spinner = find("sessionSpinner");
    QVERIFY(spinner);
    QVERIFY(!find("session:second")->property("marked").toBool());
    if (appearance.highContrast() ||
        QGuiApplication::styleHints()->accessibility()->motionPreference() ==
            Qt::MotionPreference::ReducedMotion)
      QCOMPARE(spinner->rotation(), 0);
    else
      QTRY_VERIFY(spinner->rotation() != 0);
    click("objects:p");
    QTRY_VERIFY(!find("object:sample"));
    QVERIFY(find("session:second"));
    auto *chat = find("session:");
    QVERIFY(chat);
    QTest::mouseClick(
        &window, Qt::RightButton, {},
        chat->mapToScene(chat->boundingRect().center()).toPoint());
    QTRY_COMPARE(tree->property("action").toString(), "p//Original/false");
    // The leading glyph is inside the same target as the title.
    const QPointF glyph(chat->property("indent").toReal() + 16,
                        chat->height() / 2);
    const auto point = chat->mapToScene(glyph).toPoint();
    auto *face = visibleItem(chat, "sidebarRowFace");
    QVERIFY(face);
    QTest::mouseMove(&window, point);
    QTRY_VERIFY(chat->property("engaged").toBool());
    QCOMPARE(chat->property("glyphColor"), theme->property("text"));
    QTest::mousePress(&window, Qt::LeftButton, {}, point);
    QCOMPARE(face->property("color"), tree->property("hoverFill"));
    QTest::mouseRelease(&window, Qt::LeftButton, {}, point);
    QCOMPARE(tree->property("action").toString(), "p:");
    click("session:second");
    QCOMPARE(tree->property("action").toString(), "p:second");
    click("session:");
    QCOMPARE(tree->property("action").toString(), "p:");
    click("sessions:p");
    QTRY_VERIFY(!find("session:second"));
    click("objects:p");
    QTRY_VERIFY(find("object:sample"));
    QVERIFY(!find("session:second"));
    click("newSession:p");
    QCOMPARE(tree->property("action").toString(), "new:p");
    QTRY_VERIFY(find("session:second"));
    QVERIFY(QMetaObject::invokeMethod(root, "switchCounts"));
    QTRY_VERIFY(find("object:b"));
    checkHeading("objects:p", 2);
    checkHeading("sessions:p", 1);
    // A busy conversation remains identifiable without continuous rotation.
    auto prefs = appearance.preferences();
    prefs["theme"] = "hc-light";
    QCOMPARE(appearance.save(prefs), QString{});
    QVERIFY(waitForFrame(window));
    spinner = find("sessionSpinner");
    QVERIFY(spinner);
    QCOMPARE(spinner->property("name").toString(), "sync");
    QCOMPARE(spinner->rotation(), 0);
    // Folding changes the shape, not which project is active.
    auto *project = find("project:p");
    QVERIFY(project);
    const auto folder =
        appearance.chromeColor("IconFolder", appearance.themeMode());
    QCOMPARE(project->property("glyph").toString(), "open");
    QCOMPARE(project->property("glyphColor").value<QColor>(), folder);
    QVERIFY(QMetaObject::invokeMethod(project, "foldRequested"));
    QTRY_VERIFY(!find("objects:p"));
    QCOMPARE(project->property("glyph").toString(), "folder");
    QCOMPARE(project->property("glyphColor").value<QColor>(), folder);
  }

  void workspaceSettingsNavigationAndArchiveActions() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/ProjectSidebar.qml");
    QQmlComponent component(&engine);
    component.setData(R"(
import QtQuick
import QtQuick.Controls.Basic
ApplicationWindow {
    id: host
    width: 840
    height: 600
    property string action: ""
    property QtObject updates: QtObject {
        objectName: "updatesTestBackend"
        property bool autoCheck: false
        property string channel: "stable"
        property string currentReleaseId: "1.2.3"
        property bool busy: false
        function setChannel(value) { channel = value }
    }
    function reopen() { sheet.open() }
    WorkspaceSettings {
        id: sheet
        width: host.width
        height: host.height
        appWindow: host
        frame: ({shadowMargin: 10, maximized: false})
        backend: QtObject {
            property bool sharing: false
            property bool useMemory: true
            property bool generateMemory: false
            property bool autoAddAnalysisObjects: false
            property var savedPrompts: ({
                global: {text: "", replace: false},
                project: {text: "", replace: false},
                session: {text: "", replace: false}
            })
            readonly property string additionalInstructions: savedPrompts.global.text
            property string activeId: "p"
            property var activeProject: ({id: "p", name: "Sample", directory: "/study",
                objectApprovalMode: "inherit", sessionId: "", sessionTitle: "Review the notes"})
            function updateProjectWorkspaceSettings(share, light, path, autoAdd, id, mode) {
                if (busy || id !== activeId) return false
                autoAddAnalysisObjects = autoAdd
                activeProject = Object.assign({}, activeProject, {objectApprovalMode: mode})
                return true
            }
            function promptSettings() {
                return Object.assign({projectId: activeId, sessionId: activeProject.sessionId,
                                      projectName: activeProject.name, sessionTitle: activeProject.sessionTitle},
                                     savedPrompts)
            }
            function updatePromptSettings(changes) {
                if (busy) return false
                const group = changes.targets?.[activeId]
                savedPrompts = {
                    global: changes.global || savedPrompts.global,
                    project: group?.project || savedPrompts.project,
                    session: group?.sessions?.[activeProject.sessionId] || savedPrompts.session
                }
                return true
            }
            property string dataDirectory: "workspace-data"
            objectName: "generalBackend"
            property string toolAccess: "full"
            property bool busy: false
            function updateToolAccess(value) {
                if (busy) return false
                toolAccess = value
                return true
            }
            property string guiPath: ""
            property var modelSettings: ({model:"Test"})
            property var projects: [{id:"p",name:"Sample",directory:"/study",
                archived:[{id:"legacy",title:"Original question"}]}]
            function restoreSession(project, id) { host.action = "restore:" + project + "/" + id; return true }
        }
        onExportRequested: (projectId, sessionId) => host.action = "export:" + projectId + "/" + sessionId
        onDeleteRequested: (projectId, sessionId, title) => host.action = "confirm:" + projectId + "/" + sessionId
    }
}
)",
                      QUrl::fromLocalFile(QFileInfo(path).absolutePath() +
                                          "/SettingsTest.qml"));
    std::unique_ptr<QObject> window(component.create());
    QVERIFY2(window, qPrintable(component.errorString()));
    auto *view = qobject_cast<QQuickWindow *>(window.get());
    QVERIFY(view);
    view->show();
    QVERIFY(QTest::qWaitForWindowActive(view));
    QVERIFY(QMetaObject::invokeMethod(window.get(), "reopen"));
    const auto find = [view](const QString &name) {
      return visibleItem(view->contentItem(), name);
    };
    const auto click = [&](const QString &name) {
      auto *item = find(name);
      QVERIFY2(item, qPrintable(name));
      const auto center = item->mapToScene(item->boundingRect().center());
      QTest::mouseClick(view, Qt::LeftButton, {}, center.toPoint());
      QCoreApplication::processEvents();
    };
    QTRY_VERIFY(find("settingsSearch"));
    auto *projectMode = find("settingsProjectObjectApproval");
    auto *globalMode = find("settingsObjectApproval");
    QVERIFY(projectMode && globalMode);
    QCOMPARE(projectMode->property("currentIndex").toInt(), 0);
    QCOMPARE(globalMode->property("currentIndex").toInt(), 0);
    QVERIFY(projectMode->setProperty("currentIndex", 2));
    QVERIFY(find("saveWorkspaceSettings")->isEnabled());
    auto *followUp = find("settingsFollowUp");
    QVERIFY(followUp);
    QCOMPARE(followUp->property("currentIndex").toInt(), 0);
    QCOMPARE(appearance.preferences()["followUp"], "queue");
    QVERIFY(followUp->setProperty("currentIndex", 1));
    QVERIFY(find("saveWorkspaceSettings")->isEnabled());
    click("cancelWorkspaceSettings");
    QTRY_VERIFY(!find("settingsSearch"));
    QCOMPARE(appearance.preferences()["followUp"], "queue");
    QVERIFY(QMetaObject::invokeMethod(window.get(), "reopen"));
    QTRY_COMPARE(followUp->property("currentIndex").toInt(), 0);
    QCOMPARE(projectMode->property("currentIndex").toInt(), 0);
    // The popup can already be visible while the choices still have zero width.
    QVERIFY(waitForFrame(*view));
    QVERIFY(followUp->width() > 0);
    click("settingsFollowUp");
    QTest::keyClick(view, Qt::Key_End);
    QTRY_COMPARE(followUp->property("highlightedIndex").toInt(), 1);
    QTest::keyClick(view, Qt::Key_Return);
    QTRY_COMPARE(followUp->property("currentIndex").toInt(), 1);
    click("saveWorkspaceSettings");
    QTRY_VERIFY(!find("settingsSearch"));
    HarnessAppearance reopened(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(reopened.preferences()["followUp"], "steer");
    QVERIFY(QMetaObject::invokeMethod(window.get(), "reopen"));
    QTRY_VERIFY(find("settingsSearch"));
    QCOMPARE(followUp->property("currentIndex").toInt(), 1);
    auto *access = find("toolAccessButton");
    auto *backend = window->findChild<QObject *>("generalBackend");
    QVERIFY(access && backend);
    const auto mode = [&] {
      return backend->property("activeProject")
          .toMap()["objectApprovalMode"]
          .toString();
    };
    QVERIFY(projectMode->setProperty("currentIndex", 3));
    backend->setProperty("busy", true);
    click("saveWorkspaceSettings");
    QVERIFY(find("settingsSearch"));
    QCOMPARE(mode(), "inherit");
    backend->setProperty("busy", false);
    click("saveWorkspaceSettings");
    QTRY_VERIFY(!find("settingsSearch"));
    QCOMPARE(mode(), "deny");
    QVERIFY(QMetaObject::invokeMethod(window.get(), "reopen"));
    QTRY_VERIFY(find("settingsSearch"));
    QCOMPARE(projectMode->property("currentIndex").toInt(), 3);
    QCOMPARE(globalMode->property("currentIndex").toInt(), 0);
    // A language refresh replaces the labels, not the saved permission or
    // choices the user has not yet applied. Check nonzero rows in each list.
    {
      auto *channel = find("settingsUpdateChannel");
      QVERIFY(channel && channel->setProperty("currentIndex", 1));
      QVERIFY(globalMode->setProperty("currentIndex", 1));
      const auto original = appearance.preferences();
      for (const auto *language : {"zh-CN", "ar", "de", "en"}) {
        auto translated = original;
        translated["language"] = language;
        QCOMPARE(appearance.save(translated), QString{});
        engine.retranslate();
        QVERIFY(waitForFrame(*view));
        QCOMPARE(globalMode->property("currentIndex").toInt(), 1);
        QCOMPARE(projectMode->property("currentIndex").toInt(), 3);
        QCOMPARE(projectMode->property("currentText").toString(),
                 QCoreApplication::translate("WorkspaceSettings",
                                             "Decline automatically"));
        QCOMPARE(channel->property("currentIndex").toInt(), 1);
        QCOMPARE(followUp->property("currentIndex").toInt(), 1);
        QCOMPARE(mode(), "deny");
      }
      QCOMPARE(appearance.save(original), QString{});
      engine.retranslate();
      QVERIFY(channel->setProperty("currentIndex", 0));
      QVERIFY(globalMode->setProperty("currentIndex", 0));
    }
    QVERIFY(waitForFrame(*view));
    captureSheet(*view, engine, appearance, "approval-settings");
    QCOMPARE(projectMode->property("currentIndex").toInt(), 3);
    const auto choose = [&] {
      QVERIFY(QMetaObject::invokeMethod(access, "chosen",
                                        Q_ARG(QString, "read-only")));
      QCOMPARE(access->property("mode").toString(), "read-only");
    };
    auto *updates = window->findChild<QObject *>("updatesTestBackend");
    auto *channel = find("settingsUpdateChannel");
    auto *startup = find("settingsAutoCheckUpdates");
    QVERIFY(updates && channel && startup);
    const auto changeUpdates = [&] {
      QCOMPARE(channel->property("currentIndex").toInt(), 0);
      QVERIFY(!startup->property("checked").toBool());
      QVERIFY(channel->setProperty("currentIndex", 1));
      QVERIFY(QMetaObject::invokeMethod(channel, "activated", Q_ARG(int, 1)));
      QVERIFY(startup->setProperty("checked", true));
      QVERIFY(!updates->property("autoCheck").toBool());
      QCOMPARE(updates->property("channel").toString(), "stable");
    };
    changeUpdates();
    choose();
    click("cancelWorkspaceSettings");
    QTRY_VERIFY(!find("settingsSearch"));
    QCOMPARE(backend->property("toolAccess").toString(), "full");
    QVERIFY(QMetaObject::invokeMethod(window.get(), "reopen"));
    QTRY_COMPARE(access->property("mode").toString(), "full");
    changeUpdates();
    choose();
    backend->setProperty("busy", true);
    click("saveWorkspaceSettings");
    QVERIFY(find("settingsSearch"));
    QCOMPARE(backend->property("toolAccess").toString(), "full");
    QVERIFY(!updates->property("autoCheck").toBool());
    QCOMPARE(updates->property("channel").toString(), "stable");
    backend->setProperty("busy", false);
    click("saveWorkspaceSettings");
    QTRY_VERIFY(!find("settingsSearch"));
    QCOMPARE(backend->property("toolAccess").toString(), "read-only");
    QVERIFY(updates->property("autoCheck").toBool());
    QCOMPARE(updates->property("channel").toString(), "nightly");
    QVERIFY(QMetaObject::invokeMethod(window.get(), "reopen"));
    QTRY_VERIFY(find("settingsSearch"));
    auto *general = find("settingsGeneral");
    QVERIFY(general);
    // With no vertical overflow, the active row and search share both edges.
    QTRY_COMPARE(general->width(), find("settingsSearch")->width());
    const auto navFont = [&] {
      return general->property("font").value<QFont>();
    };
    const auto selected = navFont();
    const auto selectedHeight = general->height();
    const auto selectedInk = general->property("foreground");
    QVERIFY(general->property("checked").toBool());
    const auto *theme =
        engine.singletonInstance<QObject *>("NeverD.Harness", "Theme");
    QVERIFY(theme);
    const auto selectedMark = theme->property(
        appearance.highContrast() ? "rowSelectedText" : "navigationInk");
    checkButtonInk(general, selectedMark);
    auto *save = find("saveWorkspaceSettings");
    QVERIFY(save);
    QTRY_VERIFY(save->width() > 0 &&
                save->mapToScene(QPointF(save->width(), 0)).x() <
                    view->width() - 10);
    auto *look = find("settingsAppearance");
    QVERIFY(look);
    checkButtonInk(look, theme->property("secondary"));
    look->setProperty("hoverEnabled", true);
    auto *selectedFace = general->property("background").value<QQuickItem *>();
    auto *face = look->property("background").value<QQuickItem *>();
    QVERIFY(selectedFace && face);
    const auto activeFill = selectedFace->property("color");
    // Check both changing sections and pressing the active one. A
    // settled screenshot misses a flash during the transition.
    QVERIFY(waitForFrame(*view));
    for (int i = 0; i < 2; ++i) {
      const auto center =
          look->mapToScene(look->boundingRect().center()).toPoint();
      QTest::mouseMove(view, center);
      QTRY_VERIFY(look->property("hovered").toBool());
      const auto mark = i == 0 ? theme->property("text") : selectedMark;
      checkButtonInk(look, mark);
      const auto fill = face->property("color");
      QTest::mousePress(view, Qt::LeftButton, {}, center);
      QVERIFY(waitForFrame(*view));
      QVERIFY(look->property("down").toBool());
      QCOMPARE(face->property("color"), fill);
      checkButtonInk(look, mark);
      QTest::mouseRelease(view, Qt::LeftButton, {}, center);
      QCOMPARE(face->property("color"), activeFill);
    }
    QTRY_VERIFY(find("harnessLanguage"));
    checkButtonInk(look, selectedMark);
    checkButtonInk(general, theme->property("secondary"));
    // Browse without committing: Escape dismisses only the list.
    auto *colors = find("harnessTheme");
    auto *sample = find("appearancePreview");
    QVERIFY(colors && sample);
    const int initial = colors->property("currentIndex").toInt();
    const auto original = sample->property("mode");
    const auto saved = appearance.preferences();
    click("harnessTheme");
    QTest::keyClick(view, Qt::Key_End);
    QTRY_COMPARE(colors->property("highlightedIndex").toInt(), 5);
    QCOMPARE(sample->property("mode").toInt(), 3);
    QCOMPARE(colors->property("currentIndex").toInt(), initial);
    QCOMPARE(appearance.preferences(), saved);
    QTest::keyClick(view, Qt::Key_Escape);
    QTRY_COMPARE(sample->property("mode"), original);
    QCOMPARE(colors->property("currentIndex").toInt(), initial);
    QVERIFY(find("harnessTheme"));
    QVERIFY(!general->property("checked").toBool());
    // Weight and ink move to the active title. Neither the target nor
    // its glyph moves when the user selects a different section.
    QVERIFY(navFont().weight() < selected.weight());
    QCOMPARE(look->property("font").value<QFont>().weight(), selected.weight());
    QCOMPARE(look->property("foreground"), selectedInk);
    QCOMPARE(general->height(), selectedHeight);
    QCOMPARE(navFont().pointSizeF(), selected.pointSizeF());
    click("settingsMemory");
    QTRY_VERIFY(!find("harnessLanguage"));
    checkButtonInk(find("settingsMemory"), selectedMark);
    QTest::keyClick(view, Qt::Key_F, Qt::ControlModifier);
    QTRY_VERIFY(find("settingsSearch")->hasActiveFocus());
    find("settingsSearch")->setProperty("text", "archiv");
    QTRY_VERIFY(!find("settingsAppearance"));
    click("clearSearch");
    QTRY_VERIFY(find("settingsAppearance"));
    QTRY_VERIFY(find("settingsSearch")->hasActiveFocus());
    QTest::keyClick(view, Qt::Key_Up);
    QTRY_VERIFY(find("additionalInstructions"));
    QVERIFY(find("settingsSearch")->hasActiveFocus());
    checkButtonInk(find("settingsPrompt"), selectedMark);
    QTest::keyClick(view, Qt::Key_Up);
    QTRY_VERIFY(find("harnessLanguage"));
    find("settingsSearch")->setProperty("text", "archiv");
    QTRY_VERIFY(!find("settingsAppearance"));
    click("settingsArchive");
    QTRY_VERIFY(find("restoreConversation"));
    checkButtonInk(find("settingsArchive"), selectedMark);
    auto *restore = find("restoreConversation");
    auto *remove = find("deleteConversation");
    QVERIFY(restore && remove);
    checkButtonInk(
        restore, appearance.chromeColor("RowIconList", appearance.themeMode()));
    checkButtonInk(remove,
                   appearance.chromeColor("IconError", appearance.themeMode()));
    QVERIFY(!find("saveWorkspaceSettings"));
    click("exportConversation");
    QCOMPARE(window->property("action").toString(), "export:p/legacy");
    click("deleteConversation");
    QCOMPARE(window->property("action").toString(), "confirm:p/legacy");
    click("restoreConversation");
    QCOMPARE(window->property("action").toString(), "restore:p/legacy");
    QTest::keyClick(view, Qt::Key_Escape);
    QTRY_VERIFY(!find("settingsSearch"));

    // Saving is explicit. Changing pages keeps the draft, Cancel discards it.
    const auto openPrompt = [&] {
      QVERIFY(QMetaObject::invokeMethod(window.get(), "reopen"));
      QTRY_VERIFY(find("settingsSearch"));
      find("settingsSearch")->setProperty("text", "prompt");
      QTRY_VERIFY(find("settingsPrompt") && !find("settingsArchive"));
      QVERIFY(waitForFrame(*view));
      find("settingsSearch")->forceActiveFocus();
      QTest::keyClick(view, Qt::Key_Return);
      QTRY_VERIFY(find("additionalInstructions"));
      QVERIFY(find("additionalInstructions")->hasActiveFocus());
      click("clearSearch");
      QVERIFY(waitForFrame(*view));
    };
    const QString extra = QStringLiteral("Cite evidence.\n先说结论。");
    openPrompt();
    auto *editor = find("additionalInstructions");
    QVERIFY(editor);
    QVERIFY(editor->property("text").toString().isEmpty());
    QVERIFY(!find("restoreWorkspaceDefaults"));
    QVERIFY(find("restorePromptInstructions"));
    QVERIFY(!find("restorePromptInstructions")->isEnabled());
    auto *paper = find("promptPaper");
    auto *notice = find("promptDisclosure");
    QVERIFY(paper && notice);
    const auto bounds = [](QQuickItem *item) {
      return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
    };
    captureSheet(*view, engine, appearance, "settings-prompt");
    const auto emptyPaper = bounds(paper);
    QCOMPARE(emptyPaper.right(), bounds(save).right());
    editor->setProperty("text", extra);
    QTRY_VERIFY(find("restorePromptInstructions")->isEnabled());
    QVERIFY(waitForFrame(*view));
    QCOMPARE(bounds(paper), emptyPaper);
    QVERIFY(emptyPaper.contains(bounds(find("restorePromptInstructions"))));
    click("settingsMemory");
    click("settingsPrompt");
    QVERIFY(editor->hasActiveFocus());
    QCOMPARE(editor->property("text").toString(), extra);
    QVERIFY(backend->property("additionalInstructions").toString().isEmpty());
    backend->setProperty("busy", true);
    click("saveWorkspaceSettings");
    QVERIFY(find("additionalInstructions"));
    backend->setProperty("busy", false);
    click("saveWorkspaceSettings");
    QTRY_VERIFY(!find("settingsSearch"));
    QCOMPARE(backend->property("additionalInstructions").toString(), extra);
    openPrompt();
    QCOMPARE(editor->property("text").toString(), extra);
    click("restorePromptInstructions");
    QVERIFY(editor->property("text").toString().isEmpty());
    QVERIFY(editor->hasActiveFocus());
    QTest::keySequence(view, QKeySequence::Undo);
    QTRY_COMPARE(editor->property("text").toString(), extra);
    QVERIFY(waitForFrame(*view));
    click("restorePromptInstructions");
    click("cancelWorkspaceSettings");
    QTRY_VERIFY(!find("settingsSearch"));
    openPrompt();
    QCOMPARE(editor->property("text").toString(), extra);
    click("restorePromptInstructions");
    click("saveWorkspaceSettings");
    QTRY_VERIFY(!find("settingsSearch"));
    QVERIFY(backend->property("additionalInstructions").toString().isEmpty());

    openPrompt();
    QVERIFY(find("promptScopeGlobal")->property("checked").toBool());
    QVERIFY(!find("replacePrompt")->property("checked").toBool());
    editor->setProperty("text", "Write in short paragraphs.");
    click("promptScopeProject");
    auto *projectEditor = find("additionalInstructions");
    QVERIFY(projectEditor && projectEditor != editor);
    QVERIFY(projectEditor->property("text").toString().isEmpty());
    projectEditor->setProperty("text", "Project notes.");
    click("replacePrompt");
    QVERIFY(find("replacePrompt")->property("checked").toBool());
    click("promptScopeSession");
    auto *local = find("additionalInstructions");
    QVERIFY(local && local != projectEditor);
    QVERIFY(!find("replacePrompt")->property("checked").toBool());
    local->setProperty("text", "One paragraph.");
    click("previewPrompt");
    QTRY_VERIFY(find("promptPreview"));
    QCOMPARE(find("promptPreview")->property("text").toString(),
             "Project notes.\n\nOne paragraph.");
    QVERIFY(find("promptPreview")->property("readOnly").toBool());
    click("previewPrompt");
    QCOMPARE(local->property("text").toString(), "One paragraph.");
    click("replacePrompt");
    click("restorePromptInstructions");
    QVERIFY(!find("replacePrompt")->property("checked").toBool());
    QVERIFY(local->property("text").toString().isEmpty());
    QTest::keySequence(view, QKeySequence::Undo);
    QTRY_COMPARE(local->property("text").toString(), "One paragraph.");
    QTRY_VERIFY(find("replacePrompt")->property("checked").toBool());
    click("saveWorkspaceSettings");
    QTRY_VERIFY(!find("settingsSearch"));
    openPrompt();
    QCOMPARE(editor->property("text").toString(), "Write in short paragraphs.");
    click("promptScopeSession");
    QVERIFY(find("replacePrompt")->property("checked").toBool());
    click("restorePromptInstructions");
    click("previewPrompt");
    QCOMPARE(find("promptPreview")->property("text").toString(),
             "Project notes.");
    click("previewPrompt");
    click("replacePrompt");
    click("saveWorkspaceSettings");
    QVERIFY(find("settingsSearch"));
    QVERIFY(local->hasActiveFocus());
    click("restorePromptInstructions");
    click("saveWorkspaceSettings");
    QTRY_VERIFY(!find("settingsSearch"));
    backend->setProperty("activeId", "");
    openPrompt();
    QVERIFY(!find("promptScopeProject")->isEnabled());
    QVERIFY(!find("promptScopeSession")->isEnabled());
    click("cancelWorkspaceSettings");
    backend->setProperty("activeId", "p");

    // Only the draft scrolls at normal sizes. When the whole form needs
    // to scroll, entering the editor must still reveal its disclosure.
    view->resize(780, 540);
    for (const int px : {18, 28}) {
      auto large = appearance.preferences();
      large["interfacePx"] = px;
      QCOMPARE(appearance.save(large), QString{});
      QVERIFY(QMetaObject::invokeMethod(window.get(), "reopen"));
      QTRY_VERIFY(find("settingsPrompt"));
      QVERIFY(waitForFrame(*view));
      click("settingsPrompt");
      editor->setProperty("text", extra.repeated(100));
      QVERIFY(waitForFrame(*view));
      QTRY_VERIFY(bounds(notice).bottom() < bounds(save).top());
      QVERIFY(bounds(paper).bottom() <= bounds(notice).top());
      QVERIFY(bounds(paper).top() >= 0);
      QVERIFY(bounds(paper).height() >= 3 * px);
      click("cancelWorkspaceSettings");
      QTRY_VERIFY(!find("settingsSearch"));
    }
  }

  void sidebarModelChangesDoNotNavigateOrCoverTheCloseButton() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    const auto path = QFINDTESTDATA("../ui/SidebarTabs.qml");
    QVERIFY(!path.isEmpty());
    QQmlComponent component(&engine);
    component.setData(
        "import QtQuick\nSidebarTabs {\n"
        "  currentView: 0; views: []; width: 520; height: 40\n"
        "  addHint: 'Add'; hideHint: 'Hide'\n"
        "  labelFor: (v, i) => i === 0 ? 'Chat' : 'Evidence ' + (i + 1)\n"
        "  titleFor: v => 'Source ' + v\n"
        "  onSelected: index => currentView = index\n"
        "  onCloseRequested: visible = false\n"
        "}",
        QUrl::fromLocalFile(QFileInfo(path).absolutePath() + "/TabsTest.qml"));
    QQuickWindow window;
    window.resize(560, 480);
    std::unique_ptr<QObject> item(component.create());
    QVERIFY2(item, qPrintable(component.errorString()));
    auto *header = qobject_cast<QQuickItem *>(item.get());
    QVERIFY(header);
    header->setParentItem(window.contentItem());
    window.show();
    QSignalSpy selected(header, SIGNAL(selected(int)));
    QSignalSpy closed(header, SIGNAL(closeRequested()));
    QVERIFY(selected.isValid() && closed.isValid());
    auto *hide = header->findChild<QQuickItem *>("hideSidebar");
    QVERIFY(hide);
    QVariantList views;
    for (int n : {1, 4, 24, 36}) {
      while (views.size() < n)
        views.append(views.size());
      header->setVisible(true);
      header->setWidth(n <= 4 ? 520 : 300);
      header->setProperty("views", views);
      header->setProperty("currentView", n - 1);
      QTRY_VERIFY(hide->width() > 0 && hide->x() > 0 &&
                  hide->x() + hide->width() <= header->width() + 1);
      QCoreApplication::processEvents();
      const auto center = hide->mapToScene(hide->boundingRect().center());
      QTest::mouseClick(&window, Qt::LeftButton, {}, center.toPoint());
      QTRY_VERIFY(!header->isVisible());
      QVERIFY(selected.isEmpty());
    }
    QCOMPARE(closed.size(), 4);

    header->setVisible(true);
    window.requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    const auto find = [&](const char *id) {
      return visibleItem(window.contentItem(), id);
    };
    QTRY_VERIFY(find("openSidebarTabs"));
    auto *more = find("openSidebarTabs");
    QTest::mouseClick(
        &window, Qt::LeftButton, {},
        more->mapToScene(more->boundingRect().center()).toPoint());
    QTRY_VERIFY(find("sidebarTabQuery") &&
                find("sidebarTabQuery")->hasActiveFocus());
    find("sidebarTabQuery")->setProperty("text", "Source 23");
    QTRY_COMPARE(find("sidebarTabRows")->property("count").toInt(), 1);
    QVERIFY(selected.isEmpty());
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_COMPARE(selected.size(), 1);
    QCOMPARE(selected.last().at(0).toInt(), 23);
    QTRY_VERIFY(find("sidebarTab23"));
    find("sidebarTab23")->forceActiveFocus();
    QTest::keyClick(&window, Qt::Key_Right);
    QTRY_COMPARE(selected.size(), 2);
    QCOMPARE(selected.last().at(0).toInt(), 24);
    QTRY_VERIFY(find("sidebarTab24") && find("sidebarTab24")->hasActiveFocus());
    QTest::keyClick(&window, Qt::Key_Left);
    QTRY_COMPARE(selected.size(), 3);
    QCOMPARE(selected.last().at(0).toInt(), 23);
    QTest::mouseClick(
        &window, Qt::LeftButton, {},
        more->mapToScene(more->boundingRect().center()).toPoint());
    QTRY_VERIFY(find("sidebarTabQuery"));
    header->setProperty("views", QVariantList{0, 1});
    header->setProperty("currentView", 0);
    QTRY_VERIFY(!find("sidebarTabQuery") && !find("openSidebarTabs"));
    QCOMPARE(selected.size(), 3);

    // When the desktop font changes, the tab must still fit its actual
    // label at fractional point sizes. Measuring with a separate font can
    // elide even "Chat" while the rest of the strip is empty.
    header->setWidth(520);
    auto prefs = appearance.preferences();
    for (int px : {13, 14, 16, 18, 22}) {
      prefs["interfacePx"] = px;
      QVERIFY(appearance.save(prefs).isEmpty());
      // Compare polished text, not the preceding frame's widths.
      QSignalSpy frame(&window, &QQuickWindow::frameSwapped);
      window.update();
      QTRY_VERIFY(!frame.isEmpty());
      for (const auto *name : {"sidebarTab0", "sidebarTab1"}) {
        QTRY_VERIFY(find(name));
        QTRY_VERIFY(find(name)->width() >= find(name)->implicitWidth());
      }
    }
    // Both tabs would fit at minimum button widths, but their full
    // titles do not. Compact mode must still move focus to the new tab.
    header->setWidth(240);
    QTRY_VERIFY(find("openSidebarTabs") && !find("sidebarTab1"));
    QVERIFY(find("sidebarTab0"));
    find("sidebarTab0")->forceActiveFocus();
    QTest::keyClick(&window, Qt::Key_Right);
    QTRY_VERIFY(find("sidebarTab1") && find("sidebarTab1")->hasActiveFocus());
    header->setWidth(520);
    QTRY_VERIFY(find("sidebarTab0") && !find("openSidebarTabs"));
    QCOMPARE(selected.size(), 4);
  }

  void scriptEvidenceStaysObjectBound() {
    QTest::failOnWarning(
        QRegularExpression("EvidenceView[.]qml:.*Binding loop"));
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
EvidenceView {
    id: rail
    width: 300; height: 620
    property int calls: 0
    property string request
    property string kind
    property string target
    property var sample: ({
        revision: "7", language: "java", dialect: "JVM", component: 0,
        offset: 0, next_offset: 2, complete: false, total: 3,
        columns: ["id", "name", "kind", "status"],
        rows: [[0, "gallery/Main", "class", "ok"], [4, "gallery/Canvas", "class", "ok"]]
    })
    property string part: "components"
    property string body: JSON.stringify(sample)
    property string issue
    property bool reading: false
    property int previewOffset: 0
    property int previewNext: -1
    property bool verified: false
    property bool webHint: false
    property bool moveWeb: false
    backend: QtObject {
        property bool evidenceBusy: false
        property bool reviewBusy: false
        property var activeProject: {
            const items = [{id: "one", name: "Gallery.jar", scriptLanguage: "java"},
                           {id: "two", name: "paint.luac", scriptLanguage: "lua"},
                           {id: "three", name: "Gallery.exe"}]
            const web = {id: "web", name: "index.html"}
            if (rail.webHint) web.scriptLanguage = "web"
            items.splice(rail.moveWeb ? 1 : items.length, 0, web)
            return {objects: items}
        }
        function inspectObject(id, query, representation) {
            rail.calls++; rail.request = query; rail.kind = representation; rail.target = id
        }
        property var evidence: ({
            id: rail.reading ? "source" : rail.part, objectId: "one", objectName: "Gallery.jar",
            createdAt: "2026-01-30T12:00:00Z", revision: "7", complete: true, successful: true,
            representation: rail.reading ? "script-read" : "script-list",
            tool: rail.reading ? "read_script_code" : "list_script_code",
            arguments: rail.reading ? {component: 4, function: 0, view: "source"}
                       : rail.part === "components" ? {part: rail.part} : {part: rail.part, component: 4},
            text: rail.body, issue: rail.issue, hasWorkbenchLocation: true,
            hasDocumentLocation: rail.verified && !rail.previewOffset,
            offset: rail.previewOffset, nextOffset: rail.previewNext
        })
    }
}
)",
        QUrl::fromLocalFile(QFINDTESTDATA("../ui/EvidenceView.qml"))
            .resolved(QUrl("ScriptRailTest.qml")));
    QQuickWindow window;
    window.setColor(appearance.chromeColor("Window", appearance.themeMode()));
    window.resize(300, 620);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *rail = qobject_cast<QQuickItem *>(root.get());
    rail->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    QVERIFY(waitForFrame(window));
    const auto find = [&](const QString &name) {
      return visibleItem(rail, name);
    };
    auto *objects = find("evidenceObjects");
    auto *member = find("scriptComponent");
    auto *function = find("scriptFunction");
    QVERIFY(objects && member && function);
    QVERIFY(!find("evidenceQuery") && !find("inspect_disasm"));
    QVERIFY(!find("openEvidenceInGui") && !find("proposeRename"));
    QVERIFY(find("inspect_components") && find("inspect_functions"));
    QVERIFY(find("inspect_source") && find("inspect_instructions"));
    QVERIFY(find("scriptRow1") && find("scriptNext"));
    const auto captures = qEnvironmentVariable("NEVERD_HARNESS_UI_CAPTURES");
    if (!captures.isEmpty())
      QVERIFY(window.grabWindow().save(captures + "/script-rail.png"));
    const auto request = [&] {
      return QJsonDocument::fromJson(rail->property("request").toByteArray())
          .object();
    };
    QVERIFY(QMetaObject::invokeMethod(find("scriptNext"), "click"));
    QCOMPARE(rail->property("kind").toString(), "script-list");
    QCOMPARE(request(), (QJsonObject{{"part", "components"}, {"offset", 2}}));
    QVERIFY(QMetaObject::invokeMethod(find("scriptRow1"), "click"));
    QCOMPARE(member->property("text").toString(), "4");
    QCOMPARE(rail->property("calls").toInt(), 1);
    auto *openMember = find("scriptRead1");
    QVERIFY(openMember && openMember->isEnabled());
    QVERIFY(QMetaObject::invokeMethod(openMember, "click"));
    QCOMPARE(request(), (QJsonObject{{"part", "functions"}, {"component", 4}}));
    const QString list =
        R"({"revision":"7","language":"java","dialect":"JVM","component":4,"offset":0,"total":1,"complete":true,"columns":["id","name","status","source_lines","instructions"],"rows":[[0,"paint","ok",4,7]]})";
    rail->setProperty("part", "functions");
    rail->setProperty("body", list);
    QTRY_VERIFY(find("scriptRow0") && !find("scriptNext"));
    QVERIFY(QMetaObject::invokeMethod(find("scriptRow0"), "click"));
    QCOMPARE(function->property("text").toString(), "0");
    QCOMPARE(rail->property("calls").toInt(), 2);
    auto *openSource = find("scriptRead0");
    QVERIFY(openSource && openSource->isEnabled());
    QVERIFY(QMetaObject::invokeMethod(openSource, "click"));
    QCOMPARE(rail->property("kind").toString(), "script-read");
    QCOMPARE(rail->property("target").toString(), "one");
    QCOMPARE(
        request(),
        (QJsonObject{{"component", 4}, {"function", 0}, {"view", "source"}}));

    // A refusal with a complete instruction stream can still be opened;
    // a declaration without a body cannot.
    rail->setProperty("body", QString(list).replace(",4,7]", ",0,7]"));
    QTRY_VERIFY(find("scriptRead0") && find("scriptRead0")->isEnabled());
    QVERIFY(QMetaObject::invokeMethod(find("scriptRead0"), "click"));
    QCOMPARE(request(),
             (QJsonObject{
                 {"component", 4}, {"function", 0}, {"view", "instructions"}}));
    rail->setProperty("body", QString(list).replace(",4,7]", ",0,0]"));
    QTRY_VERIFY(!find("scriptRead0") || !find("scriptRead0")->isEnabled());

    // Paging and row selection never trust incomplete, mismatched or malformed
    // input.
    rail->setProperty("issue", "Historical");
    QTRY_VERIFY(find("evidenceText") && !find("scriptRow0"));
    rail->setProperty("issue", "");
    for (const auto &invalid :
         {QString(list).replace("\"7\"", "\"8\""),
          QString(list).replace("[[0,", "[[0.5,"),
          QString(list).replace("\"component\":4", "\"component\":3")}) {
      rail->setProperty("body", invalid);
      QTRY_VERIFY(find("evidenceText") && !find("scriptRow0"));
      QCOMPARE(find("evidenceText")->property("source").toString(), invalid);
    }
    rail->setProperty("body", list);
    QTRY_VERIFY(find("scriptRow0"));
    QVERIFY(objects->setProperty("currentIndex", 1));
    QTRY_VERIFY(!find("scriptRow0") && !find("scriptComponent") &&
                !find("inspect_components"));
    QCOMPARE(function->property("text").toString(), QString{});
    QVERIFY(QMetaObject::invokeMethod(find("inspect_instructions"), "click"));
    QCOMPARE(rail->property("target").toString(), "two");
    QCOMPARE(request(), (QJsonObject{{"view", "instructions"}}));
    QVERIFY(objects->setProperty("currentIndex", 2));
    QTRY_VERIFY(find("evidenceQuery") && find("inspect_disasm") &&
                !find("scriptFunction"));
    // Old projects publish the same object IDs again once the language
    // hints arrive. Follow the user's selection, not row zero or a stale
    // index, and retain an in-progress query for the same object.
    QVERIFY(objects->setProperty("currentIndex", 3));
    QCOMPARE(objects->property("currentValue").toString(), "web");
    QVERIFY(find("evidenceQuery"));
    rail->setProperty("webHint", true);
    QVERIFY(waitForFrame(window));
    QCOMPARE(objects->property("currentValue").toString(), "web");
    QVERIFY(find("inspect_functions") && find("inspect_source"));
    QVERIFY(!find("evidenceQuery") && !find("inspect_instructions") &&
            !find("scriptComponent"));
    QVERIFY(function->setProperty("text", "37"));
    QVERIFY(find("scriptFilter") && find("scriptScope"));
    QVERIFY(find("scriptFilter")->setProperty("text", "view"));
    QVERIFY(find("scriptScope")->setProperty("currentIndex", 1));
    rail->setProperty("moveWeb", true);
    QVERIFY(waitForFrame(window));
    QCOMPARE(objects->property("currentValue").toString(), "web");
    QCOMPARE(function->property("text").toString(), "37");
    QCOMPARE(find("scriptFilter")->property("text").toString(), "view");
    QCOMPARE(find("scriptScope")->property("currentValue").toString(),
             "source");
    QVERIFY(QMetaObject::invokeMethod(find("inspect_source"), "click"));
    QCOMPARE(rail->property("target").toString(), "web");
    QCOMPARE(request(), (QJsonObject{{"function", 37}, {"view", "source"}}));
    QVERIFY(objects->setProperty("currentIndex", 0));
    QTRY_VERIFY(find("scriptRow0"));
    rail->setProperty(
        "body", QString(list).replace("\"offset\":0",
                                      "\"offset\":0,\"part\":\"components\""));
    QTRY_VERIFY(find("evidenceText") && !find("scriptRow0"));
    rail->setProperty("reading", true);
    const QString code = "return draw();";
    rail->setProperty(
        "body",
        QStringLiteral(
            R"({"revision":"7","language":"java","dialect":"JVM","component":4,"function":0,"view":"source","offset":0,"next_offset":1,"complete":false})") +
            "\n" + code);
    QTRY_VERIFY(find("scriptNext") && find("evidenceText"));
    QCOMPARE(find("evidenceText")->property("source").toString(), code);
    QCOMPARE(find("evidenceText")->property("sourceLanguage").toString(),
             "java");
    // Following a citation resolves the concrete member/function, including
    // zero, before the user switches to the other view.
    QTRY_COMPARE(member->property("text").toString(), QString("4"));
    QCOMPARE(function->property("text").toString(), QString("0"));
    QVERIFY(QMetaObject::invokeMethod(find("inspect_instructions"), "click"));
    QCOMPARE(request(),
             (QJsonObject{
                 {"component", 4}, {"function", 0}, {"view", "instructions"}}));
    QVERIFY(!find("openEvidenceInGui") && !find("proposeRename"));
    QVERIFY(QMetaObject::invokeMethod(find("scriptNext"), "click"));
    QCOMPARE(request(), (QJsonObject{{"component", 4},
                                     {"function", 0},
                                     {"view", "source"},
                                     {"offset", 1}}));
    // A single minified line can span local snapshot pages. Keep the
    // verified header on the first, and the tool continuation on the last.
    rail->setProperty("verified", true);
    rail->setProperty("previewNext", 300);
    QTRY_VERIFY(find("evidenceNext") && !find("scriptNext"));
    QVERIFY(find("openEvidenceInGui"));
    QCOMPARE(find("evidenceText")->property("source").toString(), code);
    const auto whole = rail->property("body");
    rail->setProperty("previewOffset", 300);
    rail->setProperty("body", "continued");
    rail->setProperty("previewNext", -1);
    QTRY_VERIFY(find("scriptNext") && !find("evidenceNext"));
    QVERIFY(!find("openEvidenceInGui"));
    QCOMPARE(find("evidenceText")->property("source").toString(), "continued");
    QVERIFY(QMetaObject::invokeMethod(find("scriptNext"), "click"));
    QCOMPARE(request(), (QJsonObject{{"component", 4},
                                     {"function", 0},
                                     {"view", "source"},
                                     {"offset", 1}}));
    rail->setProperty("body", whole);
    rail->setProperty("previewOffset", 0);
    rail->setProperty(
        "body",
        QStringLiteral(
            R"({"revision":"7","language":"java","dialect":"JVM","component":4,"function":0,"name":"paint","view":"source","offset":0,"total_lines":2,"complete":true,"text":"line 1\nline 2"})"));
    QTRY_VERIFY(find("openEvidenceInGui"));
    QVERIFY(!find("proposeRename"));
    QCOMPARE(find("evidenceText")->property("source").toString(),
             "line 1\nline 2");
    QVERIFY(function->setProperty("text", "9"));
    rail->setProperty("verified", false);
    QTRY_VERIFY(!find("openEvidenceInGui"));
    QCOMPARE(function->property("text").toString(), "9");
  }

  void scriptSearchReadsTheExactSavedHit() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
EvidenceView {
    id: rail
    width: 312; height: 680
    LayoutMirroring.enabled: appearance.rightToLeft
    LayoutMirroring.childrenInherit: true
    property string request
    property string kind
    property string object
    property var tabs: ({})
    property var saved: ({})
    function switchDuringRead(id) {
        backend.evidenceBusy = true
        activateTab(tabs[id] || null)
        if (tabs[id]) backend.evidence = saved[id]
    }
    // As in Main, publish the record before activating its tab.
    function publish(snapshot) {
        backend.evidenceBusy = false
        saved[snapshot.id] = snapshot
        tabs[snapshot.id] = {key: snapshot.id, objectId: snapshot.objectId, evidenceId: snapshot.id}
        backend.openEvidence(snapshot.id, 0)
    }
    backend: QtObject {
        property bool evidenceBusy: false
        property bool reviewBusy: false
        property var evidence: ({})
        property var activeProject: ({objects: [
            {id:"one", name:"Gallery.jar", scriptLanguage:"java"},
            {id:"web", name:"Gallery.js", scriptLanguage:"web"}]})
        function inspectObject(id, query, representation) {
            rail.request = query; rail.kind = representation; rail.object = id
        }
        function openEvidence(id, offset) {
            evidence = rail.saved[id]
            rail.activateTab(rail.tabs[id])
        }
    }
}
)",
        QUrl::fromLocalFile(QFINDTESTDATA("../ui/EvidenceView.qml"))
            .resolved(QUrl("ScriptSearchTest.qml")));
    QQuickWindow window;
    window.resize(312, 680);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *rail = qobject_cast<QQuickItem *>(root.get());
    rail->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    QVERIFY(waitForFrame(window));
    const auto find = [&](const QString &name) {
      return visibleItem(rail, name);
    };
    const auto click = [&](const QString &name) {
      auto *item = find(name);
      return item && item->isEnabled() &&
             QMetaObject::invokeMethod(item, "click");
    };
    const auto request = [&] {
      return QJsonDocument::fromJson(rail->property("request").toByteArray())
          .object();
    };
    const auto publish = [&](const QString &id, QJsonObject arguments,
                             QJsonObject body) {
      const bool web = rail->property("object").toString() == "web";
      body["language"] = web ? "web" : "java";
      body["revision"] = "7";
      if (!web)
        body["component"] = 4;
      const QJsonObject record{
          {"id", id},
          {"objectId", web ? "web" : "one"},
          {"objectName", web ? "Gallery.js" : "Gallery.jar"},
          {"createdAt", "2026-01-30T12:00:00Z"},
          {"revision", "7"},
          {"offset", 0},
          {"nextOffset", -1},
          {"complete", true},
          {"successful", true},
          {"representation",
           arguments.contains("part") ? "script-list" : "script-read"},
          {"arguments", arguments},
          {"hasWorkbenchLocation", true},
          {"hasDocumentLocation", true},
          {"text", QString::fromUtf8(
                       QJsonDocument(body).toJson(QJsonDocument::Compact))}};
      QVERIFY(QMetaObject::invokeMethod(
          rail, "publish", Q_ARG(QVariant, record.toVariantMap())));
    };
    auto *field = find("scriptFilter");
    auto *scope = find("scriptScope");
    auto *member = find("scriptComponent");
    QVERIFY(field && scope && member && find("scriptSearch") &&
            find("scriptFunction"));
    QVERIFY(!find("scriptSearch")->isEnabled());
    QCOMPARE(scope->property("count").toInt(), 4);
    QVERIFY(member->setProperty("text", "4"));
    QVERIFY(find("scriptFunction")->setProperty("text", "44"));
    field->forceActiveFocus(Qt::TabFocusReason);
    QVERIFY(field->setProperty("text", "Paint"));
    QVERIFY(rail->property("request").toString().isEmpty());
    QTest::keyClick(&window, Qt::Key_Return);
    QCOMPARE(request(),
             (QJsonObject{{"part", "components"}, {"filter", "Paint"}}));
    QVERIFY(scope->setProperty("currentIndex", 1));
    QVERIFY(click("scriptSearch"));
    QCOMPARE(request(), (QJsonObject{{"part", "functions"},
                                     {"filter", "Paint"},
                                     {"component", 4}}));
    auto names = request();
    publish(
        "names", names,
        {{"part", "functions"},
         {"offset", 0},
         {"next_offset", 1},
         {"complete", false},
         {"total", 2},
         {"columns",
          QJsonArray{"id", "name", "status", "source_lines", "instructions"}},
         {"rows", QJsonArray{QJsonValue(QJsonArray{7, "paint", "ok", 3, 8})}}});
    QTRY_VERIFY(find("scriptRow0") && !find("scriptMatch0"));
    QVERIFY(click("scriptNext"));
    names["offset"] = 1;
    QCOMPARE(request(), names);
    QVERIFY(scope->setProperty("currentIndex", 3));
    QVERIFY(click("scriptSearch"));
    const QJsonObject search{{"part", "matches"},
                             {"view", "instructions"},
                             {"filter", "Paint"},
                             {"component", 4}};
    QCOMPARE(request(), search);
    QCOMPARE(rail->property("kind").toString(), "script-list");
    QCOMPARE(rail->property("object").toString(), "one");

    QJsonArray rows;
    for (int i = 0; i < 26; ++i)
      rows.append(QJsonArray{
          7, "gallery.Brush.draw()", i + 42,
          QString("%1  invokevirtual  gallery.Surface.paint<T>()").arg(i * 5)});
    QJsonObject page{{"part", "matches"},
                     {"view", "instructions"},
                     {"offset", 0},
                     {"next_offset", 26},
                     {"complete", false},
                     {"total", 31},
                     {"columns", QJsonArray{"id", "name", "offset", "text"}},
                     {"rows", rows}};
    publish("matches", search, page);
    QTRY_VERIFY(find("scriptMatch0") && find("nextReferences"));
    auto *range = find("referenceRange");
    QVERIFY(range && !find("referenceCount"));
    QCOMPARE(range->property("text").toString(), "1–24 / 31");
    QVERIFY(!find("scriptRow0") && !find("scriptNext") &&
            !find("openEvidenceInGui"));
    QCOMPARE(field->property("text").toString(), "Paint");
    QCOMPARE(scope->property("currentValue").toString(), "instructions");
    QVERIFY(find("scriptMatch0")
                ->property("text")
                .toString()
                .contains("VM row 43"));
    auto *excerpt = visibleItem(find("scriptMatch0"), "pickerTitle");
    QVERIFY(excerpt);
    QTRY_VERIFY(excerpt->property("text").toString().contains("paint"));
    field->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(&window, Qt::Key_Down);
    QTRY_VERIFY(find("scriptMatch0")->hasActiveFocus());
    QTest::keyClick(&window, Qt::Key_Down);
    QTRY_VERIFY(find("scriptMatch1")->hasActiveFocus());
    QTest::keyClick(&window, Qt::Key_Escape);
    QTRY_VERIFY(field->hasActiveFocus());
    const auto captures = qEnvironmentVariable("NEVERD_HARNESS_UI_CAPTURES");
    const auto prefs = appearance.preferences();
    if (!captures.isEmpty()) {
      for (const auto *theme :
           {"dark", "light", "hc-dark", "hc-light", "system"}) {
        auto values = prefs;
        values["theme"] = theme;
        QCOMPARE(appearance.save(values), QString{});
        window.setColor(
            appearance.chromeColor("Window", appearance.themeMode()));
        QVERIFY(waitForFrame(window));
        QVERIFY(window.grabWindow().save(captures + "/script-search-" + theme +
                                         ".png"));
      }
    }
    auto large = prefs;
    large["language"] = "ar";
    large["interfacePx"] = 22;
    QCOMPARE(appearance.save(large), QString{});
    engine.retranslate();
    window.resize(280, 680);
    rail->setWidth(280);
    QVERIFY(waitForFrame(window));
    QVERIFY(scope->mapToItem(field, QPointF()).y() >= field->height());
    QVERIFY(field->mapToItem(rail, QPointF()).x() >
            find("scriptSearch")->mapToItem(rail, QPointF()).x());
    QCOMPARE(scope->property("currentValue").toString(), "instructions");
    auto *title = find("scriptMatchTitle0");
    QVERIFY(title && title->width() > rail->width() / 2);
    if (!captures.isEmpty()) {
      window.setColor(appearance.chromeColor("Window", appearance.themeMode()));
      QVERIFY(waitForFrame(window));
      QVERIFY(window.grabWindow().save(captures + "/script-search-rtl.png"));
    }
    QCOMPARE(appearance.save(prefs), QString{});
    engine.retranslate();
    window.resize(312, 680);
    rail->setWidth(312);
    QVERIFY(waitForFrame(window));

    // Wheel scrolling can hide the query without moving focus. Another
    // Find command must bring the edit and its scope back into view.
    auto *form = find("evidencePage");
    QVERIFY(form);
    auto *viewport = form->property("contentItem").value<QQuickItem *>();
    QVERIFY(viewport);
    QVERIFY(QMetaObject::invokeMethod(rail, "findInDocument"));
    QTRY_VERIFY(field->hasActiveFocus());
    QVERIFY(waitForFrame(window));
    viewport->setProperty("contentY",
                          viewport->property("contentHeight").toReal() -
                              viewport->height());
    QVERIFY(field->mapToItem(form, QPointF()).y() < 0);
    QVERIFY(field->hasActiveFocus());
    QVERIFY(QMetaObject::invokeMethod(rail, "findInDocument"));
    QTRY_VERIFY(field->mapToItem(form, QPointF()).y() >= 0);
    QCOMPARE(field->property("selectedText").toString(), "Paint");

    // A draft changes neither saved paging nor the read target. Returning
    // from the body restores both the local page and that unfinished draft.
    QVERIFY(click("nextReferences"));
    QTRY_VERIFY(find("scriptNext") && find("scriptMatch0"));
    QCOMPARE(range->property("text").toString(), "25–26 / 31");
    // Moving through already saved rows crosses the local page boundary
    // without submitting a new search or reading the next worker page.
    find("scriptMatch0")->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(&window, Qt::Key_Up);
    QTRY_VERIFY(find("scriptMatch23") &&
                find("scriptMatch23")->hasActiveFocus());
    QVERIFY(!find("scriptNext"));
    QTest::keyClick(&window, Qt::Key_Down);
    QTRY_VERIFY(find("scriptNext") && find("scriptMatch0") &&
                find("scriptMatch0")->hasActiveFocus());
    QCOMPARE(request(), search);
    QVERIFY(member->setProperty("text", "9"));
    QVERIFY(field->setProperty("text", "unfinished"));
    QVERIFY(scope->setProperty("currentIndex", 0));
    QVERIFY(click("scriptNext"));
    auto next = search;
    next["offset"] = 26;
    QCOMPARE(request(), next);
    const QJsonObject read{{"view", "instructions"},
                           {"component", 4},
                           {"function", 7},
                           {"offset", 66}};
    // Stay here, visit a different saved record, or leave evidence for
    // Files while the same worker request is in flight.
    for (const auto &other : QStringList{"", "names", "files"}) {
      find("scriptMatch0")->forceActiveFocus(Qt::TabFocusReason);
      QTest::keyClick(&window, Qt::Key_Return);
      QCOMPARE(request(), read);
      QCOMPARE(rail->property("kind").toString(), "script-read");
      if (!other.isEmpty())
        QVERIFY(QMetaObject::invokeMethod(rail, "switchDuringRead",
                                          Q_ARG(QVariant, other)));
      publish("body" + other, read,
              {{"view", "instructions"},
               {"function", 7},
               {"offset", 66},
               {"name", "draw"},
               {"text", "120 invokevirtual paint"},
               {"complete", true}});
      QTRY_VERIFY(find("scriptBack") && find("openEvidenceInGui"));
      QVERIFY(!find("proposeRename") && !find("scriptMatch0"));
      QCOMPARE(field->property("text").toString(), "Paint");
      QCOMPARE(member->property("text").toString(), "4");
      QCOMPARE(find("scriptFunction")->property("text").toString(), "7");
      QVERIFY(click("scriptBack"));
      QTRY_VERIFY(find("scriptMatch0") && find("scriptNext"));
      QVERIFY(find("scriptMatch0")
                  ->property("text")
                  .toString()
                  .contains("VM row 67"));
      QCOMPARE(field->property("text").toString(), "unfinished");
      QCOMPARE(scope->property("currentValue").toString(), "components");
      QCOMPARE(member->property("text").toString(), "9");
    }

    // Reopening a saved worker window counts from its own nonzero offset.
    auto tail = search;
    tail["offset"] = 5;
    page["offset"] = 5;
    page["complete"] = true;
    page.remove("next_offset");
    publish("tail", tail, page);
    QTRY_COMPARE(range->property("text").toString(), "6–29 / 31");
    QVERIFY(click("nextReferences"));
    QTRY_COMPARE(range->property("text").toString(), "30–31 / 31");
    QVERIFY(!find("scriptNext"));

    QVERIFY(find("evidenceObjects")->setProperty("currentIndex", 1));
    QTRY_VERIFY(!find("scriptComponent") && !find("scriptMatch0"));
    QCOMPARE(scope->property("count").toInt(), 2);
    QCOMPARE(field->property("text").toString(), QString{});
    QVERIFY(scope->setProperty("currentIndex", 1));
    QVERIFY(field->setProperty("text", "paint"));
    QVERIFY(click("scriptSearch"));
    const QJsonObject web{
        {"part", "matches"}, {"view", "source"}, {"filter", "paint"}};
    QCOMPARE(request(), web);
    QCOMPARE(rail->property("object").toString(), "web");
    page["offset"] = 0;
    page["total"] = 1;
    const QJsonArray webRows{
        QJsonValue(QJsonArray{0, "Gallery", 0, "paint()"})};
    page["rows"] = webRows;
    publish("wrongView", web, page);
    QTRY_VERIFY(find("evidenceText") && !find("scriptMatch0"));
    page["view"] = "source";
    page["rows"] =
        QJsonArray{QJsonValue(QJsonArray{0, "Gallery", -1, "paint()"})};
    publish("badOffset", web, page);
    QTRY_VERIFY(find("evidenceText") && !find("scriptMatch0"));
    page["rows"] = webRows;
    publish("source", web, page);
    QTRY_VERIFY(find("scriptMatch0"));
    QVERIFY(!find("openEvidenceInGui"));
    QVERIFY(click("scriptMatch0"));
    QCOMPARE(rail->property("kind").toString(), "script-read");
    QCOMPARE(request(),
             (QJsonObject{{"view", "source"}, {"function", 0}, {"offset", 0}}));
  }

  void evidenceFitsACompactRail() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
EvidenceView {
    id: rail
    width: 288; height: 380
    property int page: -1
    property int picked: -1
    property bool choosing: false
    backend: QtObject {
        property bool evidenceBusy: false
        property bool reviewBusy: false
        property var activeProject: ({objects: [{id: "one", name: "Gallery"}]})
        property var evidence: ({
            id: "record", objectId: "one", objectName: "Gallery", address: "0x120",
            createdAt: "2026-01-30T12:00:00Z", revision: "abc", representation: "c",
            text: "An album\n".repeat(32), hasWorkbenchLocation: true, complete: false,
            offset: rail.page < 0 ? 20 : rail.page, nextOffset: 180,
            workbenches: rail.choosing ? ["~/Gallery/Summer/Recently edited landscapes.nd",
                                         "~/Gallery/Summer/Recently edited portraits.nd"] : undefined
        })
        function openEvidenceInGui(id, index) { if (id === "record") rail.picked = index }
        function openEvidence(id, offset) { if (id === "record") rail.page = offset }
    }
}
)",
        QUrl::fromLocalFile(QFINDTESTDATA("../ui/EvidenceView.qml"))
            .resolved(QUrl("EvidenceRailTest.qml")));
    QQuickWindow window;
    window.resize(288, 380);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *rail = qobject_cast<QQuickItem *>(root.get());
    rail->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    QVERIFY(waitForFrame(window));
    auto *draft = visibleItem(rail, "proposedName");
    QVERIFY(draft);
    // If the workbench reports two matches, both actions should come
    // into view without choosing one or moving focus on the user's behalf.
    auto *launch = visibleItem(rail, "openEvidenceInGui");
    QVERIFY(launch);
    launch->forceActiveFocus(Qt::TabFocusReason);
    rail->setProperty("choosing", true);
    QVERIFY(waitForFrame(window));
    auto *last = draft->nextItemInFocusChain(false);
    QVERIFY(last && last->property("text").toString().endsWith("portraits.nd"));
    auto *bar = visibleItem(rail, "formScrollBar");
    QVERIFY(bar);
    const auto withinPage = [&](QQuickItem *item) {
      const auto bounds = item->mapRectToItem(bar, item->boundingRect());
      return bounds.top() >= 0 && bounds.bottom() <= bar->height();
    };
    QVERIFY(withinPage(last));
    QVERIFY(withinPage(last->nextItemInFocusChain(false)));
    QCOMPARE(window.activeFocusItem(), launch);
    QCOMPARE(rail->property("picked").toInt(), -1);

    draft->forceActiveFocus(Qt::TabFocusReason);
    const auto inside = [&](QQuickItem *item) {
      return rail->boundingRect().contains(
          item->mapRectToItem(rail, item->boundingRect()));
    };
    QVERIFY(waitForFrame(window));
    QVERIFY(inside(draft));
    draft->setProperty("text", "album");
    QTest::keyClick(&window, Qt::Key_Backtab);
    auto *choice = window.activeFocusItem();
    QVERIFY(choice &&
            choice->property("text").toString().endsWith("portraits.nd"));
    QVERIFY(inside(choice));
    QTest::keyClick(&window, Qt::Key_Space);
    QCOMPARE(root->property("picked").toInt(), 1);
    auto *page = visibleItem(rail, "evidenceNext");
    QVERIFY(page && inside(page));
    QTest::mouseClick(
        &window, Qt::LeftButton, {},
        page->mapToScene(page->boundingRect().center()).toPoint());
    QCOMPARE(root->property("page").toInt(), 180);
    QCOMPARE(draft->property("text").toString(), "album");
    auto *body = visibleItem(rail, "evidenceText");
    QVERIFY(body);
    QTRY_VERIFY(body->mapToItem(rail, QPointF()).y() <= 1);
    auto *top = visibleItem(rail, "evidenceStart");
    QVERIFY(top && inside(top));
    QCOMPARE(top->property("text").toString(), "Back to start");
    QCOMPARE(page->property("text").toString(), "Next page");

    // At the largest interface font, translated commands mustn't
    // consume the reading area. Keep both names for assistive tools.
    auto prefs = appearance.preferences();
    prefs["interfacePx"] = 28;
    QCOMPARE(appearance.save(prefs), QString{});
    QVERIFY(waitForFrame(window));
    QTRY_VERIFY(!page->property("glyph").toString().isEmpty());
    QVERIFY(!top->property("glyph").toString().isEmpty());
    QVERIFY(inside(top) && inside(page));
    QCOMPARE(top->property("hint").toString(), "Back to start");
    QCOMPARE(page->property("hint").toString(), "Next page");
    QVERIFY(page->height() <= draft->height());
    QVERIFY(top->height() <= draft->height());

    // Don't split the proposal button into narrow fragments beside the
    // editor. If the chooser is too tall, show at least its first action.
    auto *proposal = visibleItem(rail, "proposeRename");
    QVERIFY(proposal);
    const auto below = [&] {
      return proposal->mapToItem(draft, QPointF()).y() >= draft->height();
    };
    QVERIFY(below());
    rail->setProperty("choosing", false);
    QVERIFY(waitForFrame(window));
    rail->setProperty("choosing", true);
    QVERIFY(waitForFrame(window));
    auto *first =
        draft->nextItemInFocusChain(false)->nextItemInFocusChain(false);
    QVERIFY(first->property("text").toString().endsWith("landscapes.nd"));
    QVERIFY(withinPage(first));
    QCOMPARE(rail->property("picked").toInt(), 1);

    // Growing the same window restores both captions in place.
    window.resize(700, 380);
    rail->setWidth(window.width());
    QTRY_COMPARE(top->property("text").toString(), "Back to start");
    QTRY_COMPARE(page->property("text").toString(), "Next page");
    QVERIFY(waitForFrame(window));
    QVERIFY(!below());
    QVERIFY(inside(top) && inside(page));
    QTest::mouseClick(&window, Qt::LeftButton, {},
                      top->mapToScene(top->boundingRect().center()).toPoint());
    QCOMPARE(root->property("page").toInt(), 0);
    window.hide();
  }

  void evidenceShowsReferenceRows() {
    QTest::failOnWarning(QRegularExpression("Binding loop"));
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
EvidenceView {
    id: rail
    width: 300; height: 760
    property int opens: 0
    property string body
    property string issue
    property real next: -1
    property bool incoming: true
    property var sample: ({
        revision: "1", total: 3, complete: true,
        columns: [rail.incoming ? "from" : "to", "kind", "location"],
        rows: [["0x1024", "call", "drawFrame+24"], ["0x1058", "call", "drawFrame+58"],
               ["0x20B0", "offset", ".data:00000000000020B0"]]
    })
    body: JSON.stringify(sample)
    backend: QtObject {
        property bool evidenceBusy: false
        property bool reviewBusy: false
        property var activeProject: ({objects: [{id: "one", name: "Gallery"}]})
        function openEvidenceInGui(id) { if (id === "snapshot") rail.opens++ }
        property var evidence: ({})
    }
    // Publish a complete snapshot like WorkspaceClient. The view reads it
    // synchronously from evidenceChanged, including on page changes.
    function publish() {
        backend.evidence = {
            id: "snapshot", objectId: "one", objectName: "Gallery", address: "0x120",
            createdAt: "2026-01-30T12:00:00Z", revision: "1", representation: "xrefs",
            text: rail.body, issue: rail.issue, hasWorkbenchLocation: !rail.issue,
            offset: 0, nextOffset: rail.next
        }
    }
}
)",
        QUrl::fromLocalFile(QFINDTESTDATA("../ui/EvidenceView.qml"))
            .resolved(QUrl("ReferenceRailTest.qml")));
    QQuickWindow window;
    window.setColor(appearance.chromeColor("Window", appearance.themeMode()));
    window.resize(300, 760);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *rail = qobject_cast<QQuickItem *>(root.get());
    const auto publish = [rail](const char *name, const QVariant &value) {
      return rail->setProperty(name, value) &&
             QMetaObject::invokeMethod(rail, "publish");
    };
    rail->setParentItem(window.contentItem());
    QVERIFY(QMetaObject::invokeMethod(rail, "publish"));
    window.show();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    QVERIFY(waitForFrame(window));
    const auto find = [&](const QString &name) {
      return visibleItem(rail, name);
    };
    const auto captures = qEnvironmentVariable("NEVERD_HARNESS_UI_CAPTURES");
    if (!captures.isEmpty())
      QVERIFY(window.grabWindow().save(captures + "/rail.png"));
    rail->forceActiveFocus();
    QTest::keyClick(&window, Qt::Key_X);
    QCOMPARE(rail->property("opens").toInt(), 1);
    auto *query = find("evidenceQuery");
    QVERIFY(query);
    query->forceActiveFocus();
    QVERIFY(query->setProperty("text", QString{}));
    QTest::keyClick(&window, Qt::Key_X);
    QCOMPARE(rail->property("opens").toInt(), 1);
    QCOMPARE(query->property("text").toString(), QStringLiteral("x"));
    auto *toggle = find("toggleRawReferences");
    QVERIFY(toggle);
    QVERIFY(!find("evidenceText"));
    auto *address = find("referenceAddress0");
    QVERIFY(address);
    QCOMPARE(address->property("text").toString(), "0x1024");
    auto *location = find("referenceLocation2");
    QVERIFY(location);
    QCOMPARE(location->property("text").toString(), ".data:00000000000020B0");
    QVERIFY(location->mapRectToItem(rail, location->boundingRect()).right() <=
            rail->width());
    QCOMPARE(find("referenceHeading")->property("text").toString(),
             "Incoming references");
    QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
    QTRY_VERIFY(find("evidenceText"));
    QCOMPARE(find("evidenceText")->property("source").toString(),
             rail->property("body").toString());
    QVERIFY(!find("referenceAddress0"));
    QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
    QVERIFY(publish("incoming", false));
    QTRY_COMPARE(find("referenceHeading")->property("text").toString(),
                 "Outgoing references");
    QVERIFY(publish("issue", "Historical"));
    QTRY_VERIFY(find("evidenceText") && !find("toggleRawReferences"));
    QVERIFY(publish("issue", ""));
    QVERIFY(publish("next", 420));
    QTRY_VERIFY(find("evidenceText") && !find("toggleRawReferences"));
    QVERIFY(publish("next", -1));
    QTRY_VERIFY(find("toggleRawReferences"));
    for (const auto malformed :
         {R"({"columns":["from","kind","location"],"rows":[[]]})",
          R"({"columns":["from","kind","location"],"rows":[],"revision":"2"})",
          R"({"columns":["from","kind","location"],"rows":[)"}) {
      QVERIFY(publish("body", QString::fromLatin1(malformed)));
      QTRY_VERIFY(find("evidenceText") && !find("toggleRawReferences"));
    }
    QVERIFY(publish(
        "body",
        QStringLiteral(
            R"({"columns":["kind","from","location"],"rows":[],"total":0})")));
    QTRY_VERIFY(find("referenceEmpty") && !find("referenceAddress0"));
    QJsonArray rows;
    for (int i = 0; i < 30; ++i)
      rows.append(QJsonArray{"call", QString::number(i), "frame"});
    const QJsonObject batch{{"columns", QJsonArray{"kind", "from", "location"}},
                            {"rows", rows}};
    QVERIFY(publish("body", QString::fromUtf8(QJsonDocument(batch).toJson())));
    QTRY_VERIFY(find("nextReferences") && find("referenceAddress0"));
    QVERIFY(!find("referenceAddress29"));
    // Neither end of a saved page should take a scroll to reach. A local
    // turn keeps the query intact and never opens a workbench or another
    // snapshot. These buttons are distinct from the server page controls.
    auto *next = find("nextReferences");
    auto *previous = find("previousReferences");
    QVERIFY(previous && next);
    const auto onScreen = [rail](QQuickItem *item) {
      return item && !item->boundingRect().isEmpty() &&
             rail->boundingRect().contains(
                 item->mapRectToItem(rail, item->boundingRect()));
    };
    QVERIFY(waitForFrame(window));
    QTRY_VERIFY(onScreen(previous) && onScreen(next));
    QVERIFY(next->isEnabled() && !previous->isEnabled());
    QVERIFY(query->setProperty("text", QStringLiteral("x")));
    auto *page = find("evidencePage");
    QVERIFY(page);
    auto *viewport = page->property("contentItem").value<QQuickItem *>();
    QVERIFY(viewport);
    const auto buttonAt = next->mapToScene(QPointF());
    const auto backAt = previous->mapToScene(QPointF());
    auto *range = find("referenceRange");
    QVERIFY(range);
    QCOMPARE(range->property("text").toString(), "1–24 / 30");
    const auto end =
        viewport->property("contentHeight").toReal() - viewport->height();
    QVERIFY(end > 0);
    viewport->setProperty("contentY", end);
    QTRY_VERIFY(!onScreen(find("referenceAddress0")));
    QCOMPARE(next->mapToScene(QPointF()), buttonAt);
    next->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(&window, Qt::Key_Space);
    QTRY_VERIFY(find("referenceAddress0") &&
                find("referenceAddress0")->property("text").toString() == "24");
    QVERIFY(waitForFrame(window));
    QTRY_VERIFY(onScreen(find("referenceAddress0")) && onScreen(previous));
    QVERIFY(!next->isEnabled() && previous->isEnabled());
    QTRY_VERIFY(previous->hasActiveFocus());
    QCOMPARE(range->property("text").toString(), "25–30 / 30");
    QVERIFY(range->width() >= range->property("contentWidth").toReal());
    QCOMPARE(next->mapToScene(QPointF()), buttonAt);
    QCOMPARE(previous->mapToScene(QPointF()), backAt);
    QVERIFY(QMetaObject::invokeMethod(find("toggleRawReferences"), "click"));
    QTRY_VERIFY(find("evidenceText") && !find("nextReferences"));
    QVERIFY(QMetaObject::invokeMethod(find("toggleRawReferences"), "click"));
    QTRY_VERIFY(find("referenceAddress0"));
    QCOMPARE(find("referenceAddress0")->property("text").toString(), "24");
    QVERIFY(QMetaObject::invokeMethod(previous, "click"));
    QTRY_VERIFY(find("referenceAddress0") &&
                find("referenceAddress0")->property("text").toString() == "0");
    QVERIFY(waitForFrame(window));
    QTRY_VERIFY(onScreen(find("referenceAddress0")) && onScreen(next));
    // The full page starts at the table, not back at the query form.
    QTRY_VERIFY(!onScreen(query));
    QCOMPARE(query->property("text").toString(), "x");
    QCOMPARE(rail->property("opens").toInt(), 1);
  }

  void referencesWithASharedPrefix_data() {
    QTest::addColumn<bool>("review");
    QTest::newRow("review") << true;
    QTest::newRow("research") << false;
  }

  void referencesWithASharedPrefix() {
    QFETCH(bool, review);
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
Item {
    id: rail
    width: 288; height: 660
    property string opened: ""
    property bool review: false
    QtObject {
        id: model
        property bool running: false
        property bool reviewBusy: false
        property bool sideChat: false
        property var goal: ({})
        signal reviewChanged()
        signal workspaceChanged()
        property var refs: ["12345678-0011-0000-0000-000000000001",
                            "12345678-0011-0000-0000-000000000002"]
        property var changes: [{objectName: "Gallery", address: "0x120", kind: "rename",
            status: "pending", rationale: "", beforeDisplay: "albumTitle", after: "fullAlbumTitleForDisplay",
            canApply:false, canDismiss:true, canUndo:false, evidenceIds: refs}]
        function researchPlan(side) {
            return {steps: [{title: "Album", status: "completed", summary: "Read",
                             evidence_ids: refs}], questions: []}
        }
        function openEvidence(id) { rail.opened = id }
    }
    ResearchView { anchors.fill: parent; backend: model; visible: !rail.review }
    ReviewView { anchors.fill: parent; backend: model; visible: rail.review }
}
)",
        QUrl::fromLocalFile(QFINDTESTDATA("../ui/ResearchView.qml"))
            .resolved(QUrl("ReferenceRailsTest.qml")));
    QQuickWindow window;
    window.resize(288, 660);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *rail = qobject_cast<QQuickItem *>(root.get());
    rail->setProperty("review", review);
    rail->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    QVERIFY(waitForFrame(window));
    QList<QQuickItem *> items{rail};
    QList<QQuickItem *> links;
    QQuickItem *before = nullptr, *after = nullptr;
    while (!items.isEmpty()) {
      auto *item = items.takeLast();
      if (!item->isVisible())
        continue;
      const auto value = item->property("source").toString();
      if (value == "albumTitle")
        before = item;
      if (value == "fullAlbumTitleForDisplay")
        after = item;
      if (item->property("hint").isValid() &&
          item->property("text").toString().contains("12345678"))
        links.append(item);
      items.append(item->childItems());
    }
    QCOMPARE(links.size(), 2);
    QVERIFY(links[0]->property("text") != links[1]->property("text"));
    QSet<QString> visited;
    for (auto *item : links) {
      QVERIFY(rail->boundingRect().contains(
          item->mapRectToItem(rail, item->boundingRect())));
      QTest::mouseClick(
          &window, Qt::LeftButton, {},
          item->mapToScene(item->boundingRect().center()).toPoint());
      visited.insert(rail->property("opened").toString());
    }
    QCOMPARE(visited.size(), 2);
    QVERIFY(visited.contains("12345678-0011-0000-0000-000000000001"));
    QVERIFY(visited.contains("12345678-0011-0000-0000-000000000002"));
    if (review) {
      // Read each value on its own line in a rail. When both fit
      // side by side, retain the same selectable documents.
      QVERIFY(before && after);
      const auto bounds = [rail](QQuickItem *item) {
        return item->mapRectToItem(rail, item->boundingRect());
      };
      QVERIFY(bounds(before).bottom() <= bounds(after).top());
      window.resize(760, 660);
      rail->setWidth(window.width());
      QVERIFY(waitForFrame(window));
      QCOMPARE(bounds(before).top(), bounds(after).top());
      QVERIFY(bounds(before).right() < bounds(after).left());
      rail->setWidth(288);
      QVERIFY(waitForFrame(window));
      QVERIFY(bounds(before).bottom() <= bounds(after).top());
    }
    window.hide();
  }

  void wheelMovesNestedEditorsThenHandsOffToTheForm() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
import QtQuick.Controls.Basic
FormScrollView {
    id: form
    width: 400; height: 420
    Column {
        width: form.availableWidth
        Item { width: parent.width; height: 180 }
        ScrollPane {
            id: pane
            objectName: "nested"
            width: parent.width; height: 128
            wheelInput.outerWheel: form.wheelInput
            TextArea { text: "Line\n".repeat(100); cursorPosition: 0 }
        }
        Item { width: parent.width; height: 1600 }
    }
}
)",
        QUrl::fromLocalFile(QFINDTESTDATA("../ui/FormScrollView.qml"))
            .resolved(QUrl("WheelTest.qml")));
    QQuickWindow window;
    window.resize(400, 420);
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    qobject_cast<QQuickItem *>(root.get())->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    auto *pane = root->findChild<QQuickItem *>("nested");
    QVERIFY(pane);
    auto *view = pane->property("contentItem").value<QQuickItem *>();
    auto *form = root->property("contentItem").value<QQuickItem *>();
    QVERIFY(view && form);
    QTRY_VERIFY(view->property("contentHeight").toReal() > 300);
    QVERIFY(view->width() < pane->width());
    const auto wheel = [&](int angle, int pixels = 0) {
      const auto point =
          view->mapToScene(view->boundingRect().center()).toPoint();
      QWheelEvent event(point, window.mapToGlobal(point), {0, pixels},
                        {0, angle}, Qt::NoButton, Qt::NoModifier,
                        pixels ? Qt::ScrollUpdate : Qt::NoScrollPhase, false);
      QCoreApplication::sendEvent(&window, &event);
    };
    const auto y = [](QQuickItem *item) {
      return item->property("contentY").toReal();
    };
    wheel(-120);
    QVERIFY(y(view) > 0);
    QTRY_VERIFY(y(view) >= 90);
    QCOMPARE(y(form), 0);
    const qreal end = view->property("contentHeight").toReal() - view->height();
    wheel(-12000);
    QTRY_COMPARE(y(view), end);
    QCOMPARE(y(form), 0);
    wheel(-120);
    QVERIFY(y(form) > 0);
    QTRY_VERIFY(y(form) >= 100);
    QCOMPARE(y(view), end);
    wheel(120, 13);
    QCOMPARE(y(view), end - 13);
    const auto stopped = y(form);
    QTest::qWait(130);
    QCOMPARE(y(form), stopped);
    QVERIFY(QMetaObject::invokeMethod(root.get(), "scrollToStart"));
    QCOMPARE(y(form), 0);

    // Without interpolation, keep the full wheel step and hand off at
    // exactly the same boundary. Pixel deltas must still be pixel deltas.
    auto prefs = appearance.preferences();
    prefs["theme"] = "hc-dark";
    QCOMPARE(appearance.save(prefs), QString{});
    QVERIFY(waitForFrame(window));
    wheel(-12000);
    QCOMPARE(y(view),
             view->property("contentHeight").toReal() - view->height());
    const auto bottom = y(view);
    wheel(-120);
    auto *input = root->property("wheelInput").value<QObject *>();
    QVERIFY(input);
    QCOMPARE(y(form), input->property("step").toReal());
    wheel(120, 10);
    QCOMPARE(y(view), bottom - 10);
  }

  void contextPickerKeepsAttachmentsInView() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    auto prefs = appearance.preferences();
    prefs["language"] = "en";
    prefs["interfacePx"] = 22;
    QCOMPARE(appearance.save(prefs), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
import QtQuick.Controls.Basic
ApplicationWindow {
    visible: true; width: 760; height: 336
    font: appearance.interfaceFont
    ContextPicker {
        id: sheet
        previewLabel: "reports/" + "archive-".repeat(8) + "/Review.md"
        backend: QtObject {
            property string previewTitle: "Review.md"
            property var evidence: ({id: "record"})
            property var activeProject: ({objects: [{id: "one", name: "Canvas"}]})
        }
    }
    Component.onCompleted: sheet.open()
}
)",
        QUrl::fromLocalFile(QFINDTESTDATA("../ui/ContextPicker.qml"))
            .resolved(QUrl("ContextTest.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window && QTest::qWaitForWindowActive(window));
    QTRY_VERIFY(
        window->activeFocusItem() &&
        window->activeFocusItem()->property("placeholderText").isValid());
    auto *address = window->activeFocusItem();
    auto *attach = visibleItem(window->contentItem(), "attachContextObject");
    auto *bar = visibleItem(window->contentItem(), "formScrollBar");
    QVERIFY(attach && bar);
    const auto inView = [&](QQuickItem *item) {
      const auto bounds =
          item->mapRectToItem(bar, QRectF(QPointF(), item->size()));
      return bounds.top() >= 0 && bounds.bottom() <= bar->height();
    };
    QTest::keyClick(window, Qt::Key_Tab);
    QTRY_VERIFY(attach->hasActiveFocus() && inView(attach));

    // Shrink only the width. A rewrapped paragraph must not push the
    // focused command out of the unchanged vertical viewport.
    window->resize(370, window->height());
    QVERIFY(waitForFrame(*window));
    QTRY_VERIFY(inView(attach));
    const auto readable = [](QQuickItem *button) {
      auto *body = button->property("contentItem").value<QQuickItem *>();
      QVERIFY(body && !body->childItems().isEmpty());
      auto *label = body->childItems().last();
      QVERIFY(!label->property("truncated").toBool());
      QVERIFY(button->boundingRect().contains(
          label->mapRectToItem(button, label->boundingRect())));
    };
    readable(attach);
    QTest::keyClick(window, Qt::Key_Tab);
    auto *evidence = window->activeFocusItem();
    QVERIFY(evidence);
    QCOMPARE(evidence->property("text").toString(),
             "Attach the evidence being viewed");
    QTRY_VERIFY(inView(evidence));
    readable(evidence);
    QTest::keyClick(window, Qt::Key_Tab);
    auto *file = window->activeFocusItem();
    QVERIFY(file && file->property("text").toString().endsWith("Review.md"));
    QTRY_VERIFY(inView(file));
    auto *hint = file->findChild<QObject *>("filePathHint");
    QVERIFY(hint);
    QTRY_VERIFY(hint->property("visible").toBool());
    const auto directoryName = QStringLiteral("reports/") +
                               QStringLiteral("archive-").repeated(8) + '/';
    QCOMPARE(hint->property("text").toString(), directoryName + "Review.md");
    QCOMPARE(hint->property("directory").toString(), directoryName);
    QCOMPARE(hint->property("pathLeaf").toString(), "Review.md");
    QTest::keyClick(window, Qt::Key_Backtab);
    QTRY_VERIFY(!hint->property("visible").toBool());
    QTRY_VERIFY(evidence->hasActiveFocus() && inView(evidence));
    window->resize(760, window->height());
    QVERIFY(waitForFrame(*window));
    for (auto *row : {evidence, file}) {
      QCOMPARE(row->width(), address->width());
      QCOMPARE(row->mapToScene(QPointF()).x(),
               address->mapToScene(QPointF()).x());
    }
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!visibleItem(window->contentItem(), "attachContextObject"));
  }

  void sessionModelSearchKeepsTheDraftVisible() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    auto prefs = appearance.preferences();
    prefs["language"] = "de";
    prefs["interfacePx"] = appearance.sizes().last();
    QCOMPARE(appearance.save(prefs), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    // The smallest main window, with the largest offered type size. Use a
    // local list, not a connection or a profile on disk.
    QQmlComponent component(&engine);
    component.setData(
        R"(
import QtQuick
import QtQuick.Controls.Basic
ApplicationWindow {
    id: host
    visible: true; width: 800; height: 560
    font: appearance.interfaceFont
    property int writes: 0
    SessionModelDialog {
        id: sheet
        parent: Overlay.overlay
        backend: QtObject {
            property bool modelConfigured: true
            property bool credentialBusy: false
            property var modelSettings: ({model:"studio"})
            property var sessionModel: ({projectId:"p", sessionId:"s", model:"studio",
                                          effort:"high", globalEffort:"high", overrides:{}})
            signal modelListResolved(int requestId, var models, string error)
            function requestModelList(ticket) {
                const ids = ["studio", "canvas", "cobalt", "film", "sky", "ink", "winter"]
                modelListResolved(ticket, ids.map(id => ({id:id})), "")
            }
            function updateSessionModel(value) { ++host.writes; return true }
        }
    }
    Component.onCompleted: sheet.showFor(false)
}
)",
        QUrl::fromLocalFile(QFINDTESTDATA("../ui/SessionModelDialog.qml"))
            .resolved(QUrl("SessionSearch.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window && QTest::qWaitForWindowActive(window));
    const auto item = [&](const QString &name) {
      return visibleItem(window->contentItem(), name);
    };
    auto *model = item("sessionModelName");
    auto *follow = item("sessionFollowModel");
    QVERIFY(model && follow);
    QTRY_VERIFY(model->hasActiveFocus());
    QVERIFY(waitForFrame(*window));
    QTest::keyClick(window, Qt::Key_Down);
    QTRY_VERIFY(item("modelFilter") && item("modelFilter")->hasActiveFocus());
    auto *filter = item("modelFilter");
    auto *rows = item("modelChoices");
    QVERIFY(rows);
    QTRY_COMPARE(rows->property("count").toInt(), 7);
    QVERIFY(waitForFrame(*window));
    // TextInput's boundingRect covers the text, not the whole field.
    const auto box = [](QQuickItem *field) {
      return field->mapRectToScene(QRectF(QPointF(), field->size()));
    };
    const auto menu = box(filter).united(box(rows));
    QVERIFY(QRectF(QPointF(), window->size()).contains(menu));
    QVERIFY(!menu.intersects(box(model)));
    const auto above = menu.bottom() < box(model).top();
    QTest::keyClick(window, Qt::Key_C);
    QTRY_COMPARE(rows->property("count").toInt(), 2);
    QTest::keyClick(window, Qt::Key_Down);
    QTRY_COMPARE(rows->property("currentIndex").toInt(), 1);
    QVERIFY(waitForFrame(*window));
    QVERIFY(above ? box(rows).bottom() < box(model).top()
                  : box(filter).top() > box(model).bottom());
    QCOMPARE(model->property("text").toString(), "studio");
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(model->hasActiveFocus());
    QVERIFY(follow->property("checked").toBool());
    QCOMPARE(model->property("text").toString(), "studio");

    // Enter stages a choice. Only the sheet's Save can apply it.
    QTest::keyClick(window, Qt::Key_Down);
    QTRY_VERIFY(filter->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_C);
    QTest::keyClick(window, Qt::Key_Down);
    QTest::keyClick(window, Qt::Key_Return);
    QTRY_VERIFY(model->hasActiveFocus());
    QCOMPARE(model->property("text").toString(), "cobalt");
    QVERIFY(!follow->property("checked").toBool());
    follow->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_Space);
    QCOMPARE(model->property("text").toString(), "studio");
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!item("sessionModelName"));
    QCOMPARE(root->property("writes").toInt(), 0);
  }

  void modelPickerWheelAndTrackpad() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQuickWindow window;
    window.resize(640, 480);
    QQuickItem field(window.contentItem());
    field.setSize({540, 36});
    window.show();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    QVariantList models;
    for (int i = 0; i < 40; ++i)
      models.append(QVariantMap{{"id", QString("model-%1").arg(i)}});
    const QString longId = "model-1/" + QString(85, 'm') + "-editor";
    models[1] = QVariantMap{{"id", longId}};
    QQmlComponent component(
        &engine, QUrl::fromLocalFile(QFINDTESTDATA("../ui/ModelPicker.qml")));
    std::unique_ptr<QObject> picker(component.createWithInitialProperties(
        {{"parent", QVariant::fromValue(&field)},
         {"fetching", false},
         {"currentId", "model-0"},
         {"models", models}}));
    QVERIFY2(picker, qPrintable(component.errorString()));
    QVERIFY(QMetaObject::invokeMethod(picker.get(), "show"));
    auto *filter = picker->findChild<QQuickItem *>("modelFilter");
    auto *list = picker->findChild<QQuickItem *>("modelChoices");
    QVERIFY(list && filter);
    QTRY_VERIFY(filter->hasActiveFocus() && list->height() > 0);
    QTRY_COMPARE(list->property("count").toInt(), 40);
    QTRY_COMPARE(list->height(),
                 7 * list->property("contentHeight").toReal() / models.size());
    const auto origin = list->mapToScene(QPointF());
    QTest::keyClick(&window, Qt::Key_Down);
    QCOMPARE(list->property("currentIndex").toInt(), 1);
    auto *preview = picker->findChild<QQuickItem *>("pickerPreview");
    QVERIFY(preview);
    QTRY_VERIFY(preview->isVisible());
    QCOMPARE(preview->property("text").toString(), longId);
    QCOMPARE(picker->property("currentId").toString(), "model-0");
    QCOMPARE(list->mapToScene(QPointF()), origin);
    QTest::keyClick(&window, Qt::Key_Up);
    QTRY_VERIFY(!preview->isVisible());
    QCOMPARE(list->mapToScene(QPointF()), origin);
    QCoreApplication::processEvents();
    const auto scroll = [&](int angle, int pixels,
                            Qt::ScrollPhase phase = Qt::NoScrollPhase) {
      const auto point = list->mapToScene(list->boundingRect().center());
      QWheelEvent event(point, window.mapToGlobal(point), {0, pixels},
                        {0, angle}, Qt::NoButton, Qt::NoModifier, phase, false);
      QCoreApplication::sendEvent(&window, &event);
    };
    const auto offset = [&] {
      return list->property("contentY").toReal() -
             list->property("originY").toReal();
    };
    const qreal row = list->property("contentHeight").toReal() / models.size();
    QVERIFY(row > 0);
    // One detent may also report a tiny pixel delta. Advance several
    // rows with overlap, without moving the keyboard or saved selection.
    scroll(-120, -3);
    QTRY_VERIFY(offset() >= 3 * row && !list->property("scrolling").toBool());
    const qreal notch = offset();
    QVERIFY(notch >= 5 * row && notch < list->height());
    for (int i = 0; i < 4; ++i)
      scroll(-30, 0);
    QTRY_VERIFY(qAbs(offset() - 2 * notch) < 1);
    // The first frame moves immediately. Opposite input discards queued
    // travel and reverses from the displayed offset, not the old target.
    scroll(-240, 0);
    const auto reverseAt = offset();
    QVERIFY(reverseAt > 2 * notch && reverseAt < 4 * notch);
    scroll(120, 0);
    QVERIFY(offset() < reverseAt);
    QTRY_VERIFY(qAbs(offset() - (reverseAt - notch)) < 1);
    // Precision input interrupts an outstanding notch, including momentum.
    scroll(-120, 0);
    const auto before = offset();
    scroll(120, 17, Qt::ScrollUpdate);
    QCOMPARE(offset(), before - 17);
    scroll(0, -8, Qt::ScrollMomentum);
    QTRY_VERIFY(!list->property("scrolling").toBool());
    QCOMPARE(offset(), before - 9);
    QCOMPARE(list->property("currentIndex").toInt(), 0);
    QCOMPARE(picker->property("currentId").toString(), "model-0");
    QVERIFY(filter->hasActiveFocus());
    scroll(-12000, 0);
    QTRY_VERIFY(list->property("atYEnd").toBool());
    scroll(-120, 0);
    QVERIFY(list->property("atYEnd").toBool());
    scroll(120, 0);
    QTest::keyClick(&window, Qt::Key_PageDown);
    QTRY_VERIFY(!list->property("scrolling").toBool());
    QCOMPARE(list->property("currentIndex").toInt(), 7);
    QVERIFY(offset() <= 7 * row && offset() >= row);
    scroll(-120, 0);
    filter->setProperty("text", "model-21");
    QTRY_COMPARE(list->property("count").toInt(), 1);
    QTRY_VERIFY(!list->property("scrolling").toBool());
    QCOMPARE(offset(), 0);
    QCOMPARE(picker->property("currentId").toString(), "model-0");
    QVERIFY(QMetaObject::invokeMethod(picker.get(), "close"));
  }

  void filteredTitleFitsWithoutAnotherCut() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(
        &engine, QUrl::fromLocalFile(QFINDTESTDATA("../ui/PickerLabel.qml")));
    const QString text =
        QStringLiteral("Design checklist for tablet and desktop: export the "
                       "icons first and verify each localized label");
    std::unique_ptr<QObject> label(component.createWithInitialProperties(
        {{"fullText", text},
         {"words", QStringList{QStringLiteral("export")}},
         {"highlighted", true},
         {"width", 480}}));
    QVERIFY2(label, qPrintable(component.errorString()));
    auto *slot = qobject_cast<QQuickItem *>(label.get());
    QVERIFY(slot);
    auto *title = visibleItem(slot, "pickerTitle");
    QVERIFY(title);
    // A fractional overhang used to let Quick put a second ellipsis
    // through the very word being searched for at some widths.
    for (int width = 160; width <= 400; ++width) {
      slot->setWidth(width);
      QCOMPARE(title->width(), width);
      const auto shown = title->property("text").toString();
      QVERIFY(shown.contains("export"));
      QVERIFY2(!title->property("truncated").toBool(), qPrintable(shown));
    }
  }

  void pickerBaselineSurvivesMixedScripts() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    auto prefs = appearance.preferences();
    prefs["language"] = "ar";
    prefs["interfacePx"] = 18;
    QCOMPARE(appearance.save(prefs), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQmlComponent component(
        &engine, QUrl::fromLocalFile(QFINDTESTDATA("../ui/PickerLabel.qml")));
    std::unique_ptr<QObject> label(component.createWithInitialProperties(
        {{"fullText", QStringLiteral("جهد الاستدلال")},
         {"words", QStringList{}},
         {"highlighted", true},
         {"secondary", true},
         {"width", 168}}));
    QVERIFY2(label, qPrintable(component.errorString()));
    auto *slot = qobject_cast<QQuickItem *>(label.get());
    QVERIFY(slot);
    auto *detail = visibleItem(slot, "pickerDetail");
    QVERIFY(detail);
    // Punctuation can pull in a second font with much taller line metrics.
    // Neither a new command nor its filtered excerpt should move the line.
    const auto height = slot->implicitHeight();
    const auto baseline = [&] {
      return detail->y() + detail->baselineOffset();
    };
    const auto start = baseline();
    QVERIFY(start > 0 && start < height);
    slot->setProperty("fullText", QStringLiteral("إضافة سياق… · @"));
    QCOMPARE(slot->implicitHeight(), height);
    QCOMPARE(baseline(), start);
    slot->setProperty("fullText",
                      QStringLiteral("تصدير المحادثة · الحافظة أو [ملف]"));
    slot->setProperty("words", QStringList{QStringLiteral("الحافظة")});
    QVERIFY(detail->property("text").toString().contains(
        QStringLiteral("الحافظة")));
    QCOMPARE(slot->implicitHeight(), height);
    QCOMPARE(baseline(), start);
  }

  void filteredPickerKeepsOriginalChoice() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    QQuickWindow window;
    window.resize(540, 460);
    QQuickItem field(window.contentItem());
    field.setSize({470, 36});
    window.show();
    QVERIFY(QTest::qWaitForWindowActive(&window));

    const QString id = QString(52, 'm') + "/Aurora-3/" + QString(52, 'z');
    const QString alias = "Studio collection / Aurora edition";
    const QVariantList models{
        QVariantMap{{"id", "aurora-2"}},
        QVariantMap{{"id", "tools"}, {"displayName", alias}},
        QVariantMap{{"id", id}, {"displayName", "Studio"}}};
    QQmlComponent component(
        &engine, QUrl::fromLocalFile(QFINDTESTDATA("../ui/ModelPicker.qml")));
    std::unique_ptr<QObject> picker(component.createWithInitialProperties(
        {{"parent", QVariant::fromValue(&field)},
         {"fetching", false},
         {"currentId", "aurora-2"},
         {"models", models}}));
    QVERIFY2(picker, qPrintable(component.errorString()));
    QVERIFY(QMetaObject::invokeMethod(picker.get(), "show"));
    auto *filter = picker->findChild<QQuickItem *>("modelFilter");
    auto *list = picker->findChild<QQuickItem *>("modelChoices");
    auto *preview = picker->findChild<QQuickItem *>("pickerPreview");
    QVERIFY(list && filter && preview);
    QTRY_VERIFY(filter->hasActiveFocus());
    const auto current = [&] {
      return list->property("currentItem").value<QQuickItem *>();
    };
    // A short ID can leave the entire matching alias visible.
    filter->setProperty("text", "aurora");
    QTest::keyClick(&window, Qt::Key_Down);
    QTRY_COMPARE(list->property("currentIndex").toInt(), 1);
    QVERIFY(current());
    auto *detail = visibleItem(current(), "pickerDetail");
    QVERIFY(detail);
    QTRY_COMPARE(detail->property("text").toString(), alias);
    QVERIFY(!detail->property("truncated").toBool());
    QCOMPARE(detail->property("color").value<QColor>(),
             appearance.chromeColor("FilterMatch", appearance.themeMode()));

    // Refine a live query while the long row is highlighted. Both the
    // delegates and their available widths change when the check goes away.
    QTest::keyClick(&window, Qt::Key_Down);
    QTRY_VERIFY(preview->isVisible());
    filter->setProperty("text", "aurora-3");
    QTRY_COMPARE(list->property("count").toInt(), 1);
    QTRY_VERIFY(preview->isVisible());
    QCOMPARE(preview->property("text").toString(), id);
    QVERIFY(current());
    auto *title = visibleItem(current(), "pickerTitle");
    QVERIFY(title);
    const auto shown = title->property("text").toString();
    QVERIFY(shown.contains("Aurora-3") && shown != id);
    QVERIFY(!title->property("truncated").toBool());
    QCOMPARE(current()->property("text").toString(), id);
    QCOMPARE(picker->property("currentId").toString(), "aurora-2");
    QVERIFY(filter->hasActiveFocus());
    QSignalSpy selected(picker.get(), SIGNAL(selected(QString, int, QVariant)));
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_COMPARE(selected.size(), 1);
    QCOMPARE(selected.front().front().toString(), id);
  }

  void subscriptionSignInNeedsApprovalAndSave() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    WorkspaceClient catalog(directory.path());
    engine.rootContext()->setContextProperty("catalog", &catalog);
    // Drive the production settings sheet. This double cannot open an actual
    // browser, contact a model or access the user's credential store.
    QQmlComponent mock(
        &engine, QUrl::fromLocalFile(QFINDTESTDATA("SubscriptionBackend.qml")));
    std::unique_ptr<QObject> backend(mock.create());
    QVERIFY2(backend, qPrintable(mock.errorString()));
    QQuickWindow window;
    window.resize(760, 640);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QQmlComponent component(
        &engine, QUrl::fromLocalFile(QFINDTESTDATA("../ui/ModelSettings.qml")));
    std::unique_ptr<QObject> page(component.createWithInitialProperties(
        {{"backend", QVariant::fromValue(backend.get())},
         {"parent", QVariant::fromValue(window.contentItem())}}));
    QVERIFY2(page, qPrintable(component.errorString()));
    const auto value = [&](const QString &expression) {
      return QQmlExpression(qmlContext(page.get()), page.get(), expression)
          .evaluate();
    };
    const auto find = [&](const char *name) {
      return visibleItem(window.contentItem(), name);
    };
    const auto click = [&](const char *name) {
      // The sheet relays out when a staged connection is dismissed. Do not
      // hit-test a stale position while the reopened sheet is polishing.
      QVERIFY(waitForFrame(window));
      QTRY_VERIFY(find(name) && find(name)->width() > 0 &&
                  find(name)->isEnabled());
      auto *item = find(name);
      QTest::mouseClick(
          &window, Qt::LeftButton, {},
          item->mapToScene(item->boundingRect().center()).toPoint());
    };
    QVERIFY(QMetaObject::invokeMethod(page.get(), "open"));
    QTRY_VERIFY(find("modelApiUrl") && find("modelApiKey") &&
                find("modelProtocol") && !find("subscriptionSignIn"));
    QVERIFY(!find("modelFallbackProtocol"));
    QTRY_VERIFY(find("subscriptionPlan") &&
                find("subscriptionPlan")->property("lineCount").toInt() == 1);
    QTRY_VERIFY(find("subscriptionSelector"));
    QCOMPARE(find("subscriptionSelector")->property("count").toInt(), 3);
    QCOMPARE(find("subscriptionSelector")->property("currentIndex").toInt(), 0);
    QCOMPARE(find("modelApiUrl")->property("text").toString(),
             "https://example.invalid/v1");
    QCOMPARE(value("values().imageInput").toString(), "disabled");
    captureSheet(window, engine, appearance, "subscription-settings");
    click("modelProtocol");
    QTRY_VERIFY(find("modelProtocol")->property("down").toBool());
    QCOMPARE(find("modelProtocol")->property("count").toInt(), 4);
    captureSheet(window, engine, appearance, "custom-api-protocols");
    QTest::keyClick(&window, Qt::Key_End);
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_VERIFY(find("modelFallbackProtocol"));
    QVERIFY(value("values().autoProtocol").toBool());
    QCOMPARE(value("values().protocol").toString(), "responses");
    click("modelFallbackProtocol");
    QTRY_VERIFY(find("modelFallbackProtocol")->property("down").toBool());
    QTest::keyClick(&window, Qt::Key_End);
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_COMPARE(value("values().protocol").toString(), "chat-completions");
    click("modelProtocol");
    QTRY_VERIFY(find("modelProtocol")->property("down").toBool());
    QTest::keyClick(&window, Qt::Key_Home);
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_VERIFY(!find("modelProtocol")->property("down").toBool());
    QVERIFY(!value("values().autoProtocol").toBool());
    QCOMPARE(value("values().protocol").toString(), "responses");
    const auto step = [&](Qt::Key key) {
      QTRY_VERIFY(page->property("opened").toBool());
      click("subscriptionSelector");
      QVERIFY(waitForFrame(window));
      QTRY_VERIFY(find("subscriptionSelector")->property("down").toBool());
      QTest::keyClick(&window, key);
      QTest::keyClick(&window, Qt::Key_Return);
    };
    find("modelApiKey")->setProperty("text", "unsaved-api-key");
    step(Qt::Key_Down);
    click("subscriptionSignIn");
    QTRY_COMPARE(value("backend.subscriptionLogin.status").toString(),
                 "requesting");
    QCOMPARE(backend->property("provider").toString(), "grok");
    value("backend.waiting()");
    QTRY_COMPARE(backend->property("opened").toInt(), 1);
    QTRY_VERIFY(find("subscriptionUserCode"));
    QCOMPARE(find("subscriptionUserCode")->property("text").toString(),
             "ABCD-EFGH");
    QVERIFY(find("subscriptionUserCode")->property("readOnly").toBool());
    captureSheet(window, engine, appearance, "grok-approval");
    click("subscriptionProceed");
    QTRY_COMPARE(backend->property("opened").toInt(), 2);
    click("subscriptionCancel");
    QTRY_COMPARE(value("backend.subscriptionLogin.status").toString(), "idle");
    QCOMPARE(find("modelApiKey")->property("text").toString(),
             "unsaved-api-key");
    click("subscriptionSignIn");
    value("backend.subscriptionLogin = {status:'failed',message:'denied'}");
    QTRY_VERIFY(find("subscriptionStatus"));
    QCOMPARE(find("subscriptionStatus")->property("text").toString(), "denied");
    click("subscriptionProceed");
    QTRY_COMPARE(value("backend.subscriptionLogin.status").toString(),
                 "requesting");
    value("backend.approve()");
    QTRY_VERIFY(!find("subscriptionStatus") && !find("modelApiKey") &&
                !find("modelProtocol"));
    QCOMPARE(value("values().url").toString(), "https://api.x.ai/v1");
    QCOMPARE(value("values().model").toString(), "grok-4.7");
    QCOMPARE(value("values().imageInput").toString(), "auto");
    QVERIFY(value("values().subscriptionDraft").toBool());
    QCOMPARE(value("backend.modelSettings.model").toString(), "local");
    captureSheet(window, engine, appearance, "grok-authorized");
    click("fetchModels");
    QTRY_COMPARE(value("listError").toString(), "Catalog unavailable");
    QVERIFY(value("backend.listed.settings.subscriptionDraft && "
                  "backend.listed.settings.subscription && "
                  "backend.listed.key === '' && !backend.listed.clear")
                .toBool());
    click("testModelConnection");
    QTRY_COMPARE(value("backend.sent.settings.subscription").toString(),
                 "grok");
    QVERIFY(value("backend.sent.key === '' && !backend.sent.clear").toBool());
    // Dismissing an approved draft must not switch the saved provider.
    QVERIFY(QMetaObject::invokeMethod(page.get(), "close"));
    QTRY_COMPARE(value("backend.subscriptionLogin.status").toString(), "idle");
    QCOMPARE(backend->property("saves").toInt(), 0);
    QVERIFY(QMetaObject::invokeMethod(page.get(), "open"));
    step(Qt::Key_Down);
    click("subscriptionSignIn");
    value("backend.approve()");
    QTRY_VERIFY(value("values().subscriptionDraft").toBool());
    click("saveModelSettings");
    QTRY_COMPARE(backend->property("saves").toInt(), 1);
    QCOMPARE(value("backend.sent.mcp").toString(), "my-mcp");
    QVERIFY(value("backend.sent.key === '' && !backend.sent.clear").toBool());
    QTRY_VERIFY(!page->property("visible").toBool());
    QVERIFY(QMetaObject::invokeMethod(page.get(), "open"));
    QTRY_VERIFY(find("subscriptionSignOut"));
    QVERIFY(!value("values().subscriptionDraft").toBool());
    QVERIFY(!find("modelApiKey") && !find("modelProtocol"));
    captureSheet(window, engine, appearance, "grok-connected");
    click("subscriptionSignOut");
    click("subscriptionCancel");
    QCOMPARE(value("backend.modelSettings.subscription").toString(), "grok");
    // Use the real dropdown, not a provider flag set by the test.
    click("subscriptionSelector");
    QVERIFY(waitForFrame(window));
    QTRY_VERIFY(find("subscriptionSelector")->property("down").toBool());
    captureSheet(window, engine, appearance, "subscription-choices");
    QTest::keyClick(&window, Qt::Key_Down);
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_COMPARE(
        find("subscriptionSelector")->property("currentText").toString(),
        "OpenCode Go");
    QCOMPARE(value("values().subscription").toString(), "grok");
    click("subscriptionSignIn");
    QTRY_COMPARE(backend->property("provider").toString(), "opencode-go");
    value("backend.waiting()");
    QTRY_VERIFY(find("openCodePlanNotice"));
    captureSheet(window, engine, appearance, "opencode-approval");
    value("backend.approve()");
    QTRY_COMPARE(value("values().model").toString(), "kimi-k3");
    QCOMPARE(value("values().protocol").toString(), "chat-completions");
    QCOMPARE(value("values().url").toString(),
             "https://opencode.ai/inference/go");
    QCOMPARE(value("backend.modelSettings.subscription").toString(), "grok");
    click("saveModelSettings");
    QTRY_VERIFY(!page->property("visible").toBool());
    QVERIFY(QMetaObject::invokeMethod(page.get(), "open"));
    QTRY_VERIFY(find("subscriptionSelector"));
    QCOMPARE(find("subscriptionSelector")->property("currentIndex").toInt(), 2);
    captureSheet(window, engine, appearance, "opencode-connected");
    step(Qt::Key_Up);
    QTRY_COMPARE(find("subscriptionSelector")->property("currentIndex").toInt(),
                 1);
    click("subscriptionSignIn");
    QTRY_COMPARE(value("values().model").toString(), "grok-4.7");
    QVERIFY(!value("values().subscriptionDraft").toBool());
    QCOMPARE(backend->property("provider").toString(), "opencode-go");
    click("saveModelSettings");
    QTRY_VERIFY(!page->property("visible").toBool());
    QVERIFY(QMetaObject::invokeMethod(page.get(), "open"));
    // Switching to the saved API must be reversible without signing out.
    step(Qt::Key_Up);
    click("subscriptionSignIn");
    QTRY_VERIFY(find("modelApiUrl") && find("modelApiKey") &&
                find("modelProtocol"));
    QCOMPARE(value("values().url").toString(), "https://example.invalid/v1");
    QCOMPARE(value("values().model").toString(), "local");
    QCOMPARE(value("values().imageInput").toString(), "disabled");
    QVERIFY(value("hasSavedKey && !values().subscription").toBool());
    QVERIFY(find("modelApiKey")->property("text").toString().isEmpty());
    QCOMPARE(value("backend.modelSettings.subscription").toString(), "grok");
    captureSheet(window, engine, appearance, "custom-api-restored");
    find("modelApiKey")->setProperty("text", "new-api-key");
    click("testModelConnection");
    QTRY_COMPARE(value("backend.sent.key").toString(), "new-api-key");
    click("saveModelSettings");
    QTRY_VERIFY(!page->property("visible").toBool());
    QCOMPARE(value("backend.modelSettings.model").toString(), "local");
    QVERIFY(value("backend.savedSubscriptions.grok && "
                  "!!backend.savedSubscriptions['opencode-go']")
                .toBool());
    QVERIFY(QMetaObject::invokeMethod(page.get(), "open"));
    step(Qt::Key_Down);
    click("subscriptionSignIn");
    QTRY_COMPARE(value("values().subscription").toString(), "grok");
    click("saveModelSettings");
    QTRY_VERIFY(!page->property("visible").toBool());
    QVERIFY(QMetaObject::invokeMethod(page.get(), "open"));
    click("subscriptionSignOut");
    click("subscriptionProceed");
    QTRY_COMPARE(value("backend.modelSettings.model").toString(), "local");
  }

  void modelLimitFollowsOnlyTheCurrentSelection() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    engine.rootContext()->setContextProperty("windowFrame",
                                             QVariantMap{{"shadowMargin", 0}});
    WorkspaceClient catalog(directory.path());
    engine.rootContext()->setContextProperty("catalog", &catalog);
    QQmlComponent backendComponent(&engine);
    backendComponent.setData(
        "import QtQuick\n"
        "QtObject {\n"
        "function modelDefaults(id, url, context, output) { return "
        "catalog.modelDefaults(id, url, context, output) }\n"
        "property var modelSettings: ({protocol: \"responses\", url: "
        "\"https://example.invalid/v1\",\n"
        "model: \"sample\", contextTokens: 128000, outputTokens: 8192, "
        "followModelContext: true, anthropicVersion: \"2026-10-21\"})\n"
        "property var subscriptionLogin: ({status: \"idle\"})\n"
        "property bool credentialBusy: false\n"
        "property bool testingConnection: false\n"
        "property string credentialStatus: \"\"\n"
        "property string connectionStatus: \"\"\n"
        "property string mcpPath: \"\"\n"
        "property int ticket: 0\n"
        "property int listTicket: 0\n"
        "signal credentialChanged()\n"
        "signal modelSettingsSaved()\n"
        "signal modelListResolved(int id, var models, string error)\n"
        "function requestModelList(id, settings, key, clear) { listTicket = id "
        "}\n"
        "function cancelModelList() { listTicket = 0 }\n"
        "signal modelContextResolved(int id, int tokens, string error, var "
        "caps)\n"
        "function requestModelContext(id, settings, key, clear) { ticket = id "
        "}\n"
        "function cancelModelContext() {}\n"
        "function cancelConnectionTest() {}\n"
        "}\n",
        QUrl());
    std::unique_ptr<QObject> backend(backendComponent.create());
    QVERIFY2(backend, qPrintable(backendComponent.errorString()));
    QQuickWindow window;
    window.resize(1200, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const auto path = QFINDTESTDATA("../ui/ModelSettings.qml");
    QVERIFY(!path.isEmpty());
    QQmlComponent component(&engine, QUrl::fromLocalFile(path));
    std::unique_ptr<QObject> page(component.createWithInitialProperties(
        {{"backend", QVariant::fromValue(backend.get())},
         {"parent", QVariant::fromValue(window.contentItem())}}));
    QVERIFY2(page, qPrintable(component.errorString()));
    const auto value = [&](const QString &expression) {
      return QQmlExpression(qmlContext(page.get()), page.get(), expression)
          .evaluate();
    };
    const auto deliver = [&](int ticket, int limit) {
      return QMetaObject::invokeMethod(backend.get(), "modelContextResolved",
                                       Q_ARG(int, ticket), Q_ARG(int, limit),
                                       Q_ARG(QString, QString{}),
                                       Q_ARG(QVariant, QVariant{}));
    };
    QVERIFY(QMetaObject::invokeMethod(page.get(), "open"));
    QTRY_VERIFY(backend->property("ticket").toInt() > 0);
    const int first = backend->property("ticket").toInt();
    QVERIFY(!page->property("contextReady").toBool());
    QVERIFY(deliver(first, 1048576));
    QCOMPARE(value("values().contextTokens").toInt(), 1048576);
    QCOMPARE(value("values().outputTokens").toInt(), 8192);
    QCOMPARE(value("values().completionTokenField").toString(), "auto");
    QVERIFY(!page->findChild<QQuickItem *>("steerReplies"));
    QVERIFY(!value("values().steerReplies").isValid());
    auto *tokenField = page->findChild<QQuickItem *>("modelChatOutputField");
    auto *version = page->findChild<QQuickItem *>("modelApiVersion");
    auto *protocol = page->findChild<QQuickItem *>("modelProtocol");
    QVERIFY(tokenField && version && protocol);
    QVERIFY(!tokenField->isVisible() && !version->isVisible());
    protocol->setProperty("currentIndex", 1);
    QVERIFY(!tokenField->isVisible() && version->isVisible());
    version->setProperty("text", "incomplete");
    protocol->setProperty("currentIndex", 2);
    QVERIFY(tokenField->isVisible() && !version->isVisible());
    QCOMPARE(value("values().anthropicVersion").toString(), "2026-10-21");
    tokenField->setProperty("currentIndex", 2);
    QCOMPARE(value("values().completionTokenField").toString(), "max_tokens");
    protocol->setProperty("currentIndex", 0);
    QCOMPARE(value("values().completionTokenField").toString(), "auto");
    QVERIFY(value("values().followModelContext").toBool());
    auto *fetch = page->findChild<QQuickItem *>("fetchModels");
    QVERIFY(fetch);
    QTRY_VERIFY(fetch->isVisible() && fetch->isEnabled() && fetch->width() > 0);
    QVERIFY(QTest::qWaitForWindowActive(&window));
    const auto clickFetch = [&] {
      QCoreApplication::processEvents();
      QTest::mouseClick(
          &window, Qt::LeftButton, {},
          fetch->mapToScene(fetch->boundingRect().center()).toPoint());
    };
    // A saved model is editable before a list has been fetched. Open from
    // the field itself; the separate refresh command is not a prerequisite.
    auto *arrow = page->findChild<QQuickItem *>("chooseModel");
    QVERIFY(arrow && arrow->isVisible() && arrow->isEnabled());
    QCOMPARE(backend->property("listTicket").toInt(), 0);
    const auto clickArrow = [&] {
      QTest::mouseClick(
          &window, Qt::LeftButton, {},
          arrow->mapToScene(arrow->boundingRect().center()).toPoint());
    };
    clickArrow();
    QTRY_VERIFY(backend->property("listTicket").toInt() > 0);
    auto *filter = page->findChild<QQuickItem *>("modelFilter");
    QVERIFY(filter);
    QTRY_VERIFY(filter->hasActiveFocus());
    QTest::keyClick(&window, Qt::Key_F);
    value("backend.modelListResolved(backend.listTicket, "
          "[{id:'sample'}, {id:'family/second', contextTokens:200000, "
          "capabilities:{max_output_tokens:4096,effort:{supported_levels:"
          "['low','high'],default_level:'high'}}}], '')");
    QCOMPARE(filter->property("text").toString(), "f");
    QCOMPARE(value("values().model").toString(), "sample");
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_COMPARE(value("values().model").toString(), "family/second");
    const int ticket = backend->property("listTicket").toInt();
    QTest::keyClick(&window, Qt::Key_Down, Qt::AltModifier);
    QTRY_VERIFY(filter->hasActiveFocus());
    QCOMPARE(backend->property("listTicket").toInt(), ticket);
    auto *choices = page->findChild<QQuickItem *>("modelChoices");
    QVERIFY(choices);
    QTRY_COMPARE(choices->property("currentIndex").toInt(), 1);
    QTest::keyClick(&window, Qt::Key_Up);
    QTRY_COMPARE(choices->property("currentIndex").toInt(), 0);
    QCOMPARE(value("values().model").toString(), "family/second");
    // The dark contrast theme has a transparent menu highlight. Its
    // outline must follow the keyboard, not the checked (saved) ID.
    QQmlExpression border(qmlContext(choices), choices,
                          "currentItem.background.border.width");
    auto preferences = appearance.preferences();
    for (const auto *theme : {"light", "hc-light", "hc-dark", "dark"}) {
      preferences["theme"] = theme;
      QVERIFY(appearance.save(preferences).isEmpty());
      QTRY_COMPARE(border.evaluate().toInt(),
                   appearance.highContrast() ? 1 : 0);
      QVERIFY(!border.hasError());
    }
    QTest::keyClick(&window, Qt::Key_Down);
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_VERIFY(!filter->hasActiveFocus());
    QCOMPARE(value("values().model").toString(), "family/second");
    QCOMPARE(value("values().contextTokens").toInt(), 200000);
    QCOMPARE(value("values().capabilities.max_output_tokens").toInt(), 4096);
    QCOMPARE(value("efforts.join(',')").toString(), ",low,high");
    QCOMPARE(backend->property("ticket").toInt(), first);
    QVERIFY(QMetaObject::invokeMethod(page.get(), "invalidateLimit"));
    QVERIFY(QMetaObject::invokeMethod(page.get(), "checkLimit"));
    const int second = backend->property("ticket").toInt();
    QVERIFY(second > first);
    QVERIFY(deliver(first, 999999));
    QVERIFY(!page->property("contextReady").toBool());
    QVERIFY(deliver(second, 0));
    QVERIFY(page->property("contextReady").toBool());
    QVERIFY(!value("values().followModelContext").toBool());
    QVERIFY(!page->property("limitMessage").toString().isEmpty());
    clickFetch();
    value("backend.modelListResolved(backend.listTicket, [], 'HTTP 403')");
    QCOMPARE(page->property("listError").toString(), "HTTP 403");
    QCOMPARE(value("values().model").toString(), "family/second");
    QVERIFY(arrow->isVisible() && arrow->isEnabled());
    QVERIFY(fetch->isEnabled());
    clickFetch();
    QVERIFY(backend->property("listTicket").toInt() > 0);
    value("backend.modelListResolved(backend.listTicket, "
          "[{id:'manual', contextTokens:987654}], '')");
    QTRY_VERIFY(filter->hasActiveFocus());
    const auto manualLimit = value("values().contextTokens").toInt();
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_COMPARE(value("values().model").toString(), "manual");
    QCOMPARE(value("values().contextTokens").toInt(), manualLimit);
    QVERIFY(!value("values().followModelContext").toBool());

    // Search a family label, choose its wire ID and resolve the limits offline.
    clickFetch();
    value("backend.modelListResolved(backend.listTicket, "
          "[{id:'other'}, {id:'morph-dsv41flash-1214', "
          "displayName:'DeepSeek V4.1 Flash'}], '')");
    QTRY_VERIFY(filter->hasActiveFocus());
    filter->setProperty("text", "deepseek");
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_COMPARE(value("values().model").toString(), "morph-dsv41flash-1214");
    QCOMPARE(value("values().contextTokens").toInt(), 1048576);
    QCOMPARE(value("values().outputTokens").toInt(), 256000);
    QVERIFY(value("values().useModelDefaults").toBool());
    auto *out = page->findChild<QQuickItem *>("modelOutputLimit");
    QVERIFY(out);
    out->setProperty("text", "32000");
    QVERIFY(QMetaObject::invokeMethod(out, "textEdited"));
    QVERIFY(!value("values().useModelDefaults").toBool());
    QCOMPARE(value("values().outputTokens").toInt(), 32000);
    QCOMPARE(value("values().contextTokens").toInt(), 1048576);
    clickFetch();
    QTRY_VERIFY(filter->hasActiveFocus());
    value("backend.modelListResolved(backend.listTicket, "
          "[{id:'other'}, {id:'morph-dsv41flash-1214'}], '')");
    // Refresh must not put Enter on a different ID when the response arrives.
    QTRY_COMPARE(choices->property("currentIndex").toInt(), 1);
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_VERIFY(!filter->hasActiveFocus());
    QCOMPARE(value("values().model").toString(), "morph-dsv41flash-1214");
    QCOMPARE(value("values().outputTokens").toInt(), 32000);
    auto *defaults = page->findChild<QQuickItem *>("useModelDefaults");
    QVERIFY(defaults);
    QVERIFY(QMetaObject::invokeMethod(defaults, "click"));
    QCOMPARE(value("values().outputTokens").toInt(), 256000);
    auto *name = page->findChild<QQuickItem *>("modelName");
    QVERIFY(name);
    name->setProperty("text", "gpt-5.3-codex");
    QVERIFY(QMetaObject::invokeMethod(name, "textEdited"));
    QCOMPARE(value("values().contextTokens").toInt(), 400000);
    QCOMPARE(value("values().outputTokens").toInt(), 128000);
    name->setProperty("text", "gpt-5.3-codex-private");
    QVERIFY(QMetaObject::invokeMethod(name, "textEdited"));
    QCOMPARE(value("values().contextTokens").toInt(), 128000);
    QCOMPARE(value("values().outputTokens").toInt(), 8192);
    QVERIFY(!value("values().useModelDefaults").toBool());
    clickFetch();
    QVERIFY(backend->property("listTicket").toInt() > 0);
    QVERIFY(QMetaObject::invokeMethod(page.get(), "close"));
    QTRY_COMPARE(backend->property("listTicket").toInt(), 0);

    QVERIFY(QMetaObject::invokeMethod(page.get(), "open"));
    QTRY_VERIFY(arrow->isVisible() && arrow->isEnabled());
    QCOMPARE(value("values().model").toString(), "sample");
    clickArrow();
    QTRY_VERIFY(backend->property("listTicket").toInt() > 0);
    const int cancelled = backend->property("listTicket").toInt();
    QTRY_VERIFY(filter->hasActiveFocus());
    QTest::keyClick(&window, Qt::Key_Escape);
    QTRY_COMPARE(backend->property("listTicket").toInt(), 0);
    value(QString("backend.modelListResolved(%1, [{id:'late'}], '')")
              .arg(cancelled));
    QVERIFY(!filter->hasActiveFocus());
    QCOMPARE(value("values().model").toString(), "sample");
    QVERIFY(QMetaObject::invokeMethod(page.get(), "close"));

    // Selection is by wire value, not the index of a provider-specific row.
    value("backend.modelSettings = {protocol:'chat-completions', "
          "url:'https://api.deepseek.com/v1', model:'deepseek-flash', "
          "contextTokens:1048576, outputTokens:256000, reasoningEffort:'off'}");
    QVERIFY(QMetaObject::invokeMethod(page.get(), "load"));
    QCOMPARE(value("efforts.join(',')").toString(), ",off,low,high,max");
    QCOMPARE(value("values().reasoningEffort").toString(), "off");
    page->setProperty("selectedEffort", "medium");
    QCOMPARE(value("values().reasoningEffort").toString(), "high");
    page->setProperty("selectedEffort", "xhigh");
    QCOMPARE(value("values().reasoningEffort").toString(), "high");
    value("backend.modelSettings.url = 'https://gateway.example.org/v1'");
    QVERIFY(QMetaObject::invokeMethod(page.get(), "load"));
    QCOMPARE(value("efforts.join(',')").toString(),
             ",low,medium,high,xhigh,max");
    QCOMPARE(value("values().reasoningEffort").toString(), "");
    page->setProperty("selectedEffort", "xhigh");
    QCOMPARE(value("values().reasoningEffort").toString(), "xhigh");
  }

  void editAndSaveInTheAppearancePage() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    const auto defaults = appearance.preferences();
    const auto path = QFINDTESTDATA("../ui/AppearanceSettings.qml");
    QVERIFY(!path.isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appearance", &appearance);
    connect(&appearance, &HarnessAppearance::languageChanged, &engine,
            &QQmlEngine::retranslate);
    QQmlComponent component(&engine, QUrl::fromLocalFile(path));
    std::unique_ptr<QObject> page(component.create());
    QVERIFY2(page, qPrintable(component.errorString()));
    auto *language = page->findChild<QObject *>("harnessLanguage");
    auto *colors = page->findChild<QObject *>("harnessTheme");
    QVERIFY(language && colors);
    QVERIFY(QMetaObject::invokeMethod(page.get(), "load"));
    QCOMPARE(language->property("count").toInt(),
             interfaceLanguages().size() + 2);
    QCOMPARE(language->property("currentValue").toString(), "workbench");
    language->setProperty("currentIndex",
                          interfaceLanguages().indexOf("zh-CN") + 2);
    auto *sample = page->findChild<QObject *>("appearancePreview");
    QVERIFY(sample);
    const auto originalMode = appearance.themeMode();
    for (int index : {2, 4, 5, 3}) {
      colors->setProperty("currentIndex", index);
      QCOMPARE(sample->property("mode").toInt(), index - 2);
      QCOMPARE(appearance.themeMode(), originalMode);
      QCOMPARE(appearance.preferences(), defaults);
      QCOMPARE(sample->property("accent").value<QColor>(),
               appearance.chromeColor("IconNavigation", index - 2));
    }
    QCOMPARE(language->property("currentText").toString(), "简体中文");
    QCOMPARE(appearance.preferences(), defaults);
    QQmlExpression save(qmlContext(page.get()), page.get(),
                        "appearance.save(values())");
    QVERIFY(save.evaluate().toString().isEmpty());
    QVERIFY2(!save.hasError(), qPrintable(save.error().toString()));
    QCOMPARE(appearance.language(), "zh-CN");
    QVERIFY(appearance.light());
    QVERIFY(QMetaObject::invokeMethod(page.get(), "load"));
    QCOMPARE(colors->property("currentText").toString(), "浅色");
    QVERIFY(QMetaObject::invokeMethod(page.get(), "restoreDefaults"));
    QCOMPARE(language->property("currentText").toString(), "跟随 NeverD");
    QCOMPARE(appearance.language(), "zh-CN");
    QVERIFY(save.evaluate().toString().isEmpty());
    QCOMPARE(appearance.preferences(), defaults);
  }

  void desktopReadingFacesAndSizing() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const qreal unit =
        72.0 / QGuiApplication::primaryScreen()->logicalDotsPerInchY();
    auto font = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    font.setPointSizeF(13 * unit);
    HarnessAppearance appearance(directory.path(), font);
    appearance.refresh();
    // A compact workbench UI should not make the actual article smaller.
    QCOMPARE(appearance.interfaceFont().pointSizeF(), 13 * unit);
    QCOMPARE(QFontInfo(appearance.interfaceFont()).pixelSize(), 13);
    QCOMPARE(appearance.conversationPoints(), 14 * unit);
    QCOMPARE(appearance.codePoints(), 13 * unit);
    QCOMPARE(appearance.defaults()["conversationPx"].toInt(), 14);
    QCOMPARE(appearance.adjustReadingSize(1), 15);
    QCOMPARE(appearance.adjustReadingSize(0), 14);
    auto prefs = appearance.preferences();
    prefs["conversationPx"] = 12;
    for (const auto &region : {"JP", "KR", "TC", "SC"}) {
      const auto lang = QString(region);
      prefs["language"] = lang == "JP"   ? "ja"
                          : lang == "KR" ? "ko"
                          : lang == "TC" ? "zh-TW"
                                         : "zh-CN";
      QVERIFY(appearance.save(prefs).isEmpty());
      const QString cjk = QStringLiteral("Noto Sans CJK ") + lang;
      const auto ui = appearance.interfaceFont();
      QVERIFY(ui.isFeatureSet(QFont::Tag("locl")));
      QCOMPARE(ui.featureValue(QFont::Tag("locl")), 0u);
      QCOMPARE(ui.families(),
               (QStringList{"Noto Sans", cjk, "Noto Sans Arabic",
                            "Noto Sans Symbols 2", "JetBrains Mono NL"}));
      QCOMPARE(QFontDatabase::applicationFallbackFontFamilies(QChar::Script_Han)
                   .value(0),
               cjk);
      QCOMPARE(
          QFontDatabase::applicationFallbackFontFamilies(QChar::Script_Arabic)
              .value(0),
          "Noto Sans Arabic");
#ifdef Q_OS_WIN
      QCOMPARE(ui.hintingPreference(), QFont::PreferNoHinting);
#else
      QCOMPARE(ui.hintingPreference(), QFont::PreferVerticalHinting);
#endif
      QCOMPARE(appearance.conversationPoints(), 12 * unit);
      QCOMPARE(appearance.codePoints(), 13 * unit);
    }
  }

  void automaticReadingSizesStayIndependentOfOverrides() {
    QTemporaryDir directory;
    const auto unit =
        72.0 / QGuiApplication::primaryScreen()->logicalDotsPerInchY();
    QFont desktop = QGuiApplication::font();
    desktop.setPointSizeF(14 * unit);
    HarnessAppearance appearance(directory.path(), desktop);
    appearance.refresh();
    const auto defaults = appearance.defaults();
    QCOMPARE(defaults.value("interfacePx").toInt(), 14);
    QCOMPARE(defaults.value("conversationPx").toInt(), 14);
    QCOMPARE(defaults.value("codePx").toInt(), 13);
    QCOMPARE(appearance.conversationPoints(), 14 * unit);
    QCOMPARE(appearance.codePoints(), 13 * unit);

    auto values = appearance.preferences();
    values["interfacePx"] = 18;
    QVERIFY(appearance.save(values).isEmpty());
    QCOMPARE(appearance.interfaceFont().pointSizeF(), 18 * unit);
    QCOMPARE(appearance.conversationPoints(), 14 * unit);
    QCOMPARE(appearance.codePoints(), 13 * unit);
    QCOMPARE(appearance.defaults(), defaults);
  }

  void readingZoomBoundsAndReset() {
    QTemporaryDir directory;
    const auto unit =
        72.0 / QGuiApplication::primaryScreen()->logicalDotsPerInchY();
    auto desktop = QGuiApplication::font();
    desktop.setPointSizeF(14.25 * unit);
    HarnessAppearance appearance(directory.path(), desktop);
    appearance.refresh();
    QCOMPARE(appearance.adjustReadingSize(20), 28);
    QCOMPARE(appearance.conversationPoints(), 28 * unit);
    QCOMPARE(appearance.adjustReadingSize(-20), 11);
    QCOMPARE(appearance.codePoints(), 11 * unit);
    QCOMPARE(appearance.adjustReadingSize(0), 14);
    QCOMPARE(appearance.conversationPoints(), 14.25 * unit);
    QCOMPARE(appearance.codePoints(), 13.25 * unit);
    auto prefs = appearance.preferences();
    prefs["conversationPx"] = 16;
    prefs["codePx"] = 20;
    QVERIFY(appearance.save(prefs).isEmpty());
    QCOMPARE(appearance.adjustReadingSize(20), 28);
    QCOMPARE(appearance.codePoints(), 28 * unit);
    prefs["theme"] = "light";
    QVERIFY(appearance.save(prefs).isEmpty());
    QCOMPARE(appearance.conversationPoints(), 28 * unit);
    prefs["codePx"] = 18;
    QVERIFY(appearance.save(prefs).isEmpty());
    QCOMPARE(appearance.conversationPoints(), 16 * unit);
    QCOMPARE(appearance.codePoints(), 18 * unit);
  }

  void defaultAndOverride() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QFont font("Sans Serif", 11);
    QVariantMap saved;
    {
      HarnessAppearance appearance(directory.path(), font);
      appearance.refresh();
      QCOMPARE(appearance.language(), workbenchLanguage());
      QCOMPARE(appearance.preferences()["theme"].toString(), "workbench");
      QCOMPARE(appearance.interfaceFont().pointSizeF(), 11.0);
      const auto defaults = appearance.preferences();
      QVERIFY(appearance.save(defaults).isEmpty());
      QVERIFY(!QFile::exists(directory.filePath("appearance.json")));
      saved = defaults;
      saved["language"] = "zh-CN";
      saved["theme"] = "hc-light";
      saved["interfacePx"] = 15;
      saved["conversationPx"] = 18;
      saved["codePx"] = 13;
      QVERIFY(appearance.save(saved).isEmpty());
      QCOMPARE(appearance.language(), "zh-CN");
      QCOMPARE(interfaceLanguage(), "zh-CN");
      QCOMPARE(QCoreApplication::translate("WorkspaceSettings", "Appearance"),
               "外观");
      QCOMPARE(appearance.themeMode(),
               int(HarnessAppearance::HighContrastLight));
      const auto unit =
          72.0 / QGuiApplication::primaryScreen()->logicalDotsPerInchY();
      QCOMPARE(appearance.interfaceFont().pointSizeF(), 15 * unit);
      QCOMPARE(appearance.conversationPoints(), 18 * unit);
      QCOMPARE(appearance.codePoints(), 13 * unit);
      auto changed = saved;
      changed["codePx"] = 24;
      QVERIFY(appearance.save(changed).isEmpty());
      QCOMPARE(appearance.conversationPoints(), 18 * unit);
      QCOMPARE(appearance.codePoints(), 24 * unit);
      saved = changed;
    }
    HarnessAppearance reopened(directory.path(), font);
    reopened.refresh();
    QCOMPARE(reopened.preferences(), saved);
    QCOMPARE(reopened.language(), "zh-CN");
    QVERIFY(reopened.highContrast());
    QVERIFY(reopened.light());
    QTemporaryDir other;
    QVERIFY(other.isValid());
    HarnessAppearance independent(other.path(), font);
    independent.refresh();
    QCOMPARE(independent.language(), workbenchLanguage());
    QCOMPARE(independent.preferences()["codePx"].toInt(), 0);
  }

  void languageCatalogsAndDirection() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 10));
    appearance.refresh();
    WorkspaceClient workspace(directory.path());
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    connect(&appearance, &HarnessAppearance::languageChanged, &workspace,
            [&] { workspace.setLanguage(appearance.language()); });
    QStringList languages;
    for (const auto &entry : appearance.languages()) {
      const auto code = entry.toMap()["id"].toString();
      languages.append(code);
      auto values = appearance.preferences();
      values["language"] = code;
      QVERIFY(appearance.save(values).isEmpty());
      QCOMPARE(appearance.language(), code);
      QCOMPARE(QGuiApplication::isRightToLeft(), code == "ar");
      const auto label =
          QCoreApplication::translate("WorkspaceSettings", "Appearance");
      QCOMPARE(label == "Appearance", code == "en");
      for (const auto *text : {"API or subscription sign-in", "Custom API"}) {
        const auto label =
            QCoreApplication::translate("SubscriptionConnection", text);
        QCOMPARE(label == text, code == "en");
      }
      const auto approval =
          QCoreApplication::translate("neverd::harness::HarnessController",
                                      "Unknown object approval state.");
      QCOMPARE(approval == "Unknown object approval state.", code == "en");
      // The running CLI must use the GUI's new language, including a switch
      // back to English. An invalid command path never launches a provider.
      const auto expected =
          QCoreApplication::translate("neverd::harness::ToolCatalog",
                                      "Tool commands, manifests and catalogs "
                                      "require absolute local paths.");
      QCOMPARE(expected.startsWith("Tool commands,"), code == "en");
      const auto result =
          workspace.manageTools({"add-mcp", "sample", "--", "relative-path"});
      QCOMPARE(result.value("error").toString(), expected);
    }
    QCOMPARE(languages, interfaceLanguages());
    auto values = appearance.preferences();
    values["language"] = "en";
    QVERIFY(appearance.save(values).isEmpty());
    QVERIFY(!appearance.rightToLeft());
    QCOMPARE(QCoreApplication::translate("WorkspaceSettings", "Appearance"),
             "Appearance");
  }

  void systemLanguages() {
    QCOMPARE(appearance::systemLanguage({"zh-Hant-HK"}), "zh-TW");
    QCOMPARE(appearance::systemLanguage({"zh-Hans-SG"}), "zh-CN");
    QCOMPARE(appearance::systemLanguage({"nl-NL", "de-AT"}), "de");
    QCOMPARE(appearance::systemLanguage({"nl-NL"}), "en");
  }

  void restoreInheritedChoices() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    const auto defaults = appearance.preferences();
    const auto inheritedMode = appearance.themeMode();
    auto values = defaults;
    values["language"] = "system";
    values["theme"] = "system";
    values["interfacePx"] = 20;
    QVERIFY(appearance.save(values).isEmpty());
    QCOMPARE(appearance.language(),
             appearance::systemLanguage(QLocale::system().uiLanguages()));
    for (const auto &entry : QList<QPair<QString, int>>{
             {"dark", HarnessAppearance::Dark},
             {"light", HarnessAppearance::Light},
             {"hc-dark", HarnessAppearance::HighContrastDark},
             {"hc-light", HarnessAppearance::HighContrastLight}}) {
      values["theme"] = entry.first;
      QVERIFY(appearance.save(values).isEmpty());
      QCOMPARE(appearance.themeMode(), entry.second);
    }
    QVERIFY(appearance.save(defaults).isEmpty());
    QCOMPARE(appearance.language(), workbenchLanguage());
    QCOMPARE(appearance.themeMode(), inheritedMode);
    QCOMPARE(appearance.interfaceFont().pointSizeF(), 11.0);
  }

  void failedSavePreservesLastGoodChoices() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
    const auto valid = appearance.preferences();
    auto values = valid;
    values["followUp"] = "unknown";
    QVERIFY(!appearance.save(values).isEmpty());
    values = valid;
    values["language"] = "unsupported";
    QVERIFY(!appearance.save(values).isEmpty());
    values["language"] = "de";
    values["codePx"] = 99;
    QVERIFY(!appearance.save(values).isEmpty());
    values["codePx"] = 16;
    QVERIFY(QDir(directory.path()).mkdir("appearance.json"));
    QVERIFY(!appearance.save(values).isEmpty());
    QCOMPARE(appearance.preferences(), valid);
    QCOMPARE(appearance.language(), workbenchLanguage());
  }
};

// QTEST_MAIN forces 96 DPI for fonts, even when the screen reports a
// different DPI. Measure the same captions as the standalone application.
int main(int argc, char **argv) {
  QGuiApplication app(argc, argv);
  HarnessAppearanceTests tests;
  return QTest::qExec(&tests, argc, argv);
}

#include "HarnessAppearanceTests.moc"
