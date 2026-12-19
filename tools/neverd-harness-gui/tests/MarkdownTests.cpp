//===- MarkdownTests.cpp - Parsed chat content ---------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise real Qt Markdown structure, streaming completion, copy and images.
//===----------------------------------------------------------------------===//
#include "app/MarkdownDocument.h"

#include <QAbstractTextDocumentLayout>
#include <QClipboard>
#include <QGuiApplication>
#include <QRegularExpression>
#include <QTextBlock>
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
