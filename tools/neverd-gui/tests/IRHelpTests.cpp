//===- IRHelpTests.cpp - The IR reference in the workbench ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// How an IR-reference reply becomes the document a reader sees and the text
/// they copy, how a line of a LowIR or MedIR window names its operation, and
/// a round trip of every interface language through the real worker and the
/// reference embedded in its engine, into the view and the browsing window.
/// The main window's wiring is tested whole: from the Help menu, the line of a
/// LowIR or MedIR window and the instruction inspector to the explanation.
//===----------------------------------------------------------------------===//

#include "CodeView.h"
#include "DisassemblyView.h"
#include "Docking.h"
#include "IRHelpText.h"
#include "IRHelpView.h"
#include "IRReferenceDialog.h"
#include "Language.h"
#include "ListingView.h"
#include "MainWindow.h"
#include "QueryService.h"
#include "Session.h"
#include "mcp/GuiSessionBroker.h"
#include "mcp/McpConnectionManager.h"

#include <QApplication>
#include <QClipboard>
#include <QDataStream>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextDocument>
#include <QTimer>
#include <QTreeWidget>

using namespace neverd::gui;

namespace {

QJsonObject labels() {
  QJsonObject result;
  for (const auto *id : {"summary", "operation", "inputs", "output", "notes",
                         "examples", "before", "after", "see_also", "group",
                         "levels", "instance", "sizes", "fallback", "topics"})
    result.insert(id, QStringLiteral("L-") + id);
  return result;
}

QJsonArray
state(std::initializer_list<std::pair<const char *, const char *>> pairs) {
  QJsonArray result;
  for (const auto &[name, value] : pairs)
    result.append(QJsonArray{name, value});
  return result;
}

QJsonObject input(const char *name, const char *text, bool variadic = false) {
  QJsonObject result{{"name", name}, {"text", text}};
  if (variadic)
    result.insert("variadic", true);
  return result;
}

QJsonObject wrap(const QJsonObject &entry, const QString &kind,
                 const QString &language = QStringLiteral("en")) {
  return {{"schema_version", 1}, {"language", language}, {"requested", "x"},
          {"labels", labels()},  {"found", true},        {"kind", kind},
          {"entry", entry}};
}

QJsonObject addReply(const QString &language = QStringLiteral("en")) {
  const QJsonObject entry{
      {"opcode", "INT_ADD"},
      {"group", "arith"},
      {"group_name", "Integer arithmetic"},
      {"levels", QJsonArray{"low", "med"}},
      {"summary", "Adds <b>two</b> values & wraps."},
      {"operation", "{out} = {a} + {b}"},
      {"inputs", QJsonArray{input("a", "The first operand."),
                            input("b", "The second operand.")}},
      {"output", QJsonObject{{"text", "The sum."}}},
      {"notes", QJsonArray{"A detail"}},
      {"examples", QJsonArray{QJsonObject{
                       {"op", "INT_ADD eax:4 = ecx:4 edx:4"},
                       {"before", state({{"ecx", "0x1"}, {"edx", "0x2"}})},
                       {"after", state({{"eax", "0x3"}})},
                       {"note", "Result: eax = 3."}}}},
      {"see", QJsonArray{"INT_SUB", "lowir"}},
      {"fallback", false}};
  return wrap(entry, QStringLiteral("operation"), language);
}

QJsonObject storeReply() {
  const QJsonObject entry{{"opcode", "STORE"},
                          {"group", "memory"},
                          {"group_name", "Memory"},
                          {"levels", QJsonArray{"low", "med"}},
                          {"summary", "Writes memory."},
                          {"operation", "mem[{addr}] = {value}"},
                          {"inputs", QJsonArray{input("addr", "The address."),
                                                input("value", "The value.")}},
                          {"fallback", false}};
  return wrap(entry, QStringLiteral("operation"));
}

QJsonObject phiReply() {
  const QJsonObject entry{
      {"opcode", "PHI"},
      {"group", "special"},
      {"group_name", "Special"},
      {"levels", QJsonArray{"med"}},
      {"summary", "Joins values."},
      {"operation", "{out} = phi({value})"},
      {"inputs", QJsonArray{input("value", "One per edge.", true)}},
      {"output", QJsonObject{{"text", "The new version."}}},
      {"fallback", false}};
  return wrap(entry, QStringLiteral("operation"));
}

QJsonObject topicReply(const QString &language = QStringLiteral("en")) {
  const QJsonObject entry{
      {"topic", "lowir"},
      {"title", "LowIR: the low-level IR"},
      {"paragraphs", QJsonArray{"First paragraph.", "Second <paragraph>."}},
      {"items", QJsonArray{QJsonObject{{"term", "eax:4"},
                                       {"text", "A name and its size."}}}},
      {"see", QJsonArray{"medir"}},
      {"fallback", false}};
  return wrap(entry, QStringLiteral("topic"), language);
}

IRHelpRow row(const QString &output, const QStringList &inputs,
              const QList<int> &sizes = {}) {
  return {output, inputs, sizes};
}

/// The reply of the worker's `ir_help` for \p name and \p language.
QJsonObject ask(QueryService &queries, QObject *owner, const QString &name,
                const QString &language) {
  QJsonObject payload;
  bool done = false;
  QJsonObject question{{"language", language}};
  if (!name.isEmpty())
    question.insert("name", name);
  queries.subscribe(
      {"ir_help", question}, owner, [&](const QJsonObject &response) {
        if (response.value("status").toString() == QLatin1String("ok"))
          payload = response.value("payload").toObject();
        done = true;
      });
  if (!QTest::qWaitFor([&] { return done; }, 15000))
    QTest::qFail("ir_help was not answered", __FILE__, __LINE__);
  return payload;
}

/// An x86-64 ELF with one declared function, `mov eax, 0x2a; add eax, 7;
/// mov eax, 3; ret`, so that opening it runs no discovery. Empty on failure.
QString functionFixture(const QTemporaryDir &directory) {
  const QByteArray code = QByteArray::fromHex("b82a00000083c007b803000000c3");
  QByteArray bytes;
  QDataStream out(&bytes, QIODevice::WriteOnly);
  out.setByteOrder(QDataStream::LittleEndian);
  const QByteArray ident =
      QByteArray::fromHex("7f454c46020101000000000000000000");
  out.writeRawData(ident.constData(), ident.size());
  out << quint16(2) << quint16(62) << quint32(1) << quint64(0x400078)
      << quint64(64) << quint64(0) << quint32(0) << quint16(64) << quint16(56)
      << quint16(1) << quint16(64) << quint16(0) << quint16(0);
  out << quint32(1) << quint32(5) << quint64(0) << quint64(0x400000)
      << quint64(0x400000) << quint64(120 + code.size())
      << quint64(120 + code.size()) << quint64(4096);
  bytes += code;
  const QString path = directory.filePath(QStringLiteral("ir-reference.elf"));
  {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
      return {};
  }
  if (!QDir().mkpath(path + QStringLiteral(".neverd")))
    return {};
  QFile functions(path + QStringLiteral(".neverd/functions.json"));
  const QByteArray state = R"json([{"addr":"0x400078","state":"created"}])json";
  return functions.open(QIODevice::WriteOnly) &&
                 functions.write(state) == state.size()
             ? path
             : QString();
}

/// The window of \p representation that \p action opens, once it shows text
/// with \p word in it; null when none does.
CodeView *openIRWindow(MainWindow &window, ActionId action,
                       const QString &representation, const QString &word) {
  window.actions().action(action)->trigger();
  CodeView *view = nullptr;
  const bool shown = QTest::qWaitFor(
      [&] {
        for (auto *candidate : window.findChildren<CodeView *>())
          if (candidate->representation() == representation)
            view = candidate;
        return view && !view->text()->loading() &&
               view->text()->allText().contains(word);
      },
      30000);
  return shown ? view : nullptr;
}

/// Puts the cursor of \p code on its first line with \p word in it, and gives
/// that line; empty when there is none.
QString moveToLine(CodeText *code, const QString &word) {
  const auto lines = code->allText().split(QLatin1Char('\n'));
  for (int row = 0; row < lines.size(); ++row)
    if (lines[row].contains(word)) {
      code->setCursorLine(row);
      return lines[row];
    }
  return {};
}

/// Gives \p code the keyboard focus of \p window, as a click on it would, once
/// the window is the active one again: a dialog that closed has not handed the
/// activation back on the offscreen platform.
bool focusCode(QWidget &window, CodeText *code) {
  window.activateWindow();
  if (!QTest::qWaitForWindowActive(&window))
    return false;
  code->setFocus();
  return QTest::qWaitFor([&] { return code->hasFocus(); }, 5000);
}

/// The IR reference window that is showing, if any.
IRReferenceDialog *shownReference() {
  for (auto *widget : QApplication::topLevelWidgets())
    if (auto *dialog = qobject_cast<IRReferenceDialog *>(widget);
        dialog && dialog->isVisible())
      return dialog;
  return nullptr;
}

} // namespace

class IRHelpTests : public QObject {
  Q_OBJECT
private slots:
  void initTestCase() {
    QVERIFY(settingsDirectory_.isValid());
    // These tests never touch the real application's preferences.
    QCoreApplication::setOrganizationName(QStringLiteral("NeverDTests"));
    QCoreApplication::setApplicationName(QStringLiteral("IRHelpTests"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       settingsDirectory_.path());
    QSettings().remove(QStringLiteral("ui/language"));
    configureDocking();
  }

  void presentsEveryPartOfAnOperation() {
    const auto document = presentIRHelp(addReply());
    QVERIFY(document.found);
    QVERIFY(!document.topic);
    QCOMPARE(document.name, "INT_ADD");
    QCOMPARE(document.title, "INT_ADD");
    QVERIFY(!document.rightToLeft);
    for (const auto *part : {"Integer arithmetic",
                             "L-levels",
                             "LowIR, MedIR",
                             "L-summary",
                             "L-operation",
                             "out = a + b",
                             "L-inputs",
                             "The first operand.",
                             "The second operand.",
                             "L-output",
                             "The sum.",
                             "L-examples",
                             "INT_ADD eax:4 = ecx:4 edx:4",
                             "ecx=0x1, edx=0x2",
                             "eax=0x3",
                             "Result: eax = 3.",
                             "L-before",
                             "L-after",
                             "L-notes",
                             "A detail",
                             "L-see_also"}) {
      QVERIFY2(document.html.contains(part), part);
      QVERIFY2(document.plain.contains(part), part);
    }
    // The entries it refers to are links in the document and names in the text.
    QVERIFY(document.plain.contains("INT_SUB, lowir"));
    QCOMPARE(document.links, QStringList({"INT_SUB", "lowir"}));
    // The braces of the formula's placeholders are for the data, not the eye.
    QVERIFY(!document.html.contains("{out}"));
    QVERIFY(!document.plain.contains("{a}"));
    // Without a row there is nothing to instantiate.
    QVERIFY(!document.html.contains("L-instance"));
    QVERIFY(!document.html.contains("L-fallback"));
    // Code is laid out left to right and as it was written.
    QVERIFY(document.html.contains("<pre dir=\"ltr\">out = a + b</pre>"));
    QVERIFY(document.plain.contains("  out = a + b"));
    QVERIFY(document.html.contains("<h2 dir=\"ltr\">INT_ADD"));
  }

  void namesTheLevelsInTheirOwnWords() {
    // `low` and `med` are NeverD's names for its levels: no language says them.
    QVERIFY(presentIRHelp(addReply("ja")).plain.contains("LowIR, MedIR"));
    const auto phi = presentIRHelp(phiReply());
    QVERIFY(phi.plain.contains("L-levels: MedIR"));
    QVERIFY(!phi.plain.contains("LowIR"));
  }

  void writesTextTheEngineSendsAsText() {
    const auto document = presentIRHelp(addReply());
    // The summary holds markup characters: they are shown, never interpreted.
    QVERIFY(document.html.contains(
        "Adds &lt;b&gt;two&lt;/b&gt; values &amp; wraps."));
    QVERIFY(!document.html.contains("<b>two</b>"));
    QVERIFY(document.plain.contains("Adds <b>two</b> values & wraps."));
  }

  void linksTheEntriesItNames() {
    const auto document = presentIRHelp(addReply());
    QVERIFY(document.html.contains("<a href=\"ir:INT_SUB\">INT_SUB</a>"));
    QVERIFY(document.html.contains("<a href=\"ir:lowir\">lowir</a>"));
  }

  void writesTheFormulaForTheRowAskedAbout() {
    const auto document =
        presentIRHelp(addReply(), row("eax", {"ecx", "edx"}, {4, 4, 4}));
    QVERIFY(document.html.contains("L-instance"));
    QVERIFY(document.plain.contains("L-instance"));
    QVERIFY(document.html.contains("<pre dir=\"ltr\">eax = ecx + edx</pre>"));
    QVERIFY(document.plain.contains("  eax = ecx + edx"));
    // The sizes the row gives, set against the names the formula uses.
    QVERIFY(document.plain.contains("L-sizes: out=4, a=4, b=4"));
    // The general formula stays, and comes first.
    QVERIFY(document.plain.indexOf("out = a + b") <
            document.plain.indexOf("eax = ecx + edx"));
  }

  void leavesTheSizesOutWhenTheSourceDoesNotGiveThem() {
    for (const auto &sizes :
         {QList<int>{}, QList<int>{4, 4}, QList<int>{4, 4, 0}}) {
      const auto document =
          presentIRHelp(addReply(), row("v3", {"v1", "v2"}, sizes));
      QVERIFY(document.plain.contains("v3 = v1 + v2"));
      QVERIFY(!document.plain.contains("L-sizes"));
    }
  }

  void anOperationWithNoOutputHasNoOutputSize() {
    // The size of what is not written is 0, and must not hide the others.
    const auto document =
        presentIRHelp(storeReply(), row({}, {"rbx", "cl"}, {0, 8, 1}));
    QVERIFY(document.plain.contains("mem[rbx] = cl"));
    QVERIFY(document.plain.contains("L-sizes: addr=8, value=1"));
    QVERIFY(!document.plain.contains("out="));
  }

  void doesNotWriteARowThatDoesNotFitTheEntry() {
    // Too few operands, too many, and an output the operation has none of.
    for (const auto &bad :
         {row("eax", {"ecx"}), row("eax", {"ecx", "edx", "esi"}),
          row({}, {"ecx", "edx"})}) {
      const auto document = presentIRHelp(addReply(), bad);
      QVERIFY(document.found);
      QVERIFY(!document.plain.contains("L-instance"));
    }
    // A row that writes what the operation does not write is not forced in.
    const auto store =
        presentIRHelp(storeReply(), row("eax", {"rbx", "cl"}, {4, 8, 1}));
    QVERIFY(store.plain.contains("mem[rbx] = cl"));
  }

  void aVariableListOfInputsTakesEveryOperandLeft() {
    const auto document =
        presentIRHelp(phiReply(), row("x_2", {"b1:x_0", "b2:x_1", "b3:x_1"}));
    QVERIFY(document.plain.contains("  x_2 = phi(b1:x_0, b2:x_1, b3:x_1)"));
    QVERIFY(!document.plain.contains("L-sizes"));
    // Its input is shown as a list.
    QVERIFY(document.plain.contains("value… — One per edge."));
    // With sizes, the operands of the list are shown together.
    const auto sized =
        presentIRHelp(phiReply(), row("x_2", {"b1:x_0", "b2:x_1"}, {4, 4, 4}));
    QVERIFY(sized.plain.contains("L-sizes: out=4, value=4/4"));
    // An operation with a variable list takes none as well.
    QVERIFY(presentIRHelp(phiReply(), row("x_2", {}))
                .plain.contains("x_2 = phi()"));
  }

  void writesATopicAsProse() {
    const auto document = presentIRHelp(topicReply());
    QVERIFY(document.found);
    QVERIFY(document.topic);
    QCOMPARE(document.name, "lowir");
    QCOMPARE(document.title, "LowIR: the low-level IR");
    for (const auto *part : {"LowIR: the low-level IR", "First paragraph.",
                             "Second &lt;paragraph&gt;.", "eax:4",
                             "A name and its size.", "L-see_also"})
      QVERIFY2(document.html.contains(part), part);
    QVERIFY(document.plain.contains("Second <paragraph>."));
    QVERIFY(document.plain.contains("eax:4 — A name and its size."));
    QVERIFY(document.html.contains("<a href=\"ir:medir\">medir</a>"));
    QCOMPARE(document.links, QStringList({"medir"}));
    // A topic is titled in the reader's language, which a title may be read in
    // right to left; its terms are code.
    QVERIFY(document.html.contains("<h2 dir=\"ltr\">LowIR"));
  }

  void saysWhenTheTextIsInEnglishInsteadOfTheReadersLanguage() {
    auto answer = addReply();
    auto entry = answer.value("entry").toObject();
    entry.insert("fallback", true);
    answer.insert("entry", entry);
    const auto document = presentIRHelp(answer);
    QVERIFY(document.html.contains("L-fallback"));
    QVERIFY(document.plain.contains("L-fallback"));
  }

  void readsRightToLeftLanguagesRightToLeftButKeepsCodeLeftToRight() {
    const auto arabic =
        presentIRHelp(addReply("ar"), row("eax", {"ecx", "edx"}));
    QVERIFY(arabic.rightToLeft);
    QVERIFY(arabic.html.contains("<p dir=\"rtl\">"));
    QVERIFY(arabic.html.contains("<h3 dir=\"rtl\">"));
    QVERIFY(arabic.html.contains("<pre dir=\"ltr\">"));
    QVERIFY(arabic.html.contains("<h2 dir=\"ltr\">INT_ADD"));
    QVERIFY(arabic.html.contains("<pre dir=\"ltr\" class=\"asm\">INT_ADD "));
    QVERIFY(arabic.html.contains("<td dir=\"ltr\"><code>a</code></td>"));
    QVERIFY(presentIRHelp(topicReply("ar")).html.contains("<h2 dir=\"rtl\">"));
    for (const auto *language :
         {"en", "zh-CN", "zh-TW", "ja", "ko", "fr", "de", "es", "it", "ru"}) {
      const auto document = presentIRHelp(addReply(language));
      QVERIFY2(!document.rightToLeft, language);
      QVERIFY2(!document.html.contains("dir=\"rtl\""), language);
    }
  }

  void explainsAMissingEntryWithTheEnginesMessage() {
    const QJsonObject answer{{"schema_version", 1},
                             {"found", false},
                             {"reason", "no_entry"},
                             {"message", "No entry for 'FROB'."}};
    const auto document = presentIRHelp(answer);
    QVERIFY(!document.found);
    QCOMPARE(document.message, "No entry for 'FROB'.");
    QVERIFY(document.html.isEmpty());
    QVERIFY(document.plain.isEmpty());
    // An entry that is claimed but empty is no entry either.
    QVERIFY(!presentIRHelp({{"found", true}}).found);
  }

  void readsTheLinesOfAMedIRWindow() {
    // "OPCODE[ output =][ input...][ ; note]".
    auto line = parseIRLine("med", "  INT_ADD eax_1 = ecx_0 0x7:4");
    QVERIFY(line && line->row);
    QCOMPARE(line->opcode, "INT_ADD");
    QCOMPARE(line->row->output, "eax_1");
    QCOMPARE(line->row->inputs, QStringList({"ecx_0", "0x7:4"}));
    QVERIFY(line->row->sizes.isEmpty());

    line = parseIRLine("med", "  COPY t_3 = t_2 ; the move");
    QVERIFY(line && line->row);
    QCOMPARE(line->row->output, "t_3");
    QCOMPARE(line->row->inputs, QStringList({"t_2"}));

    // No output: the first word after the opcode is an input.
    line = parseIRLine("med", "  STORE rbx_0 cl_1");
    QVERIFY(line && line->row);
    QVERIFY(line->row->output.isEmpty());
    QCOMPARE(line->row->inputs, QStringList({"rbx_0", "cl_1"}));
    line = parseIRLine("med", "  RETURN");
    QVERIFY(line && line->row);
    QVERIFY(line->row->inputs.isEmpty());

    // A phi lists the value from each predecessor.
    line = parseIRLine("med", "  PHI x_2 = [b1:x_0, b2:x_1]");
    QVERIFY(line && line->row);
    QCOMPARE(line->opcode, "PHI");
    QCOMPARE(line->row->output, "x_2");
    QCOMPARE(line->row->inputs, QStringList({"b1:x_0", "b2:x_1"}));
    // What does not read as a phi names the operation alone.
    line = parseIRLine("med", "  PHI");
    QVERIFY(line && !line->row);
  }

  void readsTheLinesOfALowIRWindow() {
    // The window spells operands as numbers: only the operation is read.
    const auto line =
        parseIRLine("low", "  INT_ADD -> (reg:0:4) (reg:8:4) (const:7:4)");
    QVERIFY(line);
    QCOMPARE(line->opcode, "INT_ADD");
    QVERIFY(!line->row);
    // A row with no output has no arrow.
    const auto store = parseIRLine("low", "  STORE (reg:3:8) (reg:1:1)");
    QVERIFY(store);
    QCOMPARE(store->opcode, "STORE");
  }

  void aLineThatHoldsNoOperationIsNone() {
    for (const auto *representation : {"low", "med"})
      for (const auto *text : {"", "   ", "; function main at 0x1000",
                               ";; header", "block_1:", "  succs: [2, 3]",
                               "  preds: [0]", "// comment", "0x1000:"}) {
        QVERIFY2(!parseIRLine(representation, QString::fromUtf8(text)), text);
      }
  }

  void aWindowWithNoOperationOnTheLineOpensItsTopic() {
    QCOMPARE(irTopicOf("low"), "lowir");
    QCOMPARE(irTopicOf("med"), "medir");
    for (const auto *other : {"high", "llvm", "source", "", "x"})
      QVERIFY2(irTopicOf(other).isEmpty(), other);
  }

  void answersEveryInterfaceLanguageThroughTheRealWorker() {
#ifdef TEST_REAL_WORKER
    Session session(QString::fromLocal8Bit(TEST_REAL_WORKER));
    QTRY_VERIFY_WITH_TIMEOUT(session.connected(), 15000);
    QVERIFY(session.reportsIRHelp());
    QVERIFY(!session.loaded());

    struct Question {
      const char *name, *kind;
      bool found;
    };
    const Question questions[] = {{"INT_ADD", "operation", true},
                                  {"ATOMIC_ADD seq_cst", "operation", true},
                                  {"PHI", "operation", true},
                                  {"COND_BR", "operation", true},
                                  {"FLOAT_FMA", "operation", true},
                                  {"lowir", "topic", true},
                                  {"medir", "topic", true},
                                  {"operands", "topic", true},
                                  {"ordering", "topic", true},
                                  { "NO_SUCH_OP", "", false }};
    const char *languages[] = {"en", "zh-CN", "zh-TW", "ja", "ko", "fr",
                               "de", "es",    "it",    "ru", "ar"};
    for (const auto &question : questions) {
      QSet<QString> texts;
      for (const auto *language : languages) {
        const auto context = QStringLiteral("%1 %2").arg(
            QString::fromLatin1(question.name), QString::fromLatin1(language));
        const auto payload =
            ask(session.queries(), this, question.name, language);
        QCOMPARE(payload.value("schema_version").toInt(), 1);
        const auto document = presentIRHelp(payload);
        QCOMPARE(document.found, question.found);
        if (!question.found) {
          QCOMPARE(payload.value("reason").toString(),
                   QStringLiteral("no_entry"));
          QVERIFY2(document.message.contains("NO_SUCH_OP"),
                   qPrintable(context));
          continue;
        }
        QCOMPARE(payload.value("kind").toString(),
                 QString::fromLatin1(question.kind));
        QCOMPARE(payload.value("language").toString(),
                 QString::fromLatin1(language));
        QVERIFY2(!document.html.isEmpty() && !document.plain.isEmpty(),
                 qPrintable(context));
        QCOMPARE(document.rightToLeft, QLatin1String(language) == "ar");
        const auto entry = payload.value("entry").toObject();
        QVERIFY2(!entry.value("fallback").toBool(), qPrintable(context));
        texts.insert(
            document.topic
                ? entry.value("paragraphs").toArray().first().toString()
                : entry.value("summary").toString());
      }
      if (question.found)
        // Eleven languages, eleven different texts.
        QCOMPARE(texts.size(), qsizetype(11));
    }

    // Every operation the list names can be asked for and shown, in a
    // language that reads left to right and in one that reads right to left.
    for (const auto *language : {"en", "ar"}) {
      const auto list = ask(session.queries(), this, {}, language);
      QVERIFY(list.value("found").toBool());
      const auto entries = list.value("entries").toArray();
      QCOMPARE(list.value("count").toInt(), int(entries.size()));
      QVERIFY(entries.size() >= 70);
      for (const auto &item : entries) {
        const auto opcode = item.toObject().value("opcode").toString();
        const auto payload = ask(session.queries(), this, opcode, language);
        const auto document = presentIRHelp(payload);
        QVERIFY2(document.found, qPrintable(opcode));
        QCOMPARE(document.name, opcode);
        QVERIFY2(document.plain.contains(opcode), qPrintable(opcode));
      }
    }
#else
    QSKIP("Real worker was not enabled in this build");
#endif
  }

  void theViewExplainsTheRowItIsGivenInTheReadersLanguage() {
#ifdef TEST_REAL_WORKER
    const auto restore =
        qScopeGuard([] { applyLanguage(QStringLiteral("en")); });
    applyLanguage(QStringLiteral("en"));
    Session session(QString::fromLocal8Bit(TEST_REAL_WORKER));
    IRHelpView view(session);
    view.show();
    // Before the worker is there, the view says what to do, and does not fail.
    QVERIFY(!view.shown().found);
    QVERIFY(!view.toPlainText().isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(session.connected(), 15000);

    int changes = 0;
    connect(&view, &IRHelpView::documentChanged, &view, [&] { ++changes; });
    view.showEntry("INT_ADD", row("eax", {"ecx", "edx"}, {4, 4, 4}));
    QTRY_VERIFY_WITH_TIMEOUT(view.shown().found, 15000);
    QCOMPARE(view.shown().name, "INT_ADD");
    QVERIFY(view.toPlainText().contains("Adds the two inputs."));
    QVERIFY(view.toPlainText().contains("eax = ecx + edx"));
    QVERIFY(view.toPlainText().contains("INT_ADD eax:4 = ecx:4 edx:4"));
    QVERIFY(changes > 0);

    // The same row again changes nothing.
    changes = 0;
    view.showEntry("INT_ADD", row("eax", {"ecx", "edx"}, {4, 4, 4}));
    QCOMPARE(changes, 0);

    // The language of the interface is the language of the explanation, and
    // the code in it stays as it is.
    applyLanguage(QStringLiteral("zh-CN"));
    QTRY_VERIFY_WITH_TIMEOUT(view.toPlainText().contains("把两个输入相加"),
                             15000);
    QVERIFY(view.toPlainText().contains("eax = ecx + edx"));
    QVERIFY(!view.toPlainText().contains("Adds the two inputs."));
    applyLanguage(QStringLiteral("ar"));
    QTRY_VERIFY_WITH_TIMEOUT(view.shown().rightToLeft, 15000);
    QVERIFY(view.toPlainText().contains("eax = ecx + edx"));
    applyLanguage(QStringLiteral("en"));
    QTRY_VERIFY_WITH_TIMEOUT(
        view.toPlainText().contains("Adds the two inputs."), 15000);

    // A name the reference lacks says so in the language, and shows no entry.
    view.showEntry("NO_SUCH_OP");
    QTRY_VERIFY_WITH_TIMEOUT(view.toPlainText().contains("NO_SUCH_OP"), 15000);
    QVERIFY(!view.shown().found);

    // A link to another entry is reported, not followed by the view itself.
    QString linked;
    connect(&view, &IRHelpView::entryActivated, &view,
            [&](const QString &name) { linked = name; });
    view.showEntry("INT_ADD");
    QTRY_VERIFY_WITH_TIMEOUT(view.shown().found, 15000);
    emit view.anchorClicked(QUrl(QStringLiteral("ir:INT_SUB")));
    QCOMPARE(linked, "INT_SUB");
    // Only the links of the reference are followed.
    linked.clear();
    emit view.anchorClicked(QUrl(QStringLiteral("https://example.com/")));
    QVERIFY(linked.isEmpty());
#else
    QSKIP("Real worker was not enabled in this build");
#endif
  }

  void explanationLeavesRoomAtTheReadingEdge() {
    QTextDocument document;
    IRHelpView::styleDocument(document);
    QVERIFY(document.documentMargin() >= 8);
  }

  void theWindowBrowsesTheReference() {
#ifdef TEST_REAL_WORKER
    const auto restore =
        qScopeGuard([] { applyLanguage(QStringLiteral("en")); });
    applyLanguage(QStringLiteral("en"));
    Session session(QString::fromLocal8Bit(TEST_REAL_WORKER));
    IRReferenceDialog dialog(session, nullptr, QStringLiteral("COND_BR"));
    dialog.show();
    auto *list = dialog.findChild<QTreeWidget *>("irReferenceList");
    auto *filter = dialog.findChild<QLineEdit *>("irReferenceFilter");
    auto *copy = dialog.findChild<QPushButton *>("copyIRReference");
    auto *help = dialog.findChild<IRHelpView *>();
    QVERIFY(list && filter && copy && help);
    QVERIFY(copy->isFlat() && !copy->icon().isNull());
    QVERIFY(filter->isClearButtonEnabled());
    QCOMPARE(dialog.windowTitle(), QStringLiteral("IR reference"));
    QVERIFY(!copy->isEnabled());

    // The operations are listed by category, then the topics; the one asked
    // for is selected and explained.
    const auto operations = [&] {
      return list->findItems("COND_BR", Qt::MatchExactly | Qt::MatchRecursive,
                             0);
    };
    QTRY_VERIFY_WITH_TIMEOUT(!operations().isEmpty(), 15000);
    QTRY_VERIFY_WITH_TIMEOUT(list->currentItem() &&
                                 list->currentItem()->text(0) == "COND_BR",
                             15000);
    QTRY_VERIFY_WITH_TIMEOUT(help->shown().found, 15000);
    QCOMPARE(help->shown().name, "COND_BR");
    QVERIFY(copy->isEnabled());
    QVERIFY(list->topLevelItemCount() >= 10);
    QVERIFY(list->findItems("INT_ADD", Qt::MatchExactly | Qt::MatchRecursive)
                .size() == 1);

    // A narrower reference should not lose the entry being read, nor
    // jump back to it if the reader scrolled to a different category.
    list->scrollToItem(list->currentItem(),
                       QAbstractItemView::PositionAtBottom);
    const auto selected = [&] {
      const auto rect = list->visualItemRect(list->currentItem());
      return !rect.isEmpty() && rect.top() >= 0 &&
             rect.bottom() < list->viewport()->height();
    };
    QTRY_VERIFY(selected());
    dialog.resize(640, 420);
    QTRY_VERIFY(selected());
    list->scrollToTop();
    QVERIFY(!selected());
    dialog.resize(615, 390);
    QCoreApplication::processEvents();
    QCOMPARE(list->verticalScrollBar()->value(), 0);
    QVERIFY(!selected());

    // Copy puts the explanation on the clipboard, as text.
    QApplication::clipboard()->clear();
    QTest::mouseClick(copy, Qt::LeftButton);
    QCOMPARE(QApplication::clipboard()->text(), help->shown().plain);
    QVERIFY(QApplication::clipboard()->text().contains("COND_BR"));

    // Choosing another entry explains it.
    auto *add =
        list->findItems("INT_ADD", Qt::MatchExactly | Qt::MatchRecursive)
            .value(0);
    QVERIFY(add);
    list->setCurrentItem(add);
    QTRY_COMPARE_WITH_TIMEOUT(help->shown().name, QStringLiteral("INT_ADD"),
                              15000);

    // The filter reads the name, the category and the summary.
    filter->setText("popul");
    QTRY_VERIFY_WITH_TIMEOUT(add->isHidden(), 5000);
    const auto popcount =
        list->findItems("POPCOUNT", Qt::MatchExactly | Qt::MatchRecursive)
            .value(0);
    QVERIFY(popcount && !popcount->isHidden());
    filter->setText("no operation says this");
    QVERIFY(popcount->isHidden());
    filter->clear();
    QVERIFY(!add->isHidden() && !popcount->isHidden());

    // A link to what the filter hides shows it.
    filter->setText("popul");
    dialog.showEntry("INT_ADD");
    QTRY_COMPARE_WITH_TIMEOUT(help->shown().name, QStringLiteral("INT_ADD"),
                              15000);
    QVERIFY(filter->text().isEmpty());
    QVERIFY(list->currentItem() == add);

    // The topics are in the list, under their own heading and by title.
    const auto topic =
        list->findItems(QStringLiteral("LowIR: the low-level IR"),
                        Qt::MatchExactly | Qt::MatchRecursive)
            .value(0);
    QVERIFY(topic);
    list->setCurrentItem(topic);
    QTRY_COMPARE_WITH_TIMEOUT(help->shown().name, QStringLiteral("lowir"),
                              15000);
    QVERIFY(help->shown().topic);

    // The list is written in the language of the interface, too.
    applyLanguage(QStringLiteral("zh-CN"));
    QTRY_VERIFY_WITH_TIMEOUT(
        !list->findItems(QStringLiteral("整数算术"), Qt::MatchExactly)
             .isEmpty(),
        15000);
    QCOMPARE(dialog.windowTitle(), QStringLiteral("IR 参考"));
    applyLanguage(QStringLiteral("en"));
    QTRY_VERIFY_WITH_TIMEOUT(
        !list->findItems(QStringLiteral("Integer arithmetic"), Qt::MatchExactly)
             .isEmpty(),
        15000);
#else
    QSKIP("Real worker was not enabled in this build");
#endif
  }

  void theWorkbenchExplainsTheOperationOnTheLine() {
#ifdef TEST_REAL_WORKER
    const auto restore =
        qScopeGuard([] { applyLanguage(QStringLiteral("en")); });
    applyLanguage(QStringLiteral("en"));
    QSettings().remove(QStringLiteral("inspector/page"));
    QTemporaryDir directory;
    const auto path = functionFixture(directory);
    QVERIFY(!path.isEmpty());
    Session session(QString::fromLocal8Bit(TEST_REAL_WORKER));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    MainWindow window(session, mcp, broker);
    window.setAsksForDebugInfo(false);
    window.setLayoutPath(directory.filePath("layout.json"));
    window.initializeLayout();
    window.show();
    auto *explain = window.actions().action(ActionId::ViewExplainOperation);
    auto *reference = window.actions().action(ActionId::HelpIRReference);
    QVERIFY(explain && reference);
    // The reference can be read from anywhere; explaining an operation needs
    // a window that has operations on its lines.
    QVERIFY(reference->isEnabled());
    QVERIFY(!explain->isEnabled());
    session.open(path);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 30000);
    auto *assembly = window.disassembly();
    assembly->navigate(0x400078);
    QTRY_COMPARE_WITH_TIMEOUT(assembly->currentFunction(),
                              std::optional<Address>(0x400078), 30000);

    // Where no operation is on the line, the reference opens on LowIR itself.
    assembly->focusContent();
    QTRY_VERIFY(assembly->listing()->hasFocus());
    QVERIFY(!explain->isEnabled());
    reference->trigger();
    auto *dialog = shownReference();
    QVERIFY(dialog);
    auto *help = dialog->findChild<IRHelpView *>();
    QVERIFY(help);
    QTRY_COMPARE_WITH_TIMEOUT(help->shown().name, QStringLiteral("lowir"),
                              15000);
    QVERIFY(help->shown().topic);
    dialog->close();
    QTRY_VERIFY(!shownReference());

    // A LowIR window explains the operation on the cursor's line, and offers
    // to in its menu.
    auto *low = openIRWindow(window, ActionId::ViewLowIR, QStringLiteral("low"),
                             QStringLiteral("INT_ADD"));
    QVERIFY(low);
    auto *text = low->text();
    QVERIFY(moveToLine(text, QStringLiteral("INT_ADD")).contains("INT_ADD"));
    QVERIFY(focusCode(window, text));
    QTRY_VERIFY(explain->isEnabled());
    bool inMenu = false;
    QTimer probe;
    QObject::connect(&probe, &QTimer::timeout, &probe, [&] {
      auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
      if (!menu)
        return;
      probe.stop();
      inMenu = menu->actions().contains(explain);
      menu->close();
    });
    probe.start(5);
    emit text->contextMenuRequested(
        text->viewport()->mapToGlobal(QPoint(40, 40)));
    probe.stop();
    QVERIFY(inMenu);
    QVERIFY(focusCode(window, text));
    QTRY_VERIFY(explain->isEnabled());
    explain->trigger();
    dialog = shownReference();
    QVERIFY(dialog);
    help = dialog->findChild<IRHelpView *>();
    QVERIFY(help);
    QTRY_COMPARE_WITH_TIMEOUT(help->shown().name, QStringLiteral("INT_ADD"),
                              15000);
    QVERIFY(help->shown().found && !help->shown().topic);
    auto *list = dialog->findChild<QTreeWidget *>("irReferenceList");
    QVERIFY(list);
    // The list is asked for beside the entry, and selects it when it comes.
    QTRY_VERIFY_WITH_TIMEOUT(list->currentItem(), 15000);
    QCOMPARE(list->currentItem()->text(0), QStringLiteral("INT_ADD"));
    dialog->close();
    QTRY_VERIFY(!shownReference());

    // On a line of the window that holds no operation, its notation.
    QVERIFY(!moveToLine(text, QStringLiteral("LowIR:")).isEmpty());
    QVERIFY(focusCode(window, text));
    QTRY_VERIFY(explain->isEnabled());
    explain->trigger();
    dialog = shownReference();
    QVERIFY(dialog);
    help = dialog->findChild<IRHelpView *>();
    QVERIFY(help);
    QTRY_COMPARE_WITH_TIMEOUT(help->shown().name, QStringLiteral("lowir"),
                              15000);
    QVERIFY(help->shown().topic);
    dialog->close();
    QTRY_VERIFY(!shownReference());

    // A MedIR window names the operands on the line, and has its own
    // notation for a line that holds none.
    auto *med = openIRWindow(window, ActionId::ViewMedIR, QStringLiteral("med"),
                             QStringLiteral("COPY EAX"));
    QVERIFY(med);
    text = med->text();
    QVERIFY(moveToLine(text, QStringLiteral("COPY EAX"))
                .contains(QStringLiteral("COPY EAX")));
    QVERIFY(focusCode(window, text));
    QTRY_VERIFY(explain->isEnabled());
    explain->trigger();
    dialog = shownReference();
    QVERIFY(dialog);
    help = dialog->findChild<IRHelpView *>();
    QVERIFY(help);
    QTRY_COMPARE_WITH_TIMEOUT(help->shown().name, QStringLiteral("COPY"),
                              15000);
    QVERIFY(help->shown().found && !help->shown().topic);
    QVERIFY2(help->shown().plain.contains(QStringLiteral("EAX.")),
             qPrintable(help->shown().plain));
    dialog->close();
    QTRY_VERIFY(!shownReference());
    QVERIFY(!moveToLine(text, QStringLiteral("MedIR:")).isEmpty());
    QVERIFY(focusCode(window, text));
    QTRY_VERIFY(explain->isEnabled());
    explain->trigger();
    dialog = shownReference();
    QVERIFY(dialog);
    help = dialog->findChild<IRHelpView *>();
    QVERIFY(help);
    QTRY_COMPARE_WITH_TIMEOUT(help->shown().name, QStringLiteral("medir"),
                              15000);
    QVERIFY(help->shown().topic);
    dialog->close();
    QTRY_VERIFY(!shownReference());

    // The instruction inspector explains the operation chosen in its LowIR
    // and MedIR pages, and has nothing to add on the page that explains the
    // instruction.
    assembly->navigate(0x40007d);
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    assembly->focusContent();
    QTRY_VERIFY(assembly->listing()->hasFocus());
    QTRY_VERIFY_WITH_TIMEOUT(assembly->onInstruction() &&
                                 assembly->currentAddress() == 0x40007d,
                             30000);
    auto *inspect = window.actions().action(ActionId::ViewInstructionIR);
    QTRY_VERIFY_WITH_TIMEOUT(inspect->isEnabled(), 30000);
    inspect->trigger();
    auto *inspector =
        assembly->findChild<QDialog *>("instructionInspectorDialog");
    QVERIFY(inspector && inspector->isVisible());
    auto *tabs = inspector->findChild<QTabWidget *>();
    auto *operations = inspector->findChild<QTreeWidget *>("instructionLowIR");
    auto *medOperations =
        inspector->findChild<QTreeWidget *>("instructionMedIR");
    auto *pane = inspector->findChild<IRHelpView *>("instructionIRExplanation");
    QVERIFY(tabs && operations && medOperations && pane);
    QVERIFY(!pane->isVisibleTo(inspector));
    tabs->setCurrentWidget(operations);
    const auto addition = [&] {
      return operations
          ->findItems(QStringLiteral("INT_ADD"),
                      Qt::MatchExactly | Qt::MatchRecursive, 1)
          .value(0);
    };
    QTRY_VERIFY_WITH_TIMEOUT(addition(), 30000);
    QVERIFY(pane->isVisibleTo(inspector));
    operations->setCurrentItem(addition());
    QTRY_COMPARE_WITH_TIMEOUT(pane->shown().name, QStringLiteral("INT_ADD"),
                              15000);
    QVERIFY2(pane->shown().plain.contains(QStringLiteral("0x7")),
             qPrintable(pane->shown().plain));
    tabs->setCurrentWidget(medOperations);
    QTRY_VERIFY_WITH_TIMEOUT(medOperations->currentItem(), 30000);
    QVERIFY(pane->isVisibleTo(inspector));
    const auto opcode =
        medOperations->currentItem()->text(1).section(QLatin1Char(' '), 0, 0);
    QTRY_COMPARE_WITH_TIMEOUT(pane->shown().name, opcode, 15000);
    QVERIFY(pane->shown().found);
    tabs->setCurrentIndex(0);
    QVERIFY(!pane->isVisibleTo(inspector));
    inspector->close();
#else
    QSKIP("Real worker was not enabled in this build");
#endif
  }

private:
  QTemporaryDir settingsDirectory_;
};

QTEST_MAIN(IRHelpTests)
#include "IRHelpTests.moc"
