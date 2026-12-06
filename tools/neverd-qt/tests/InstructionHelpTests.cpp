//===- InstructionHelpTests.cpp - The instruction reference in the workbench
//===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// How an instruction-reference reply becomes the document a reader sees and
/// the text they copy, and a round trip of every interface language through
/// the real worker and the reference embedded in its engine.
//===----------------------------------------------------------------------===//

#include "EngineClient.h"
#include "InstructionHelpText.h"
#include "QueryService.h"

#include <QApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QTest>

using namespace neverd::gui;

namespace {

QJsonObject labels() {
  QJsonObject result;
  for (const auto *id :
       {"summary", "operation", "forms", "flags_written", "flags_read",
        "flags_undefined", "tips", "examples", "before", "after", "notes",
        "see_also", "group", "prefix", "alias_of", "fallback"})
    result.insert(id, QStringLiteral("L-") + id);
  result.insert("alias_of", QStringLiteral("Alias of {target}"));
  return result;
}

QJsonArray
state(std::initializer_list<std::pair<const char *, const char *>> pairs) {
  QJsonArray result;
  for (const auto &[name, value] : pairs)
    result.append(QJsonArray{name, value});
  return result;
}

QJsonObject reply(const QString &language = QStringLiteral("en")) {
  QJsonObject entry{
      {"mnemonic", "add"},
      {"group", "arith"},
      {"group_name", "Integer arithmetic"},
      {"summary", "Adds <b>two</b> values & stores the sum."},
      {"operation", "dst <- dst + src"},
      {"forms", QJsonArray{"add r/m, r", "add r, r/m"}},
      {"flags", QJsonObject{{"writes", QJsonArray{"CF", "ZF"}},
                            {"reads", QJsonArray{"DF"}}}},
      {"tips", QJsonArray{"First tip", "Second tip"}},
      {"examples", QJsonArray{QJsonObject{
                       {"asm", "add rax, rbx"},
                       {"before", state({{"rax", "0x1"}, {"rbx", "0x2"}})},
                       {"after", state({{"rax", "0x3"}})},
                       {"note", "Result: rax = 3."}}}},
      {"see", QJsonArray{"adc", "sub"}},
      {"notes", QJsonArray{"A spelling note"}},
      {"fallback", false}};
  return {{"schema_version", 1},      {"architecture", "x86_64"},
          {"language", language},     {"requested", "add"},
          {"labels", labels()},       {"found", true},
          {"family", "x86"},          {"family_name", "x86 / x86-64"},
          {"prefixes", QJsonArray{}}, {"entry", entry}};
}

} // namespace

class InstructionHelpTests : public QObject {
  Q_OBJECT
private slots:
  void presentsEveryPartOfAnEntry() {
    const auto document = presentInstructionHelp(reply());
    QVERIFY(document.found);
    QCOMPARE(document.title, "add");
    QVERIFY(!document.rightToLeft);
    for (const auto *part : {"x86 / x86-64",     "L-summary",
                             "L-operation",      "L-forms",
                             "L-tips",           "L-examples",
                             "L-before",         "L-after",
                             "L-notes",          "L-see_also",
                             "L-flags_written",  "L-flags_read",
                             "L-group",          "add rax, rbx",
                             "rax=0x1, rbx=0x2", "rax=0x3",
                             "Result: rax = 3.", "First tip",
                             "A spelling note",  "adc, sub",
                             "CF, ZF",           "DF",
                             "add r/m, r"}) {
      QVERIFY2(document.html.contains(part), part);
      QVERIFY2(document.plain.contains(part), part);
    }
    QVERIFY(document.plain.contains("dst <- dst + src"));
    QVERIFY(!document.html.contains("L-fallback"));
    QVERIFY(!document.plain.contains("L-fallback"));
    // Code is laid out left to right and as it was written.
    QVERIFY(
        document.html.contains("<pre dir=\"ltr\">dst &lt;- dst + src</pre>"));
    QVERIFY(document.plain.contains("  add r/m, r\n  add r, r/m"));
  }

  void writesTextTheEngineSendsAsText() {
    const auto document = presentInstructionHelp(reply());
    // The summary holds markup characters: they are shown, never interpreted.
    QVERIFY(document.html.contains(
        "Adds &lt;b&gt;two&lt;/b&gt; values &amp; stores the sum."));
    QVERIFY(!document.html.contains("<b>two</b>"));
    QVERIFY(
        document.plain.contains("Adds <b>two</b> values & stores the sum."));
  }

  void namesAnAliasAndAPrefix() {
    auto answer = reply();
    auto entry = answer.value("entry").toObject();
    entry.insert("alias_of", "jz");
    entry.insert("mnemonic", "je");
    answer.insert("entry", entry);
    answer.insert("prefixes", QJsonArray{QJsonObject{
                                  {"mnemonic", "rep"},
                                  {"summary", "Repeats the string op."}}});
    const auto document = presentInstructionHelp(answer);
    QVERIFY(document.found);
    QVERIFY(document.html.contains("Alias of jz"));
    QVERIFY(document.html.contains("L-prefix rep: Repeats the string op."));
    QVERIFY(document.plain.contains("L-prefix rep: Repeats the string op."));
  }

  void saysWhenTheTextIsInEnglishInsteadOfTheReadersLanguage() {
    auto answer = reply();
    auto entry = answer.value("entry").toObject();
    entry.insert("fallback", true);
    answer.insert("entry", entry);
    const auto document = presentInstructionHelp(answer);
    QVERIFY(document.html.contains("L-fallback"));
    QVERIFY(document.plain.contains("L-fallback"));
  }

  void readsRightToLeftLanguagesRightToLeftButKeepsCodeLeftToRight() {
    const auto arabic = presentInstructionHelp(reply("ar"));
    QVERIFY(arabic.rightToLeft);
    QVERIFY(arabic.html.contains("<p dir=\"rtl\">"));
    QVERIFY(arabic.html.contains("<h3 dir=\"rtl\">"));
    QVERIFY(arabic.html.contains("<pre dir=\"ltr\">"));
    QVERIFY(arabic.html.contains("<h2 dir=\"ltr\">add"));
    for (const auto *language :
         {"en", "zh-CN", "zh-TW", "ja", "ko", "fr", "de", "es", "it", "ru"}) {
      const auto document = presentInstructionHelp(reply(language));
      QVERIFY2(!document.rightToLeft, language);
      QVERIFY2(!document.html.contains("dir=\"rtl\""), language);
    }
  }

  void explainsAMissingEntryWithTheEnginesMessage() {
    const QJsonObject answer{{"schema_version", 1},
                             {"found", false},
                             {"reason", "no_entry"},
                             {"message", "No entry for 'frobnicate'."}};
    const auto document = presentInstructionHelp(answer);
    QVERIFY(!document.found);
    QCOMPARE(document.message, "No entry for 'frobnicate'.");
    QVERIFY(document.html.isEmpty());
    QVERIFY(document.plain.isEmpty());
    // An entry that is claimed but empty is no entry either.
    QVERIFY(!presentInstructionHelp({{"found", true}}).found);
  }

  void answersEveryInterfaceLanguageThroughTheRealWorker() {
#ifdef TEST_REAL_WORKER
    EngineClient client;
    QueryService queries(&client);
    bool offered = false;
    connect(&client, &EngineClient::message, this,
            [&](const QJsonObject &message) {
              if (message.value("type") != QLatin1String("hello"))
                return;
              queries.setAvailable(true);
              offered = message.value("capabilities")
                            .toArray()
                            .contains(QStringLiteral("instruction_help"));
            });
    client.start(TEST_REAL_WORKER);
    QTRY_VERIFY_WITH_TIMEOUT(queries.available(), 15000);
    QVERIFY(offered);

    struct Question {
      const char *architecture, *mnemonic, *family;
      bool found;
    };
    const Question questions[] = {{"x86_64", "add", "x86", true},
                                  {"aarch64", "ldaddalb", "arm64", true},
                                  {"ppc64", "vcmpequb.", "ppc", true},
                                  {"riscv64", "fadd.s", "riscv", true},
                                  {"evm", "push20", "evm", true},
                                  { "x86_64",
                                    "definitelynotaninstruction",
                                    "",
                                    false }};
    const char *languages[] = {"en", "zh-CN", "zh-TW", "ja", "ko", "fr",
                               "de", "es",    "it",    "ru", "ar"};
    for (const auto &question : questions) {
      QSet<QString> summaries;
      for (const auto *language : languages) {
        QJsonObject payload;
        bool done = false;
        queries.subscribe({"instruction_help",
                           { {"architecture", question.architecture},
                             {"mnemonic", question.mnemonic},
                             { "language",
                               language } }},
                          this, [&](const QJsonObject &response) {
                            QCOMPARE(response.value("status").toString(),
                                     QStringLiteral("ok"));
                            payload = response.value("payload").toObject();
                            done = true;
                          });
        QTRY_VERIFY_WITH_TIMEOUT(done, 15000);
        const auto context =
            QStringLiteral("%1 %2 %3")
                .arg(question.architecture, question.mnemonic, language);
        QCOMPARE(payload.value("schema_version").toInt(), 1);
        const auto document = presentInstructionHelp(payload);
        QCOMPARE(document.found, question.found);
        if (!question.found) {
          QCOMPARE(payload.value("reason").toString(),
                   QStringLiteral("no_entry"));
          QVERIFY2(document.message.contains(question.mnemonic),
                   qPrintable(context));
          continue;
        }
        QCOMPARE(payload.value("family").toString(),
                 QString::fromLatin1(question.family));
        QCOMPARE(payload.value("language").toString(),
                 QString::fromLatin1(language));
        QVERIFY2(!document.html.isEmpty() && !document.plain.isEmpty(),
                 qPrintable(context));
        QCOMPARE(document.rightToLeft, QLatin1String(language) == "ar");
        QVERIFY2(!payload.value("entry").toObject().value("fallback").toBool(),
                 qPrintable(context));
        summaries.insert(
            payload.value("entry").toObject().value("summary").toString());
      }
      if (question.found)
        // Eleven languages, eleven different texts.
        QCOMPARE(summaries.size(), qsizetype(11));
    }
    client.stop();
#else
    QSKIP("Real worker was not enabled in this build");
#endif
  }
};

QTEST_MAIN(InstructionHelpTests)
#include "InstructionHelpTests.moc"
