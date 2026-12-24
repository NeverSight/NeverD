//===- ConversationHistoryTests.cpp - Window-local conversation visits ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include <QQmlComponent>
#include <QQmlEngine>
#include <QUrl>
#include <QtTest>
#include <memory>

class ConversationHistoryTests : public QObject {
  Q_OBJECT
private slots:
  void tracksVisitsWithoutReplayingRequests() {
    const auto path = QFINDTESTDATA("../ui/Main.qml");
    QVERIFY(!path.isEmpty());
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(R"qml(
import QtQml
import "ConversationHistory.js" as History
QtObject {
    property string failure: check()
    function check() {
        const projects = [{id:"one", sessions:[{id:""}, {id:"b"}]},
                          {id:"two", sessions:[{id:"c"}, {id:"d"}]}]
        let history = History.empty()
        if (History.neighbor(history, -1, projects) !== -1) return "empty"
        history = History.visit(history, "one", "", -1)
        history = History.visit(history, "one", "b", -1)
        history = History.visit(history, "two", "c", -1)
        if (History.neighbor(history, -1, projects) !== 1) return "back"
        history = History.visit(history, "one", "b", 1)
        const repeated = History.visit(history, "one", "b", -1)
        if (History.neighbor(repeated, 1, projects) !== 2) return "forward"
        // A failed selection does not produce a visit.
        if (repeated.cursor !== 1 || repeated.entries.length !== 3) return "duplicate"
        history = History.visit(repeated, "two", "d", -1)
        if (history.entries.length !== 3 || History.neighbor(history, 1, projects) !== -1)
            return "branch"
        const remaining = [{id:"one", sessions:[{id:""}]},
                           {id:"two", sessions:[{id:"d"}]}]
        if (History.neighbor(history, -1, remaining) !== 0) return "removed session"
        history = History.visit(history, "one", "", 0)
        if (History.neighbor(history, 1, remaining) !== 2) return "forward across removed"
        for (let i = 0; i < 150; ++i)
            history = History.visit(history, "one", String(i), -1)
        if (history.entries.length !== 100 || history.cursor !== 99 ||
                history.entries[0].sessionId !== "50") return "limit"
        return ""
    }
}
)qml", QUrl::fromLocalFile(path));
    std::unique_ptr<QObject> object(component.create());
    QVERIFY2(object, qPrintable(component.errorString()));
    QCOMPARE(object->property("failure").toString(), QString());
  }
};

QTEST_GUILESS_MAIN(ConversationHistoryTests)
#include "ConversationHistoryTests.moc"
