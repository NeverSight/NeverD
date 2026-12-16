//===- HarnessAppearanceTests.cpp - Standalone UI preferences -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise standalone overrides without writing the workbench's settings.
//===----------------------------------------------------------------------===//

#include "app/MarkdownDocument.h"
#include "client/WorkspaceClient.h"
#include "platform/HarnessAppearance.h"
#include "platform/Translation.h"
#include "platform/WorkbenchSettings.h"

#include <QClipboard>
#include <QFile>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QLocale>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScreen>
#include <QTemporaryDir>
#include <QUrl>
#include <QtTest>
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

private slots:
  void initTestCase() {
    const auto theme = QFINDTESTDATA("../ui/Theme.qml");
    QVERIFY(!theme.isEmpty());
    qmlRegisterSingletonType(QUrl::fromLocalFile(theme), "NeverD.Harness", 1, 0,
                             "Theme");
    qmlRegisterType<MarkdownDocument>("NeverD.Harness", 1, 0,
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
    QTRY_COMPARE(usageText(), oneLine);
    // A column too narrow for the line gives the cache figure its own, and
    // a wide one takes it back.
    list->setWidth(260);
    QTRY_COMPARE(usageText(), QString(oneLine).replace(" · Cache", "\nCache"));
    list->setWidth(640);
    QTRY_COMPARE(usageText(), oneLine);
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
    appearance.refresh();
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
    label->setProperty("run", QVariantMap{{"tokens", 100}, {"limit", 500}});
    QVERIFY(label->property("text").toString().contains('/'));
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
  }

  void composerSpeedTracksTheCurrentConversation() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    appearance.refresh();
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
    session["running"] = true;
    session["contextUsage"] = QVariantMap{};
    label->setProperty("session", session);
    QCOMPARE(text(), QLocale().toString(62.5, 'f', 1) + " TPS");
    session["contextUsage"] =
        QVariantMap{{"run", QVariantMap{{"liveTps", 28.7}}}};
    label->setProperty("session", session);
    QCOMPARE(text(), "≈" + QLocale().toString(28.7, 'f', 1) + " TPS");
    const auto live = text();
    session["contextUsage"] = QVariantMap{{"run", QVariantMap{{"liveTps", 0}}}};
    label->setProperty("session", session);
    QCOMPARE(text(), live);
    session["contextUsage"] = QVariantMap{};
    label->setProperty("session", session);
    QCOMPARE(text(), live);
    session["running"] = false;
    answer["status"] = "cancelled";
    session["messages"] = QVariantList{answer};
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
  }

  void slashCommandsKeepFocusAndStayOutOfTheSendQueue() {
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
ChatComposer {
    width: 340; height: 80; y: 340
    property string action: ""
    commands: [
        {key: "model", label: "Configure", icon: "options", run: () => action = "model"},
        {key: "memory", label: "Notes", icon: "file", run: () => action = "memory"},
        {key: "goal", label: "Objective", icon: "bookmark", acceptsText: true,
         run: value => action = "goal:" + value}
    ]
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
    set("/NOTES");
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
    auto *rows = menu->property("contentItem").value<QQuickItem *>();
    QVERIFY(rows);
    QTRY_VERIFY(rows->property("currentItem").value<QQuickItem *>());
    auto *item = rows->property("currentItem").value<QQuickItem *>();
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
  }

  void exportCommandsUseTheFocusedConversation() {
    QTemporaryDir directory;
    HarnessAppearance appearance(directory.path(), QFont("Sans Serif", 11));
    QCOMPARE(useEnglish(appearance), QString{});
    WorkspaceClient workspace(directory.path());
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
    workspace.setDraft("Before the fork");
    QVERIFY(workspace.saveRequest(""));
    QVERIFY(workspace.createSideChat());
    workspace.setDraft("Only in main");
    QVERIFY(workspace.saveRequest(""));

    QQmlEngine engine;
    auto *context = engine.rootContext();
    context->setContextProperty("appearance", &appearance);
    context->setContextProperty("controller", &workspace);
    context->setContextProperty("windowFrame",
                                QVariantMap{{"shadowMargin", 0},
                                            {"titleHeight", 36},
                                            {"buttonWidth", 42},
                                            {"maximized", false}});
    context->setContextProperty("startupError", QString{});
    context->setContextProperty("initialSidePanel", "chat");
    QQmlComponent component(
        &engine, QUrl::fromLocalFile(QFINDTESTDATA("../ui/Main.qml")));
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window);
    window->resize(1280, 760);
    window->show();
    QVERIFY(QTest::qWaitForWindowExposed(window));
    const auto run = [&](const char *name, const QString &argument) {
      auto *editor = window->findChild<QQuickItem *>(name);
      QVERIFY(editor);
      editor->forceActiveFocus();
      QTRY_VERIFY(editor->hasActiveFocus());
      QSignalSpy sends(editor, SIGNAL(submitRequested()));
      editor->setProperty("text", "/exp");
      QTest::keyClick(window, Qt::Key_Tab);
      QCOMPARE(editor->property("text").toString(), "/export ");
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
    // Never replace a developer's real desktop clipboard in a native run.
    if (QGuiApplication::platformName() == "offscreen") {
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
      // Supply the result a platform picker would deliver. Calling accept()
      // instead would reread the offscreen picker's empty filename field.
      QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
      QFile saved(directory.filePath("from menu.md"));
      QVERIFY(dialog->setProperty("selectedFile",
                                  QUrl::fromLocalFile(saved.fileName())));
      QVERIFY(QMetaObject::invokeMethod(dialog, "accepted"));
      QVERIFY(saved.open(QIODevice::ReadOnly));
      QCOMPARE(QString::fromUtf8(saved.readAll()), transcript);
      QVERIFY(workspace.messages().isEmpty());
    }
    QVERIFY(workspace.prepareClose());
  }

  void composerFocusCoversTheEmptyScrollViewAndPadding() {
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
import QtQuick.Controls.Basic
Rectangle {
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
    for (const auto &point :
         {QPoint(55, 26), QPoint(215, 70), QPoint(7, 36), QPoint(125, 6)}) {
      panel->forceActiveFocus();
      QTest::mouseClick(&window, Qt::LeftButton, {}, point);
      QTRY_VERIFY(input->hasActiveFocus());
      auto *caret = input->findChild<QQuickItem *>("composerCaret");
      QVERIFY(caret);
      QTRY_VERIFY(caret->isVisible() && caret->opacity() == 1);
      QVERIFY(caret->width() >= 2);
      QTest::keyClick(&window, Qt::Key_A);
      QCOMPARE(input->property("text").toString(), "a");
      QTest::keyClick(&window, Qt::Key_Backspace);
      QCOMPARE(input->property("text").toString(), "");
    }
    QSignalSpy clicked(tool, SIGNAL(clicked()));
    QTest::mouseClick(&window, Qt::LeftButton, {}, {35, 105});
    QCOMPARE(clicked.size(), 1);
    panel->forceActiveFocus();
    QVERIFY(!input->findChild<QQuickItem *>("composerCaret")->isVisible());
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
ProjectSidebar {
    width: 232
    height: 680
    property string action: ""
    onSessionMenuRequested: (projectId, sessionId, title, busy, origin) => {
        action = projectId + "/" + sessionId + "/" + title + "/" + busy
    }
    backend: QtObject {
        property string activeId: "p"
        property string selectedObjectId: ""
        property var activeProject: ({sessionId: "second"})
        property var analysisObjectApprovals: []
        property var unavailableProjects: []
        property var projects: [{id:"p", name:"Study", directory:"/project",
            objects:[{id:"sample",name:"sample.dll",path:"/sample.dll"}],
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
    QVERIFY(find("session:second"));
    QVERIFY(find("session:second")->property("selected").toBool());
    auto *spinner = find("sessionSpinner");
    QVERIFY(spinner);
    QVERIFY(!find("session:second")->property("marked").toBool());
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
    WorkspaceSettings {
        id: sheet
        width: host.width
        height: host.height
        appWindow: host
        frame: ({buttonWidth: 42, titleHeight: 36, maximized: false})
        backend: QtObject {
            property bool sharing: false
            property bool useMemory: true
            property bool generateMemory: false
            property bool autoAddAnalysisObjects: false
            property string dataDirectory: "workspace-data"
            property string guiPath: ""
            property var modelSettings: ({model:"Test"})
            property var projects: [{id:"p",name:"Sample",directory:"/study",
                archived:[{id:"legacy",title:"Original question"}]}]
            function restoreSession(project, id) { host.action = "restore:" + project + "/" + id; return true }
        }
        onExportRequested: (projectId, sessionId) => host.action = "export:" + projectId + "/" + sessionId
        onDeleteRequested: (projectId, sessionId, title) => host.action = "confirm:" + projectId + "/" + sessionId
    }
    Component.onCompleted: sheet.open()
}
)",
                      QUrl::fromLocalFile(QFileInfo(path).absolutePath() +
                                          "/SettingsTest.qml"));
    std::unique_ptr<QObject> window(component.create());
    QVERIFY2(window, qPrintable(component.errorString()));
    auto *view = qobject_cast<QQuickWindow *>(window.get());
    QVERIFY(view);
    view->show();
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
    auto *save = find("saveWorkspaceSettings");
    QVERIFY(save);
    QTRY_VERIFY(save->width() > 0 &&
                save->mapToScene(QPointF(save->width(), 0)).x() <
                    view->width() - 10);
    click("settingsAppearance");
    QTRY_VERIFY(find("harnessLanguage"));
    click("settingsMemory");
    QTRY_VERIFY(!find("harnessLanguage"));
    find("settingsSearch")->setProperty("text", "archiv");
    QTRY_VERIFY(!find("settingsAppearance"));
    click("settingsArchive");
    QTRY_VERIFY(find("restoreConversation"));
    QVERIFY(!find("saveWorkspaceSettings"));
    click("exportConversation");
    QCOMPARE(window->property("action").toString(), "export:p/legacy");
    click("deleteConversation");
    QCOMPARE(window->property("action").toString(), "confirm:p/legacy");
    click("restoreConversation");
    QCOMPARE(window->property("action").toString(), "restore:p/legacy");
    QTest::keyClick(view, Qt::Key_Escape);
    QTRY_VERIFY(!find("settingsSearch"));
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
        "  labelFor: (v, i) => 'Evidence ' + (i + 1)\n"
        "  titleFor: v => String(v)\n"
        "  onCloseRequested: visible = false\n"
        "}",
        QUrl::fromLocalFile(QFileInfo(path).absolutePath() + "/TabsTest.qml"));
    QQuickWindow window;
    window.resize(560, 100);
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
    QQmlComponent backendComponent(&engine);
    backendComponent.setData(
        "import QtQuick\n"
        "QtObject {\n"
        "property var modelSettings: ({protocol: \"responses\", url: "
        "\"https://example.invalid/v1\",\n"
        "model: \"sample\", contextTokens: 128000, outputTokens: 8192, "
        "followModelContext: true})\n"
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
        "signal modelContextResolved(int id, int tokens, string error)\n"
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
                                       Q_ARG(QString, QString{}));
    };
    QVERIFY(QMetaObject::invokeMethod(page.get(), "open"));
    QTRY_VERIFY(backend->property("ticket").toInt() > 0);
    const int first = backend->property("ticket").toInt();
    QVERIFY(!page->property("contextReady").toBool());
    QVERIFY(deliver(first, 1048576));
    QCOMPARE(value("values().contextTokens").toInt(), 1048576);
    QCOMPARE(value("values().outputTokens").toInt(), 8192);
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
    clickFetch();
    QTRY_VERIFY(backend->property("listTicket").toInt() > 0);
    value("backend.modelListResolved(backend.listTicket, "
          "[{id:'sample'}, {id:'family/second', contextTokens:200000}], '')");
    auto *filter = page->findChild<QQuickItem *>("modelFilter");
    QVERIFY(filter);
    QTRY_VERIFY(filter->hasActiveFocus());
    QCOMPARE(value("values().model").toString(), "sample");
    QTest::keyClick(&window, Qt::Key_F);
    QTest::keyClick(&window, Qt::Key_Return);
    QTRY_COMPARE(value("values().model").toString(), "family/second");
    QCOMPARE(value("values().contextTokens").toInt(), 200000);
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
    clickFetch();
    QVERIFY(backend->property("listTicket").toInt() > 0);
    QVERIFY(QMetaObject::invokeMethod(page.get(), "close"));
    QTRY_COMPARE(backend->property("listTicket").toInt(), 0);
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
    colors->setProperty("currentIndex", 3);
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
    QCOMPARE(HarnessAppearance::systemLanguage({"zh-Hant-HK"}), "zh-TW");
    QCOMPARE(HarnessAppearance::systemLanguage({"zh-Hans-SG"}), "zh-CN");
    QCOMPARE(HarnessAppearance::systemLanguage({"nl-NL", "de-AT"}), "de");
    QCOMPARE(HarnessAppearance::systemLanguage({"nl-NL"}), "en");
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
    QCOMPARE(appearance.language(), HarnessAppearance::systemLanguage(
                                        QLocale::system().uiLanguages()));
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

QTEST_MAIN(HarnessAppearanceTests)
#include "HarnessAppearanceTests.moc"
