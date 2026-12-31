//===- MarkdownTests.cpp - Parsed chat content ---------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise real Qt Markdown structure, streaming completion, copy and images.
//===----------------------------------------------------------------------===//
#include "app/MarkdownDocument.h"
#include "client/Passage.h"

#include <QAbstractTextDocumentLayout>
#include <QClipboard>
#include <QGuiApplication>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextTable>
#include <QtTest>

using namespace neverd::harness;
class MarkdownTests : public QObject {
  Q_OBJECT
private slots:
  void emphasisAndInlineCodeKeepTheirOwnStyles() {
    MarkdownDocument document;
    const QString source = "Plain **strong** and `sample.id` [link](report.md)";
    document.render(source, true, Qt::lightGray, Qt::black, Qt::cyan,
                    Qt::white);
    const auto &text = document.textDocument();
    const auto plain = text.find("Plain").charFormat();
    const auto strong = text.find("strong").charFormat();
    const auto code = text.find("sample.id").charFormat();
    QCOMPARE(plain.fontWeight(), int(QFont::Normal));
    QVERIFY(strong.fontWeight() > plain.fontWeight());
    QVERIFY(strong.foreground() != plain.foreground());
    QCOMPARE(text.find("link").charFormat().foreground().color(),
             QColor(Qt::cyan));
    QVERIFY(code.fontFixedPitch());
    QCOMPARE(code.background().style(), Qt::NoBrush);
    QCOMPARE(document.inlineCodeRects().size(), 1);
    QCOMPARE(text.toPlainText(), "Plain strong and sample.id link");
  }

  void conversationMapUsesOnlyRenderedCitations() {
    MarkdownDocument document;
    document.render(
        "First [1](nd-evidence://example). [File](file:///tmp/a)\n\n"
        "Second [2](nd-evidence://example).\n\n"
        "\x60[3](nd-evidence://example)\x60",
        true, Qt::lightGray, Qt::black, Qt::cyan, Qt::white);
    const auto links = document.evidenceLinks();
    QCOMPARE(links.size(), 2);
    QCOMPARE(links[0].toMap()["title"].toString(), "1");
    QCOMPARE(links[1].toMap()["link"].toString(), "nd-evidence://example");
    QVERIFY(links[1].toMap()["context"].toString().startsWith("Second"));
    QCOMPARE(links[1].toMap()["start"].toInt(),
             document.textDocument().find("2").selectionStart());
  }

  void passagesUseRenderedPositionsAcrossParagraphsAndFrames() {
    MarkdownDocument document;
    const auto render = [&](const QString &source) {
      document.render(source, true, Qt::lightGray, Qt::black, Qt::cyan,
                      Qt::white);
    };
    auto &body = document.textDocument();
    body.setTextWidth(65);
    render("开头🌿 **选择**\n\n`片段`。");
    auto cursor = body.find("选择");
    cursor.setPosition(body.find("片段").selectionEnd(),
                       QTextCursor::KeepAnchor);
    const auto selected =
        cursor.selectedText().replace(QChar::ParagraphSeparator, '\n');
    QCOMPARE(selected, QString("选择\n片段"));
    const auto start = cursor.selectionStart();
    const auto anchor = document.selectPassage("reply", 2, start, selected);
    QCOMPARE(anchor.value("messageId").toString(), "reply");
    QCOMPARE(anchor.value("version").toInt(), 2);
    QCOMPARE(anchor.value("text").toString(), selected);
    QCOMPARE(anchor.value("start").toInt(), start);
    QCOMPARE(document.locatePassage(anchor).value("end").toInt(),
             cursor.selectionEnd());
    QVERIFY(document.selectPassage("reply", 2, start + 1, selected).isEmpty());
    QVERIFY(document.selectPassage("reply", 2, start, "**选择**").isEmpty());

    // The framed code block has extra layout separators. Its range is not
    // the source position, nor the old position plus the quote length.
    render("新段🌱\n\n```txt\n选择   片段\n```");
    const auto moved = document.locatePassage(anchor);
    QCOMPARE(moved.value("start").toInt(), body.find("选择").selectionStart());
    QCOMPARE(moved.value("end").toInt(), body.find("片段").selectionEnd());
    render("新段🌱\n\n选择其他片段");
    QVERIFY(document.locatePassage(anchor).isEmpty());
  }

  void passageContextDisambiguatesWithoutTrustingStaleOffsets() {
    const QString original = "甲 目标 红。";
    const auto anchor = passage::select("message", 0, original, 2, "目标");
    QCOMPARE(anchor.value("version").toInt(), 1);
    const QString shifted = "乙 目标 蓝。 甲\t 目标 红。";
    const auto range = passage::locate(shifted, anchor);
    QCOMPARE(range.value("start").toInt(), shifted.lastIndexOf("目标"));
    QCOMPARE(range.value("end").toInt(), shifted.lastIndexOf("目标") + 2);
    QVERIFY(passage::locate(original + " " + original, anchor).isEmpty());
    QVERIFY(passage::locate("甲 目标 蓝。 乙 目标 红。", anchor).isEmpty());
    const auto bare = passage::select("message", 1, "aba", 0, "aba");
    QVERIFY(passage::locate("ababa", bare).isEmpty());

    const QVariantMap legacy{
        {"messageId", "message"}, {"start", 2}, {"text", "目标"}};
    QCOMPARE(passage::locate(original, legacy).value("end").toInt(), 4);
    QVERIFY(passage::locate("新增 " + original, legacy).isEmpty());
    QVERIFY(passage::locate("甲 其他 红。", legacy).isEmpty());
  }

  void passageBoundariesKeepSurrogatePairsAndSelectedSpaces() {
    const QString padding(31, u'边');
    const QString quote = "词🌿";
    const QString body = "🌱" + padding + quote + padding + "🌷";
    const int start = body.indexOf(quote);
    const auto anchor = passage::select("m", 1, body, start, quote);
    QCOMPARE(anchor.value("prefix").toString(), padding);
    QCOMPARE(anchor.value("suffix").toString(), padding);
    QVERIFY(passage::select("m", 1, body, start, quote.left(2)).isEmpty());
    QVERIFY(passage::select("m", 1, body, start + 2, quote.right(1)).isEmpty());
    QVERIFY(passage::select("m", 1, body, -1, quote).isEmpty());

    const QString spaced = "a   word\t  next   b";
    const QString excerpt = " word\t  next ";
    const auto spaces = passage::select("m", 1, spaced, 3, excerpt);
    QCOMPARE(spaces.value("text").toString(), excerpt);
    const auto range = passage::locate(spaced, spaces);
    QCOMPARE(range.value("start").toInt(), 3);
    QCOMPARE(range.value("end").toInt(), 3 + excerpt.size());
    QVERIFY(passage::select("m", 1, spaced, 1, "   ").isEmpty());
  }

  void inlineCodeTracksWrappedLinesAndTableCells() {
    MarkdownDocument document;
    auto render = [&](const QString &s) {
      document.render(s, true, Qt::lightGray, Qt::black, Qt::cyan, Qt::white);
    };
    render("Before `one two three four five six seven eight nine ten` after.");
    auto *text = document.textDocument().find("Before").document();
    text->setTextWidth(115);
    const auto spans = document.inlineCodeRects();
    QVERIFY(spans.size() > 1);
    for (qsizetype i = 1; i < spans.size(); ++i)
      QVERIFY(spans[i].toRectF().top() > spans[i - 1].toRectF().top());
    text->setTextWidth(1000);
    QCOMPARE(document.inlineCodeRects().size(), 1);
    render("| Name | Value |\n| --- | --- |\n| Key | `second` |\n| Other | "
           "data |");
    const auto lines = document.tableRules();
    QCOMPARE(lines.size(), 2);
    const auto headers = document.tableHeaders();
    QCOMPARE(headers.size(), 1);
    const auto header = headers.first().toRectF();
    const auto title =
        text->documentLayout()->blockBoundingRect(text->find("Name").block());
    QVERIFY(header.top() < title.top());
    QVERIFY(header.bottom() > title.bottom());
    QCOMPARE(header.bottom(), lines.first().toRectF().top());
    QCOMPARE(header.left(), lines.first().toRectF().left());
    QVERIFY(header.left() >= 0 && header.right() <= text->textWidth() + 1);
    const auto chips = document.inlineCodeRects();
    QCOMPARE(chips.size(), 1);
    const auto pill = chips.first().toRectF();
    QVERIFY(pill.top() > lines.first().toRectF().top());
    QVERIFY(pill.bottom() < lines.last().toRectF().top());
    text->setTextWidth(125);
    render("| Name | A longer label that wraps |\n| --- | --- |");
    QCOMPARE(document.tableHeaders().size(), 1);
    const auto single = document.tableHeaders().first().toRectF();
    const auto wrapped =
        text->documentLayout()->blockBoundingRect(text->find("longer").block());
    QVERIFY(single.top() < wrapped.top());
    QVERIFY(single.bottom() > wrapped.bottom());
    render("Only prose\n\n```\ncode\n```");
    QVERIFY(document.inlineCodeRects().isEmpty());
    QVERIFY(document.tableRules().isEmpty());
    QVERIFY(document.tableHeaders().isEmpty());
  }

  void markdownUsesTheExplicitUiFont() {
    MarkdownDocument document;
    QFont font = QGuiApplication::font();
    font.setPointSizeF(11.5);
    document.render("Plain text and `code`.", true, Qt::white, Qt::black,
                    Qt::cyan, Qt::gray, font);
    QCOMPARE(document.textDocument().defaultFont(), font);
    for (auto it = document.textDocument().begin().begin(); !it.atEnd(); ++it)
      if (!it.fragment().charFormat().fontFixedPitch())
        QCOMPARE(it.fragment().charFormat().fontFamilies().toStringList(),
                 font.families());
    font.setPointSizeF(13.5);
    document.render("A resized paragraph.", true, Qt::white, Qt::black,
                    Qt::cyan, Qt::gray, font);
    QCOMPARE(document.textDocument().defaultFont(), font);
  }
  void codeSizeIsIndependentOfProse() {
    MarkdownDocument document;
    QFont body = QGuiApplication::font();
    body.setPointSizeF(12);
    document.render("Text and `inline`.\n\n```cpp\nfenced();\n```", true,
                    Qt::white, Qt::black, Qt::cyan, Qt::gray, body, 17);
    const auto &text = document.textDocument();
    QCOMPARE(text.defaultFont().pointSizeF(), 12.0);
    QCOMPARE(text.find("inline").charFormat().fontPointSize(), 17.0);
    QCOMPARE(text.find("fenced").charFormat().fontPointSize(), 17.0);
    document.render("plain", false, Qt::white, Qt::black, Qt::cyan, Qt::gray,
                    body, 15);
    QCOMPARE(text.find("plain").charFormat().fontPointSize(), 15.0);
  }
  void replyColorsPreserveTextThroughStreaming() {
    MarkdownDocument document;
    const QFont font = QGuiApplication::font();
    const QVariantMap colors{{"inlineCode", QColor(Qt::cyan)},
                             {"keyword", QColor(Qt::blue)},
                             {"string", QColor(Qt::yellow)},
                             {"number", QColor(Qt::magenta)},
                             {"comment", QColor(Qt::green)}};
    const QString code =
        "for note in [42, \"#example\"]:  # notes\n    print(note)";
    const QString partial = "Open `notes/`.\n\n```py\n" + code;
    const auto &text = document.textDocument();
    const auto ink = [&](const char *word) {
      return text.find(word).charFormat().foreground().color();
    };
    document.render(partial, true, Qt::white, Qt::black, Qt::red, Qt::gray,
                    font, 13, colors);
    QCOMPARE(ink("notes/"), QColor(Qt::cyan));
    QCOMPARE(ink("for"), QColor(Qt::blue));
    QCOMPARE(ink("42"), QColor(Qt::magenta));
    QCOMPARE(ink("example"), QColor(Qt::yellow));
    QCOMPARE(ink("# notes"), QColor(Qt::green));
    const QString source =
        partial + "\n```\n\n```text\nreturn 19\n```\n\n[More](notes.md)";
    document.render(source, true, Qt::lightGray, Qt::white, Qt::red, Qt::gray,
                    font, 13, colors);
    QCOMPARE(ink("Open"), QColor(Qt::lightGray));
    QCOMPARE(ink("42"), QColor(Qt::magenta));
    QCOMPARE(ink("19"), QColor(Qt::white));
    QCOMPARE(ink("More"), QColor(Qt::red));
    document.copyCodeAt(text.find("example").selectionStart());
    QCOMPARE(QGuiApplication::clipboard()->text(), code);
    document.copySource();
    QCOMPARE(QGuiApplication::clipboard()->text(), source);
    document.render(code, false, Qt::white, Qt::black, Qt::red, Qt::gray, font,
                    13, colors);
    QCOMPARE(ink("42"), QColor(Qt::white));
    QCOMPARE(text.toPlainText(), code);
  }

  void documentExcerptsUseTheirDisplayedLanguage() {
    const auto mode = &MarkdownDocument::documentLanguage;
    QCOMPARE(mode("web", "HTML", "source", 0), "html");
    QCOMPARE(mode("web", "HTML", "source", 1), "javascript");
    QCOMPARE(mode("web", "TSX", "source", 0), "typescript");
    QCOMPARE(mode("web", "CSS", "source", 0), "css");
    QCOMPARE(mode("wasm", {}, "source", 0), "c");
    QCOMPARE(mode("cil", {}, "source", 0), "c");
    QCOMPARE(mode("java", "Java 11", "instructions", 0), "asm");
    QCOMPARE(mode("lua", "LuaJIT", "source", 1), "lua");
    QCOMPARE(mode("python", "CPython", "source", 1), "python");
    QVERIFY(mode("web", "HTML", "functions", 0).isEmpty());
  }

  void languageModesMatchFileNamesInterpretersAndFences() {
    MarkdownDocument document;
    const auto mode = [&](const QString &file, const QString &text = {}) {
      return document.fileLanguage(file, text);
    };
    QCOMPARE(mode("books/reading.PY"), "python");
    QCOMPARE(mode("chapters.tsx"), "typescript");
    QCOMPARE(mode("labels.ts", "<?xml version=\"1.0\"?>\n<!DOCTYPE TS>"),
             "xml");
    QCOMPARE(mode("labels.ts", "const xml = '<?xml version=\"1.0\"?>';"),
             "typescript");
    QCOMPARE(mode("Makefile"), "make");
    QCOMPARE(mode("CMakeLists.txt"), "cmake");
    QCOMPARE(mode(".env.local"), "ini");
    QCOMPARE(mode("README.Markdown"), "markdown");
    QCOMPARE(mode("notes.txt"), "plain");
    QCOMPARE(mode("report.unknown", "#!/usr/bin/env -S python3 -u\n"),
             "python");
    QCOMPARE(mode("task", "#!/bin/bash\n"), "sh");
    QCOMPARE(mode("config", "  {\n \"title\": \"🌿\" }"), "json");
    QCOMPARE(mode("weekly.data", "from pathlib import Path\n"), "python");
    QCOMPARE(mode("weekly.py", "#!/bin/sh\n"), "python");
    QCOMPARE(mode("no-extension", "weekly(42)"), "generic");
    QCOMPARE(syntax::fence("C++ title"), "cpp");
    QCOMPARE(syntax::fence("ts"), "typescript");
    QCOMPARE(syntax::fence("console"), QString());
    for (const auto &entry : document.languages()) {
      const auto choice = entry.toMap();
      const auto id = choice["id"].toString();
      QVERIFY(!id.isEmpty());
      QCOMPARE(mode("sample" + choice["detail"].toString()), id);
      QCOMPARE(syntax::fence(id), id);
    }
  }

  void fileSourcePreservesTextAndTokenBoundaries() {
    MarkdownDocument document;
    QVariantMap palette{
        {"keyword", QColor(Qt::cyan)},     {"control", QColor(Qt::blue)},
        {"function", QColor(Qt::red)},     {"variable", QColor(Qt::darkBlue)},
        {"type", QColor(Qt::magenta)},     {"constant", QColor(Qt::darkCyan)},
        {"comment", QColor(Qt::green)},    {"string", QColor(Qt::yellow)},
        {"number", QColor(Qt::darkYellow)}};
    const auto &text = document.textDocument();
    const auto render = [&](const QString &id, const QString &source) {
      document.render(source, false, Qt::white, Qt::black, Qt::cyan, Qt::gray,
                      QGuiApplication::font(), 12, palette, id);
      QCOMPARE(text.toPlainText(), source);
      QVERIFY(document.codePanels().isEmpty());
      document.copySource();
      QCOMPARE(QGuiApplication::clipboard()->text(), source);
    };
    const auto ink = [&](const char *word) {
      return text.find(word).charFormat().foreground().color();
    };
    const QString python =
        "'''Notes\n# 🌿 chapters'''\n"
        "def pages(size: int):\n\treturn size + 0xAA  # total";
    render("python", python);
    QCOMPARE(ink("chapters"), QColor(Qt::yellow));
    QCOMPARE(ink("def"), QColor(Qt::cyan));
    QCOMPARE(ink("pages"), QColor(Qt::red));
    QCOMPARE(ink("int"), QColor(Qt::magenta));
    QCOMPARE(ink("return"), QColor(Qt::blue));
    QCOMPARE(ink("0xAA"), QColor(Qt::darkYellow));
    QCOMPARE(ink("total"), QColor(Qt::green));
    QCOMPARE(document.sourceLineCount(), 4);
    QCOMPARE(document.sourcePosition(0), -1);
    QCOMPARE(document.sourcePosition(5), -1);
    QCOMPARE(document.sourcePosition(3), python.indexOf("def"));
    QCOMPARE(document.sourcePosition(2, 4), python.indexOf("🌿"));
    QCOMPARE(document.sourcePosition(2, 6), python.indexOf("chapters"));
    QCOMPARE(document.sourcePosition(2, 0), -1);
    QCOMPARE(document.sourcePosition(2, 99), -1);
    QCOMPARE(document.sourceLineNumber(python.indexOf("def") - 1), 2);
    QCOMPARE(document.sourceLineNumber(python.size()), 4);
    QCOMPARE(document.sourceLineNumber(python.size() + 1), 0);
    const auto rows = document.sourceLines(python.indexOf("chapters"),
                                           python.indexOf("size:"));
    QCOMPARE(rows.size(), 2);
    QCOMPARE(rows.first().toMap()["number"].toInt(), 2);
    QCOMPARE(rows.last().toMap()["position"].toInt(), python.indexOf("def"));
    palette["control"] = QColor(Qt::darkGreen);
    render("python", python);
    QCOMPARE(ink("return"), QColor(Qt::darkGreen));
    render("plain", python);
    QCOMPARE(ink("return"), QColor(Qt::white));
    render("javascript", "const msg = `first\n// literal`; // comment");
    QCOMPARE(ink("literal"), QColor(Qt::yellow));
    QCOMPARE(ink("comment"), QColor(Qt::green));
    render("json", "{\"title\":\"Demo // code\", \"pages\":6.02e+3}");
    QCOMPARE(ink("title"), QColor(Qt::darkBlue));
    QCOMPARE(ink("code"), QColor(Qt::yellow));
    QCOMPARE(ink("6.02e+3"), QColor(Qt::darkYellow));
    render("xml", "<title name=\"page\">📖 &amp; text</title>\n<!-- notes -->");
    QCOMPARE(ink("title"), QColor(Qt::cyan));
    QCOMPARE(ink("page"), QColor(Qt::yellow));
    QCOMPARE(ink("notes"), QColor(Qt::green));
    render("lua", "--[[book\nnotes]] local book = [[Chapter\none]]");
    QCOMPARE(ink("notes"), QColor(Qt::green));
    QCOMPARE(ink("one"), QColor(Qt::yellow));
    render("generic", "render(\"not // a comment\", 12); /* unfinished");
    QCOMPARE(ink("render"), QColor(Qt::red));
    QCOMPARE(ink("comment"), QColor(Qt::yellow));
    render("cpp", "return 0;");
    QCOMPARE(ink("return"), QColor(Qt::darkGreen));
  }

  void headersAndRawLiteralsKeepTheirOwnInk() {
    MarkdownDocument document;
    const QVariantMap palette{{"keyword", QColor(Qt::cyan)},
                              {"comment", QColor(Qt::green)},
                              {"string", QColor(Qt::yellow)}};
    const auto &text = document.textDocument();
    const auto ink = [&](const char *word) {
      return text.find(word).charFormat().foreground().color();
    };
    document.render("#include <string>  // header\n"
                    "const char *label = R\"note(weekly\n"
                    "// not a comment)note\"; // outside",
                    false, Qt::white, Qt::black, Qt::cyan, Qt::gray,
                    QGuiApplication::font(), 12, palette, "cpp");
    QCOMPARE(ink("<string>"), QColor(Qt::yellow));
    QCOMPARE(ink("header"), QColor(Qt::green));
    QCOMPARE(ink("not a comment"), QColor(Qt::yellow));
    QCOMPARE(ink("outside"), QColor(Qt::green));
    document.render("fn title<'a>(name: &'a str) -> &'a str { // lifetime\n"
                    "    let s = r#\"first\n/* still a string */\"#;\n"
                    "    name\n}",
                    false, Qt::white, Qt::black, Qt::cyan, Qt::gray,
                    QGuiApplication::font(), 12, palette, "rust");
    QCOMPARE(ink("lifetime"), QColor(Qt::green));
    QCOMPARE(ink("still a string"), QColor(Qt::yellow));
  }

  void literalDelimitersDoNotEatTheNextToken() {
    MarkdownDocument document;
    const QVariantMap palette{{"number", QColor(Qt::blue)},
                              {"comment", QColor(Qt::green)},
                              {"string", QColor(Qt::yellow)}};
    const auto ink = [&](const char *word) {
      return document.textDocument()
          .find(word)
          .charFormat()
          .foreground()
          .color();
    };
    document.render("int total = 12'000; // pages\n"
                    "auto color = 0xAA'20; char suffix = 'x';",
                    false, Qt::white, Qt::black, Qt::cyan, Qt::gray,
                    QGuiApplication::font(), 12, palette, "cpp");
    QCOMPARE(ink("000"), QColor(Qt::blue));
    QCOMPARE(ink("pages"), QColor(Qt::green));
    QCOMPARE(ink("20"), QColor(Qt::blue));
    QCOMPARE(ink("'x'"), QColor(Qt::yellow));
    document.render("--[=[\nbook ]] chapter\n]=]\n"
                    "local title = [==[a ]=]\n-- literal]==] -- end",
                    false, Qt::white, Qt::black, Qt::cyan, Qt::gray,
                    QGuiApplication::font(), 12, palette, "lua");
    QCOMPARE(ink("chapter"), QColor(Qt::green));
    QCOMPARE(ink("literal"), QColor(Qt::yellow));
    QCOMPARE(ink("-- end"), QColor(Qt::green));
  }

  void markupColorsStyleAndScriptAsSource() {
    MarkdownDocument document;
    const QVariantMap palette{
        {"keyword", QColor(Qt::blue)},  {"variable", QColor(Qt::darkBlue)},
        {"type", QColor(Qt::magenta)},  {"number", QColor(Qt::darkYellow)},
        {"comment", QColor(Qt::green)}, {"string", QColor(Qt::yellow)}};
    const auto &text = document.textDocument();
    const auto ink = [&](const char *word) {
      return text.find(word).charFormat().foreground().color();
    };
    const QString markup =
        "<!-- <style> -->\n"
        "<style>.label { color: #7cbbff; }\n/* color */</style>\n"
        "<script\n lang=\"ts\">const books: string[] = [\"Weekly\"];\n"
        "const note = `title\n// inside`; // outside\n"
        "</script><small>return</small>\n"
        "<SCRIPT>let index = 45; </SCRIPT><p title='end'>Notes</p>\n"
        "<script src='other.js' /><p>Summary</p>";
    document.render(markup, false, Qt::white, Qt::black, Qt::cyan, Qt::gray,
                    QGuiApplication::font(), 12, palette, "html");
    QCOMPARE(text.toPlainText(), markup);
    QCOMPARE(ink("color"), QColor(Qt::darkBlue));
    QCOMPARE(ink("7cbbff"), QColor(Qt::darkYellow));
    QCOMPARE(ink("/* color */"), QColor(Qt::green));
    QCOMPARE(ink("const"), QColor(Qt::blue));
    QCOMPARE(ink("string"), QColor(Qt::magenta));
    QCOMPARE(ink("Weekly"), QColor(Qt::yellow));
    QCOMPARE(ink("inside"), QColor(Qt::yellow));
    QCOMPARE(ink("outside"), QColor(Qt::green));
    QCOMPARE(ink("return"), QColor(Qt::white));
    QCOMPARE(ink("45"), QColor(Qt::darkYellow));
    QCOMPARE(ink("end"), QColor(Qt::yellow));
    QCOMPARE(ink("Summary"), QColor(Qt::white));
  }

  void consecutiveFencesResetTheirState() {
    MarkdownDocument document;
    const QVariantMap palette{{"keyword", QColor(Qt::cyan)},
                              {"comment", QColor(Qt::green)}};
    document.render("```cpp\n/* excerpt\n```\n\n```cpp\nint count;\n```", true,
                    Qt::white, Qt::black, Qt::cyan, Qt::gray,
                    QGuiApplication::font(), 12, palette);
    const auto panels = document.codePanels();
    QCOMPARE(panels.size(), 2);
    QCOMPARE(
        document.textDocument().find("int").charFormat().foreground().color(),
        QColor(Qt::cyan));
    document.copyCodeAt(panels.last().toMap()["position"].toInt());
    QCOMPARE(QGuiApplication::clipboard()->text(), "int count;");
  }

  void multilineLiteralsSurviveStreamingAndStopAtTheFence() {
    MarkdownDocument document;
    const QVariantMap syntax{{"keyword", QColor(Qt::blue)},
                             {"comment", QColor(Qt::green)},
                             {"string", QColor(Qt::yellow)}};
    const auto &text = document.textDocument();
    const auto ink = [&](const char *word) {
      return text.find(word).charFormat().foreground().color();
    };
    QString source = "```python\n\"\"\"Notes\n# inside";
    document.render(source, true, Qt::white, Qt::black, Qt::cyan, Qt::gray,
                    QGuiApplication::font(), 13, syntax);
    QCOMPARE(ink("inside"), QColor(Qt::yellow));
    source += "\nreturn\"\"\"\n# outside\nim";
    QVERIFY(document.extendStream(source, Qt::black, syntax));
    QCOMPARE(ink("return"), QColor(Qt::yellow));
    QCOMPARE(ink("outside"), QColor(Qt::green));
    QVERIFY(document.extendStream(source + "port books", Qt::black, syntax));
    QCOMPARE(ink("import"), QColor(Qt::blue));
    source += "port books\n```\n\n```cpp\n/* notes\n42 */ int i;\n```";
    document.render(source, true, Qt::white, Qt::black, Qt::cyan, Qt::gray,
                    QGuiApplication::font(), 13, syntax);
    QCOMPARE(ink("42"), QColor(Qt::green));
    QCOMPARE(ink("int"), QColor(Qt::blue));
    QCOMPARE(text.find("int").charFormat().fontFixedPitch(), true);
  }

  void streamingExtendsOnlyLiteralTails() {
    MarkdownDocument document;
    const QVariantMap syntax{{"keyword", QColor(Qt::blue)},
                             {"number", QColor(Qt::red)}};
    const auto render = [&](const QString &s) {
      document.render(s, true, Qt::white, Qt::black, Qt::cyan, Qt::gray,
                      QGuiApplication::font(), 13, syntax);
    };
    const auto grow = [&](const QString &s) {
      return document.extendStream(s, Qt::black, syntax);
    };
    const auto &text = document.textDocument();
    render("## Title\n\nHello");
    QVERIFY(grow("## Title\n\nHello 世界！"));
    QCOMPARE(text.lastBlock().text(), QString("Hello 世界！"));
    QVERIFY(!grow("## Title\n\nHello 世界！ **bold**"));
    QVERIFY(!grow("Replaced"));
    const QString start = "Example\n\n```py\nret";
    render(start);
    const QString lines = start + "urn 42\nif";
    QVERIFY(grow(lines));
    QCOMPARE(text.find("return").charFormat().foreground().color(),
             QColor(Qt::blue));
    QCOMPARE(text.find("42").charFormat().foreground().color(),
             QColor(Qt::red));
    QCOMPARE(text.find("if").charFormat().foreground().color(),
             QColor(Qt::blue));
    QVERIFY(grow(lines + "fy"));
    QCOMPARE(text.find("iffy").charFormat().foreground().color(),
             QColor(Qt::black));
    document.copyCodeAt(text.find("iffy").selectionStart());
    QCOMPARE(QGuiApplication::clipboard()->text(), "return 42\niffy");
    document.copySource();
    QCOMPARE(QGuiApplication::clipboard()->text(), lines + "fy");
    QVERIFY(!grow(lines + "fy\n`"));
    render(lines + "fy\n```\n\n**Done**");
    QCOMPARE(document.codePanels().size(), 1);
    QVERIFY(text.find("Done").charFormat().fontWeight() >= QFont::Bold);
  }

  void copyChoicesPreserveMarkdownOrder() {
    MarkdownDocument document;
    const QString source =
        "> A **note**\n\n~~~cpp\n  line 1\n\n  line 2\n~~~\n\n> End";
    document.render(source, true, Qt::white, Qt::black, Qt::cyan, Qt::gray);
    const auto parts = document.copyParts();
    QCOMPARE(parts.size(), 3);
    QCOMPARE(parts[0].toMap()["text"].toString(), "A note");
    QCOMPARE(parts[1].toMap()["language"].toString(), "cpp");
    QCOMPARE(parts[1].toMap()["text"].toString(), "  line 1\n\n  line 2");
    QCOMPARE(parts[2].toMap()["text"].toString(), "End");
    document.render("plain", true, Qt::white, Qt::black, Qt::cyan, Qt::gray);
    QVERIFY(document.copyParts().isEmpty());
  }
  void richStructureAndCopy() {
    MarkdownDocument document;
    const QString source =
        "# Result\n\n**Verified** at `0x140001000`.\n\n"
        "- first\n- second\n\n```cpp\nreturn -5;\n```\n\n"
        "| value | meaning |\n| --- | --- |\n| -5 | checksum |\n\n"
        "[report](reports/result.md)\n";
    document.render(source, true, Qt::white, Qt::black, Qt::cyan, Qt::gray);
    const auto &text = document.textDocument();
    QCOMPARE(text.begin().blockFormat().headingLevel(), 1);
    QVERIFY(text.toPlainText().contains("return -5;"));
    QVERIFY(!text.toPlainText().contains("```"));
    bool table = false, list = false, bold = false, link = false;
    int code = -1;
    for (auto *frame : text.rootFrame()->childFrames())
      table |= qobject_cast<QTextTable *>(frame) != nullptr;
    for (auto block = text.begin(); block.isValid(); block = block.next()) {
      list |= block.textList() != nullptr;
      if (block.text().contains("return -5;"))
        code = block.position();
      for (auto it = block.begin(); !it.atEnd(); ++it) {
        const auto format = it.fragment().charFormat();
        bold |= format.fontWeight() >= QFont::Bold;
        link |= format.anchorHref() == "reports/result.md";
      }
    }
    QVERIFY(table && list && bold && link);
    QVERIFY(document.hasCodeAt(code));
    document.copyCodeAt(code);
    QCOMPARE(QGuiApplication::clipboard()->text(), "return -5;");
    document.copySource();
    QCOMPARE(QGuiApplication::clipboard()->text(), source);
  }
  void incompleteFenceAndLiteralHtml() {
    MarkdownDocument document;
    document.render("```cpp\nreturn 7;", true, Qt::white, Qt::black, Qt::cyan,
                    Qt::gray);
    QVERIFY(document.textDocument().toPlainText().contains("return 7;"));
    document.render("```cpp\nreturn 7;\n```\n\n**done**", true, Qt::white,
                    Qt::black, Qt::cyan, Qt::gray);
    QVERIFY(document.textDocument().toPlainText().endsWith("done"));
    document.render(
        "<b>literal</b>\n\n![remote](https://invalid.example/image.png)", true,
        Qt::white, Qt::black, Qt::cyan, Qt::gray);
    QVERIFY(document.textDocument().toPlainText().contains("<b>literal</b>"));
    QVERIFY(document.textDocument().toPlainText().contains("[remote]"));
    QVERIFY(!document.textDocument().toPlainText().contains(
        QChar::ObjectReplacementCharacter));
  }
  void neighboringLanguagesKeepIndependentCopyTargets() {
    MarkdownDocument document;
    document.render(
        "```cpp\nint count = 3;\n```\n\n```json\n{\"count\": 3}\n```", true,
        Qt::white, Qt::black, Qt::cyan, Qt::gray);
    const auto panels = document.codePanels();
    QCOMPARE(panels.size(), 2);
    QCOMPARE(panels.last().toMap()["language"].toString(), "json");
    document.copyCodeAt(panels.first().toMap()["position"].toInt());
    QCOMPARE(QGuiApplication::clipboard()->text(), "int count = 3;");
  }

  void tableAfterCodeHasOneHeaderLine() {
    MarkdownDocument document;
    document.render(
        "```txt\nNote\n```\n\n| Name | Value |\n| --- | ---: |\n| A | B |",
        true, Qt::white, Qt::black, Qt::cyan, Qt::gray);
    const auto &text = document.textDocument();
    const auto *table = text.find("Name").currentTable();
    QVERIFY(table);
    QCOMPARE(table->format().headerRowCount(), 1);
    QCOMPARE(document.tableRules().size(), 1);
    QVERIFY(text.find("Value").blockFormat().alignment() & Qt::AlignRight);
    QCOMPARE(table->cellAt(0, 0).firstCursorPosition().block().text(), "Name");
    QCOMPARE(table->cellAt(0, 1).firstCursorPosition().block().text(), "Value");
    QCOMPARE(text.find("Name").charFormat().fontWeight(),
             text.find("Value").charFormat().fontWeight());
    QVERIFY(text.find("Name").charFormat().fontWeight() >= QFont::DemiBold);
  }

  void quotesKeepTheOriginalTextAndFollowReflow() {
    MarkdownDocument document;
    const QString source =
        "> A note with **emphasis** in a long quotation.\n\nBody";
    document.render(source, true, Qt::white, Qt::black, Qt::cyan, Qt::gray);
    auto &text = *document.textDocument().rootFrame()->document();
    text.setTextWidth(480);
    QCOMPARE(document.quoteBars().size(), 1);
    const auto wide = document.quoteBars().first().toRectF();
    text.setTextWidth(110);
    QVERIFY(document.quoteBars().first().toRectF().height() > wide.height());
    document.copySource();
    QCOMPARE(QGuiApplication::clipboard()->text(), source);
    document.render(source, false, Qt::white, Qt::black, Qt::cyan, Qt::gray);
    QVERIFY(document.quoteBars().isEmpty());
  }

  void readingRhythmScalesWithProse() {
    MarkdownDocument document;
    auto font = QGuiApplication::font();
    qreal margin = 0;
    for (int size : {12, 20}) {
      font.setPointSize(size);
      document.render(
          "Opening.\n\n## Section\n\nFollowing.\n\nParagraph.\n\n- One\n- Two",
          true, Qt::white, Qt::black, Qt::cyan, Qt::gray, font);
      const auto &text = document.textDocument();
      const auto top = [&](const QString &word) {
        return text.find(word).blockFormat().topMargin();
      };
      QCOMPARE(top("Opening"), 0);
      QVERIFY(top("Section") > top("Paragraph"));
      QVERIFY(top("Paragraph") > top("Following"));
      QVERIFY(top("Following") > top("Two"));
      QVERIFY(top("Section") > margin);
      margin = top("Section");
    }
  }

  void headingsUseTheConversationScale() {
    MarkdownDocument document;
    QFont font = QGuiApplication::font();
    font.setPointSizeF(12);
    document.render("# Overview\n\n## Notes\n\n### Details\n\nBody", true,
                    Qt::white, Qt::black, Qt::cyan, Qt::gray, font);
    const auto &text = document.textDocument();
    const auto size = [&](const char *word) {
      return text.find(word).charFormat().fontPointSize();
    };
    QVERIFY(size("Overview") <= 1.4 * font.pointSizeF());
    QVERIFY(size("Overview") > size("Notes"));
    QVERIFY(size("Notes") > size("Details"));
    QVERIFY(size("Details") >= font.pointSizeF());
  }

  void replyOutlineUsesDocumentPositions() {
    QTest::failOnWarning(QRegularExpression("^QTextCursor::setPosition:"));
    MarkdownDocument document;
    const auto render = [&](const QString &source) {
      document.render(source, true, Qt::lightGray, Qt::black, Qt::cyan,
                      Qt::white);
    };
    render("# First **part**\n\n```python\n# Not a heading\nprint(1)\n```\n\n"
           "## Same\n\nOne.\n\n## Same\n\nTwo.");
    const auto panel = document.codePanels().first().toMap();
    QCOMPARE(panel["lines"].toInt(), 2);
    const int pos = panel["position"].toInt();
    QTextCursor selection(document.textDocument().findBlock(pos));
    QCOMPARE(panel["padding"].toReal(),
             selection.currentFrame()->frameFormat().padding());
    selection.setPosition(panel["end"].toInt(), QTextCursor::KeepAnchor);
    QCOMPARE(selection.selectedText().replace(QChar::ParagraphSeparator, '\n'),
             "# Not a heading\nprint(1)");
    const auto outline = document.outline();
    QCOMPARE(outline.size(), 4);
    QCOMPARE(outline[0].toMap()["text"].toString(), "First part");
    QCOMPARE(outline[1].toMap()["position"].toInt(), pos);
    QCOMPARE(outline[1].toMap()["language"].toString(), "python");
    for (int i : {2, 3}) {
      const auto item = outline[i].toMap();
      QCOMPARE(item["level"].toInt(), 2);
      QCOMPARE(
          document.textDocument().findBlock(item["position"].toInt()).text(),
          "Same");
    }
    QVERIFY(outline[2].toMap()["position"].toInt() <
            outline[3].toMap()["position"].toInt());
    render("Plain text only.");
    QVERIFY(document.outline().isEmpty());
  }

  void sourceKeepsItsDirectionInsideARightToLeftReply() {
    MarkdownDocument document;
    const QString code = "{\n  \"label\": \"كتاب\"\n}";
    const QString source = "ملاحظة\n\n```json\n" + code + "\n```\n\nالنهاية";
    document.render(source, true, Qt::white, Qt::black, Qt::cyan, Qt::gray);
    const auto &text = document.textDocument();
    const auto panel = document.codePanels().first().toMap();
    const auto start = panel["position"].toInt();
    const auto end = panel["end"].toInt();
    QVERIFY(text.begin().textDirection() == Qt::RightToLeft);
    for (auto block = text.findBlock(start);
         block.isValid() && block.position() < end; block = block.next()) {
      QCOMPARE(block.blockFormat().layoutDirection(), Qt::LeftToRight);
      QVERIFY(block.blockFormat().alignment().testFlag(Qt::AlignLeft));
    }
    QVERIFY(text.lastBlock().textDirection() == Qt::RightToLeft);
    document.copyCodeAt(start);
    QCOMPARE(QGuiApplication::clipboard()->text(), code);
  }

  void codePanelsTrackFencesAndCopyAcrossReflow() {
    MarkdownDocument document;
    const auto render = [&](const QString &source) {
      document.render(source, true, Qt::white, Qt::black, Qt::cyan, Qt::gray);
    };
    render("An `inline` span.\n\n```cpp\nfirst();\nsecond();\n```\n\n"
           "Another paragraph.\n\n```\nend\n```");
    const auto panels = document.codePanels();
    QCOMPARE(panels.size(), 2);
    const auto first = panels.first().toMap();
    const auto last = panels.last().toMap();
    QCOMPARE(first["language"].toString(), QString("cpp"));
    QVERIFY(last["language"].toString().isEmpty());
    const auto firstPanel = first["bounds"].toRectF();
    const auto inlineSpans = document.inlineCodeRects();
    QCOMPARE(inlineSpans.size(), 1);
    QVERIFY(inlineSpans.first().toRectF().bottom() <= firstPanel.top());
    QVERIFY(firstPanel.bottom() <= last["bounds"].toRectF().top());
    document.copyCodeAt(first["position"].toInt());
    QCOMPARE(QGuiApplication::clipboard()->text(),
             QString("first();\nsecond();"));
    document.copyCodeAt(last["position"].toInt());
    QCOMPARE(QGuiApplication::clipboard()->text(), QString("end"));
    render("Only `inline` now.");
    QVERIFY(document.codePanels().isEmpty());
  }
};
QTEST_MAIN(MarkdownTests)
#include "MarkdownTests.moc"
