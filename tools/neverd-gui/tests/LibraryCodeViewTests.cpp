#include "../../common/reading/StackLayout.h"
#include "LibraryCodeView.h"
#include "PageBytes.h"

#include <QClipboard>
#include <QFile>
#include <QGuiApplication>
#include <QHash>
#include <QJsonObject>
#include <QProcess>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>
#include <vector>

namespace {
// Compile the projected text itself. Testing originalSelection() here
// would miss invalid syntax introduced only by the reading view.
void compileSource(const QString &text, bool cpp) {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const QString name = cpp ? "view.cpp" : "view.c";
  QFile file(directory.filePath(name));
  QVERIFY(file.open(QIODevice::WriteOnly));
  const auto bytes = text.toUtf8();
  QCOMPARE(file.write(bytes), bytes.size());
  file.close();
  QProcess compiler;
  compiler.setWorkingDirectory(directory.path());
  compiler.setProcessChannelMode(QProcess::MergedChannels);
#ifdef _MSC_VER
  const QStringList flags{"/nologo", cpp ? "/std:c++20" : "/std:c17", "/c",
                          name};
#else
  const QStringList flags{cpp ? "-std=c++20" : "-std=c17", "-pedantic-errors",
                          "-c", name};
#endif
  compiler.start(
      QString::fromLocal8Bit(cpp ? TEST_CXX_COMPILER : TEST_C_COMPILER), flags);
  QVERIFY2(compiler.waitForFinished(), qPrintable(compiler.errorString()));
  QCOMPARE(compiler.exitStatus(), QProcess::NormalExit);
  QVERIFY2(compiler.exitCode() == 0, compiler.readAll().constData());
}

QJsonObject region(QString id, qint64 begin, qint64 end) {
  return {{"id", id},
          {"display_name", "std::vector<unsigned int>::size"},
          {"foldable", true},
          {"mapping_status", "mapped"},
          {"spans",
           QJsonArray{QJsonObject{{"begin_byte", begin}, {"end_byte", end}}}}};
}
} // namespace

class LibraryCodeViewTests final : public QObject {
  Q_OBJECT
private slots:
  void stackLayoutIsOnlyAProjection_data() {
    QTest::addColumn<QString>("header");
    QTest::addColumn<QString>("storage");
    QTest::newRow("HighC") << "_Alignas(16) struct frame_12AB"
                           << "stack_storage";
    QTest::newRow("C++") << "alignas(16) struct frame_12AB" << "stack_storage";
    QTest::newRow("LLVM C") << "_Alignas(16) struct" << "frame0";
    QTest::newRow("LLVM C natural alignment") << "struct" << "frame1";
  }

  void stackLayoutIsOnlyAProjection() {
    QFETCH(QString, header);
    QFETCH(QString, storage);
    const QString source =
        QStringLiteral("void f() {\n"
                       "  %1 {\n"
                       "    uint8_t gap0[16];\n"
                       "    uint64_t var_m30;\n"
                       "    uint8_t gap18[8];\n"
                       "    uint8_t var_m20[32];\n"
                       "  } %2;\n"
                       "  /* 先 */ use(%2.var_m30, %2.var_m20[3]);\n"
                       "}\n")
            .arg(header, storage);
    const QVariantList rows{
        QVariantMap{{"line", 2}, {"addresses", QVariantList{"0x1234"}}},
        QVariantMap{{"line", 7}, {"addresses", QVariantList{"0x1250"}}}};
    LibraryCodeView view;
    view.reset(source, rows, {}, 0, false, true);
    const QString reading =
        QStringLiteral("void f() {\n"
                       "  uint64_t var_m30;\n"
                       "  uint8_t var_m20[32];\n"
                       "  /* 先 */ use(var_m30, var_m20[3]);\n"
                       "}\n");
    QCOMPARE(view.text(), reading);
    QCOMPARE(view.originalSelection(0, reading.size()), source);
    QCOMPARE(view.mappedLine(2), -1);
    QCOMPARE(view.mappedLine(3), 1);
    QCOMPARE(view.mappedLine(5), 2);
    QCOMPARE(view.mappedLine(7), 3);
    QCOMPARE(view.originalColumn(7, int(reading.lastIndexOf("var_m20") -
                                        reading.indexOf("  /*"))),
             source.lastIndexOf("var_m20") - source.indexOf("  /*"));
    QCOMPARE(view.projectedColumn(7, int(source.lastIndexOf("var_m30") -
                                         source.indexOf("  /*"))),
             reading.lastIndexOf("var_m30") - reading.indexOf("  /*"));
    QCOMPARE(view.mappings().size(), 1);
    QCOMPARE(view.sourceLineAt(reading.indexOf("uint64_t")), 3);
    QCOMPARE(view.sourceLineAt(reading.indexOf("use")), 7);
    for (const auto &word : {"var_m30", "var_m20", "3]"}) {
      const int shown = int(reading.lastIndexOf(word));
      const int original = int(source.lastIndexOf(word));
      QCOMPARE(view.originalPosition(shown), original);
      QCOMPARE(view.projectedPosition(original), shown);
      QCOMPARE(view.originalSelection(shown, shown + qstrlen(word)), word);
    }
    const int prefix = int(source.indexOf(storage + "."));
    QVERIFY(view.hidesStackRange(prefix, prefix + 1));
    QVERIFY(!view.hidesStackRange(source.lastIndexOf("var_m20"),
                                  source.lastIndexOf("var_m20") + 7));
    QCOMPARE(view.originalSelection(reading.indexOf("use("),
                                    reading.lastIndexOf("var_m30")),
             "use(");
    QCOMPARE(view.blocks().size(), 1);
    view.setStackLayoutVisible(true);
    QCOMPARE(view.text(), source);
    QCOMPARE(view.mappings(), rows);
    QCOMPARE(view.blocks().size(), 2);
    view.setRegionFolded(view.blockAt(source.indexOf("var_m30;")), true);
    QVERIFY(!view.text().contains("var_m30;"));
    view.setStackLayoutVisible(false);
    QCOMPARE(view.text(), reading);
    QVERIFY(!view.unfoldSourceLine(3));
    QVERIFY(view.unfoldSourceLine(2));
    QCOMPARE(view.text(), source);
  }

  void rawFrameOffsetsAndOtherNamesSurvive() {
    const QString source = "void f() {\n"
                           "  _Alignas(16) struct {\n"
                           "    uint8_t gap0[8];\n"
                           "    uint64_t value;\n"
                           "    uint8_t gap10_[32];\n"
                           "  } frame0;\n"
                           "  /* frame0.value */ puts(\"frame0.value\");\n"
                           "  auto text = R\"tag(frame0.value)tag\";\n"
                           "  // frame0.value\n"
                           "  use(&frame0.value, (char*)&frame0 + 18);\n"
                           "}\n";
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true);
    QCOMPARE(view.text(), "void f() {\n"
                          "  _Alignas(16) struct {\n"
                          "    uint8_t gap0[8];\n"
                          "    uint64_t value;  uint8_t gap10_[32];\n"
                          "  } frame;\n"
                          "  /* frame0.value */ puts(\"frame0.value\");\n"
                          "  auto text = R\"tag(frame0.value)tag\";\n"
                          "  // frame0.value\n"
                          "  use(&frame.value, (char*)&frame + 18);\n"
                          "}\n");
    QVERIFY(view.isStackStorage(u"frame"));
    QCOMPARE(view.stackUses("value"), std::optional{QVector<int>{9}});
    QVERIFY(!view.stackUses("text"));
    QCOMPARE(view.originalSelection(0, view.text().size()), source);
    QCOMPARE(view.originalPosition(view.text().indexOf("+ 18")),
             source.indexOf("+ 18"));
  }

  void sharedStackKeepsACDeclarationAndQualifiedUses_data() {
    stackLayoutIsOnlyAProjection_data();
  }

  void sharedStackKeepsACDeclarationAndQualifiedUses() {
    QFETCH(QString, header);
    QFETCH(QString, storage);
    // Include a use before the raw access. Whether a qualification is
    // needed is a property of the whole record, not of an individual line.
    const QString source =
        QStringLiteral(
            "#include <stdint.h>\n"
            "uint16_t f(void) {\n"
            "  %1 {\n"
            "    uint16_t var_m158;\n"
            "    uint8_t gap2[14];\n"
            "    uint64_t var_m148;\n"
            "    uint8_t gap18[368];\n"
            "  } %2;\n"
            "  %2.var_m158 = 3;\n"
            "  %2.var_m148 = 4;\n"
            "  const char *p = (const char *)&%2 + 18;\n"
            "  typedef char check_size[sizeof(%2) == 392 ? 1 : -1];\n"
            "  return %2.var_m158 + *p;\n"
            "}\n")
            .arg(header, storage);
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true);
    const auto shown = view.text();
    compileSource(shown, header.startsWith("alignas"));
    QVERIFY(shown.contains(header + " {\n"));
    QVERIFY(shown.contains("  } frame;\n"));
    QVERIFY(shown.contains("  frame.var_m158 = 3;\n"));
    QVERIFY(shown.contains("  frame.var_m148 = 4;\n"));
    QVERIFY(shown.contains("(const char *)&frame + 18;"));
    QVERIFY(shown.contains("  return frame.var_m158 + *p;"));
    // The raw load lands two bytes into the second member only if its
    // original offset (16) is preserved. The tail counts towards sizeof.
    QCOMPARE(shown, QString(source)
                        .replace(storage, "frame")
                        .replace(";\n    uint8_t gap", ";  uint8_t gap"));
    QCOMPARE(view.mappedLine(4), -1);
    QCOMPARE(view.originalPosition(shown.indexOf("gap2")),
             source.indexOf("gap2"));
    QCOMPARE(view.originalSelection(shown.indexOf("gap2"),
                                    shown.indexOf("gap2") + 4),
             "gap2");
    QCOMPARE(view.originalSelection(0, shown.size()), source);
    QCOMPARE(view.originalPosition(shown.lastIndexOf("var_m158")),
             source.lastIndexOf("var_m158"));
    QCOMPARE(view.stackUses("var_m158"), (std::optional{QVector<int>{8, 12}}));
    QCOMPARE(view.blocks().size(), 2);
    view.toggleRegion(view.blockAt(shown.indexOf("gap2")));
    QVERIFY(!view.text().contains("gap2"));
    QVERIFY(view.text().contains("frame.var_m158 = 3;"));
    view.setStackLayoutVisible(true);
    QCOMPARE(view.text(), source);
    view.setStackLayoutVisible(false);
    QCOMPARE(view.text(), shown);
  }

  void containedByteAccessUsesItsActualMember_data() {
    stackLayoutIsOnlyAProjection_data();
  }

  void containedByteAccessUsesItsActualMember() {
    QFETCH(QString, header);
    QFETCH(QString, storage);
    const QString source =
        QStringLiteral("#include <stdint.h>\n"
                       "uint16_t f(uint64_t a) {\n"
                       "  %1 {\n"
                       "    uint16_t var_m158;\n"
                       "    uint8_t gap2[14];\n"
                       "    uint64_t var_m148;\n"
                       "    uint8_t gap18[368];\n"
                       "  } %2;\n"
                       "  uint16_t n;\n"
                       "  %2.var_m148 = a;\n"
                       "  n = *(uint16_t *)((char*)&%2 + 18);\n"
                       "  *(uint16_t *)((char*)&%2 + 22) = n;\n"
                       "  return (uint16_t)(%2.var_m148 >> 48);\n"
                       "}\n")
            .arg(header, storage);
    const QVariantList rows{
        QVariantMap{{"line", 10}, {"addresses", QVariantList{"0x1250"}}}};
    LibraryCodeView view;
    view.reset(source, rows, {}, 0, false, true);
    const auto shown = view.text();
    QVERIFY(!shown.contains("gap"));
    QVERIFY(shown.contains("  n = *(uint16_t *)((char*)&var_m148 + 2);"));
    QVERIFY(shown.contains("  *(uint16_t *)((char*)&var_m148 + 6) = n;"));
    QCOMPARE(view.mappedLine(10), 6);
    QCOMPARE(view.stackUses("var_m148"),
             (std::optional{QVector<int>{9, 10, 11, 12}}));
    QCOMPARE(view.originalSelection(0, shown.size()), source);
    compileSource(shown, header.startsWith("alignas"));
    view.setStackLayoutVisible(true);
    QCOMPARE(view.text(), source);
    view.setStackLayoutVisible(false);
    QCOMPARE(view.text(), shown);
    // A member address can escape even when a different access is proved
    // to be inside it. Keep the storage; show the bounded use by name.
    const auto shared = QString(source).replace(
        "  uint16_t n;",
        "  uint16_t n;\n  (void)(uintptr_t)&" + storage + ".var_m148;");
    view.reset(shared, {}, {}, 0, false, true);
    QVERIFY(view.text().contains("uint64_t var_m148;  uint8_t gap18[368];"));
    QVERIFY(view.text().contains(
        "  n = *(uint16_t *)((char*)&frame.var_m148 + 2);"));
    QCOMPARE(view.originalSelection(0, view.text().size()), shared);
    compileSource(view.text(), header.startsWith("alignas"));

    // Any unaccounted byte access keeps the entire shared object, including
    // earlier uses that could be expressed through a single member.
    for (const QString &other :
         {QString(source).replace(" + 22)", " + 23)"),
          QString(source).replace(" + 22)", " + 8)"),
          QString(source).replace(" + 22)", " + offset)"),
          QString(source).replace("gap2[14]", "gap2[014]"),
          // The writer can omit bytes that the target compiler inserts.
          // Without that ABI, the view cannot count across this boundary.
          QString(source)
              .remove("    uint8_t gap2[14];\n")
              .replace(" + 18)", " + 10)")
              .replace(" + 22)", " + 14)"),
          QString(source).replace("uint64_t var_m148", "Opaque var_m148"),
          QString(source).replace("  return ",
                                  "  consume(&" + storage + ");\n  return ")}) {
      view.reset(other, {}, {}, 0, false, true);
      QCOMPARE(view.text().simplified(),
               QString(other).replace(storage, "frame").simplified());
    }
  }

  void explicitAlignmentMayStandForUnusedPadding_data() {
    stackLayoutIsOnlyAProjection_data();
  }

  void explicitAlignmentMayStandForUnusedPadding() {
    QFETCH(QString, header);
    QFETCH(QString, storage);
    // The address passed out has to stay at +16. The reachable tail at
    // +24 ends on a boundary of the object's own alignment.
    const QString source = QStringLiteral("#include <stdint.h>\n"
                                          "void fill(uint64_t *);\n"
                                          "uint16_t f(uint16_t n) {\n"
                                          "  %1 {\n"
                                          "    uint16_t var_m158;\n"
                                          "    uint8_t gap2[14];\n"
                                          "    uint64_t var_m148;\n"
                                          "    uint8_t var_m140[264];\n"
                                          "  } %2;\n"
                                          "  %2.var_m158 = n;\n"
                                          "  fill(&%2.var_m148);\n"
                                          "  return %2.var_m158;\n"
                                          "}\n")
                               .arg(header, storage);
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true);
    auto expected = QString(source).replace(storage, "frame");
    const auto alignment = header.left(header.indexOf("struct"));
    if (alignment.isEmpty()) {
      expected.replace(";\n    uint8_t gap", ";  uint8_t gap");
    } else {
      expected.remove(alignment).replace("uint8_t gap2[14];\n    ", alignment);
    }
    QCOMPARE(view.text(), expected);
    compileSource(view.text(), header.startsWith("alignas"));
    QCOMPARE(view.originalSelection(0, view.text().size()), source);
    QCOMPARE(view.originalPosition(view.text().indexOf("var_m148")),
             source.indexOf("var_m148"));
    QCOMPARE(view.mappedLine(5), -1);
    QCOMPARE(view.mappedLine(6), 5);
    view.setStackLayoutVisible(true);
    QCOMPARE(view.text(), source);
    view.setStackLayoutVisible(false);
    QCOMPARE(view.text(), expected);

    // Check the projected type after the edit. Adding sizeof to the input
    // would require the reader to preserve the whole record anyway.
    const auto checkSize = [&](unsigned bytes) {
      auto checked = view.text();
      checked.replace(
          "  frame.var_m158 = n;",
          QString("  typedef char size_check[sizeof(frame) == %1 ? 1 : -1];\n"
                  "  frame.var_m158 = n;")
              .arg(bytes));
      QVERIFY(checked.contains("size_check"));
      compileSource(checked, header.startsWith("alignas"));
    };
    checkSize(288);
    // A fixed-width array contributes its full size, but it is not a
    // byte run that can be erased in favour of a shared pointer view.
    const auto typedTail = [](QString unit) {
      return unit.replace("uint8_t var_m140[264]", "uint16_t var_m140[132]")
          .replace("fill(uint64_t *)", "fill(void *)")
          .replace("fill(&", "fill((void *)&");
    };
    view.reset(typedTail(source), {}, {}, 0, false, true);
    QCOMPARE(view.text(), typedTail(expected));
    checkSize(288);

    const auto shorter = QString(source).replace("[264]", "[256]");
    view.reset(shorter, {}, {}, 0, false, true);
    QCOMPARE(view.text(), QString(shorter)
                              .replace(storage, "frame")
                              .replace(";\n    uint8_t gap", ";  uint8_t gap"));
    QCOMPARE(view.originalSelection(0, view.text().size()), shorter);
    QCOMPARE(view.originalPosition(view.text().indexOf("var_m148")),
             shorter.indexOf("var_m148"));
    checkSize(280);

    // Keep the declarations for an observable record or unknown extent.
    for (const auto &other :
         {QString(source).replace("  return ", "  (void)sizeof(" + storage +
                                                   ");\n  return "),
          QString(source).replace("  return ",
                                  "  " + storage + ".gap2[0] = 1;\n  return "),
          QString(source).replace("gap2[14]", "gap2[30]"),
          QString(source).replace("uint8_t var_m140", "Opaque var_m140"),
          QString(source).replace("uint16_t var_m158", "Opaque var_m158")}) {
      view.reset(other, {}, {}, 0, false, true);
      QCOMPARE(view.text().simplified(),
               QString(other).replace(storage, "frame").simplified());
    }
  }

  void memberAddressKeepsBackingBytes_data() {
    stackLayoutIsOnlyAProjection_data();
  }

  void memberAddressKeepsBackingBytes() {
    QFETCH(QString, header);
    QFETCH(QString, storage);
    // Neither the scalar nor the gap alone describes the object whose
    // address is passed. A copy can explicitly cover both of them.
    const QString source =
        QStringLiteral("#include <stdint.h>\n"
                       "void copy_bytes(void *, unsigned);\n"
                       "void consume(uintptr_t);\n"
                       "void f(void) {\n"
                       "  %1 {\n"
                       "    uint64_t var_m38;\n"
                       "    uint8_t gap8[24];\n"
                       "  } %2;\n"
                       "  copy_bytes((void *)&%2.var_m38, 32);\n"
                       "  consume((uintptr_t)(&%2.var_m38));\n"
                       "}\n")
            .arg(header, storage);
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true);
    const auto shown = view.text();
    const bool cpp = header.startsWith("alignas");
    if (header == "struct") {
      // An unaligned byte array would lose the record's natural alignment.
      QCOMPARE(shown.simplified(),
               QString(source).replace(storage, "frame").simplified());
    } else {
      QVERIFY(shown.contains(cpp ? "alignas(16) uint8_t var_m38[32];"
                                 : "_Alignas(16) uint8_t var_m38[32];"));
      QVERIFY(shown.contains("  copy_bytes((void *)&var_m38, 32);"));
      QVERIFY(!shown.contains("gap"));
      QVERIFY(!shown.contains("struct"));
    }
    QCOMPARE(view.originalSelection(0, shown.size()), source);
    compileSource(shown, cpp);
    view.setStackLayoutVisible(true);
    QCOMPARE(view.text(), source);
    view.setStackLayoutVisible(false);
    QCOMPARE(view.text(), shown);

    // An actual scalar use or a pointer of a specific type rules out
    // converting this object to a byte buffer.
    for (const auto &other :
         {QString(source).replace(
              "  copy_bytes", "  " + storage + ".var_m38 = 0;\n  copy_bytes"),
          QString(source)
              .replace("(void *)&", "& /* address */ (")
              .replace(".var_m38, 32", ".var_m38), 32")}) {
      view.reset(other, {}, {}, 0, false, true);
      QCOMPARE(view.text().simplified(),
               QString(other).replace(storage, "frame").simplified());
    }
  }

  void sharedBuffersRetainTheirOffsets_data() {
    stackLayoutIsOnlyAProjection_data();
  }

  void sharedBuffersRetainTheirOffsets() {
    QFETCH(QString, header);
    QFETCH(QString, storage);
    const bool cpp = header.startsWith("alignas");
    const QString source =
        QStringLiteral(
            "#include <stdint.h>\n"
            "void consume(uintptr_t, uintptr_t);\n"
            "void f(void) {\n"
            "  %1 {\n"
            "    uint8_t var_m50;\n"
            "    uint64_t var_m48;\n"
            "    uint8_t gap10[24];\n"
            "    uint64_t var_m28;\n"
            "    uint8_t gap30[32];\n"
            "  } %2;\n"
            "  consume((uintptr_t)(&%2.var_m48), (uintptr_t)&%2.var_m28);\n"
            "}\n")
            .arg(header, storage);
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true);
    const auto shown = view.text();
    if (header == "struct") {
      // No declaration of the C vs C++ spelling of the alignment.
      QCOMPARE(shown.simplified(),
               QString(source).replace(storage, "frame").simplified());
      return;
    }
    // Preserve compiler-inserted padding before the first buffer. Replacing
    // uint64_t with unaligned uint8_t would put it at offset 1, not 8.
    const QString align = cpp ? "alignas(uint64_t)" : "_Alignas(uint64_t)";
    QVERIFY(shown.contains(align + " uint8_t var_m48[32];"));
    QVERIFY(shown.contains(align + " uint8_t var_m28[40];"));
    QVERIFY(!shown.contains("gap"));
    QVERIFY(shown.contains("  } frame;"));
    QVERIFY(shown.contains(
        "consume((uintptr_t)(&frame.var_m48), (uintptr_t)&frame.var_m28);"));
    QCOMPARE(view.originalSelection(0, shown.size()), source);
    QCOMPARE(view.originalPosition(shown.indexOf("var_m48")),
             source.indexOf("var_m48"));
    compileSource(shown, cpp);
    view.setStackLayoutVisible(true);
    QCOMPARE(view.text(), source);
  }

  void sharedIntegerViews_data() {
    QTest::addColumn<QString>("header");
    QTest::addColumn<QString>("storage");
    QTest::addColumn<bool>("narrow");
    QTest::newRow("HighC") << "_Alignas(32) struct frame_7D"
                           << "stack_storage" << false;
    QTest::newRow("LLVM C") << "_Alignas(32) struct" << "frame7" << true;
    QTest::newRow("C++") << "alignas(32) struct frame_7D"
                         << "stack_storage" << false;
  }

  void sharedIntegerViews() {
    QFETCH(QString, header);
    QFETCH(QString, storage);
    QFETCH(bool, narrow);
    // The two writers need not use the same fields. The offsets are
    // deliberately unrelated to the numbers in their identifiers.
    const QString source =
        QStringLiteral("#include <stdint.h>\n"
                       "int fill(uintptr_t);\n"
                       "uint32_t f(uint32_t n) {\n"
                       "  %1 {\n"
                       "    uint32_t var_mF;\n"
                       "    uint8_t gap4[28];\n"
                       "%2"
                       "    uint8_t var_m2[40];\n"
                       "  } @;\n"
                       "  uint32_t t;\n"
                       "  @.var_mF = n;\n"
                       "  t = fill((uintptr_t)(&@.var_42));\n"
                       "%3"
                       "  return t + @.var_mF;\n"
                       "}\n")
            .arg(header,
                 narrow ? "    uint64_t var_42;\n"
                        : "    int32_t var_42;\n    int32_t var_mC;\n",
                 narrow ? "  t = *(uint32_t *)((char*)&@ + 36);\n"
                          "  if (t) t = *(uint32_t *)&@.var_42;\n"
                        : "  if (t) t = @.var_42 < @.var_mC;\n")
            .replace('@', storage);
    const int row = int(source.left(source.indexOf("  t = fill")).count('\n'));
    const QVariantList rows{
        QVariantMap{{"line", row}, {"addresses", QVariantList{"0x94"}}}};
    LibraryCodeView view;
    view.reset(source, rows, {}, 0, false, true);
    const auto shown = view.text();
    QVERIFY2(!shown.contains("struct"), qPrintable(shown));
    QVERIFY(!shown.contains("frame.") && !shown.contains("gap"));
    QVERIFY(shown.contains(header.left(header.indexOf("struct")) +
                           "uint32_t var_mF[20];"));
    QVERIFY(shown.contains("  *var_mF = n;\n"));
    QVERIFY(shown.contains("  t = fill((uintptr_t)(var_42));\n"));
    QVERIFY(shown.contains("  return t + *var_mF;\n"));
    if (narrow) {
      QVERIFY(shown.contains("uint32_t *const var_42 = &var_mF[8];"));
      QVERIFY(shown.contains("  t = var_42[1];\n"));
      QVERIFY(shown.contains("  if (t) t = var_42[0];\n"));
      QCOMPARE(view.stackUses("var_42"),
               (std::optional{QVector<int>{row, row + 1, row + 2}}));
    } else {
      QVERIFY(shown.contains("int32_t *const var_42 = (int32_t *)&var_mF[8];"));
      QVERIFY(shown.contains("int32_t *const var_mC = (int32_t *)&var_mF[9];"));
      QVERIFY(shown.contains("  if (t) t = *var_42 < *var_mC;\n"));
    }
    compileSource(shown, header.startsWith("alignas"));
    const int name = int(source.indexOf("var_42));"));
    const int at = view.projectedPosition(name);
    QCOMPARE(shown.mid(at, 6), "var_42");
    QCOMPARE(view.originalSelection(at, at + 6), "var_42");
    QCOMPARE(view.sourceLineAt(at), row);
    QCOMPARE(view.mappedLine(row), shown.left(at).count('\n'));
    QCOMPARE(view.stackUses("var_m2"), std::optional{QVector<int>{}});
    QCOMPARE(view.originalSelection(0, shown.size()), source);
    QCOMPARE(view.blocks().size(), 1);
    view.setStackLayoutVisible(true);
    QCOMPARE(view.text(), source);
    QCOMPARE(view.mappings(), rows);
    view.setStackLayoutVisible(false);
    QCOMPARE(view.text(), shown);
    QVERIFY(view.unfoldSourceLine(row - 4));
    QCOMPARE(view.text(), source);
  }

  void indexedSuffix_data() { sharedIntegerViews_data(); }

  void indexedSuffix() {
    QFETCH(QString, header);
    QFETCH(QString, storage);
    QFETCH(bool, narrow);
    const QString source =
        QStringLiteral("#include <stdint.h>\n"
                       "void fill(uintptr_t);\n"
                       "uint32_t f(uint32_t n) {\n"
                       "  %1 {\n"
                       "    uint32_t var_9;\n"
                       "    uint8_t gap4[28];\n"
                       "%2"
                       "    uint8_t var_A[24];\n"
                       "  } @;\n"
                       "  uint32_t x;\n"
                       "  @.var_9 = n;\n"
                       "  fill((uintptr_t)&@.var_D);\n"
                       "%3"
                       "  return x + @.var_9;\n"
                       "}\n")
            .arg(header,
                 narrow ? "    uint64_t var_D;\n"
                        : "    int32_t var_D;\n    int32_t var_mB;\n",
                 narrow ? "  x = *(uint32_t *)((char*)&@ + 36);\n"
                          "  x += (uint32_t)(*(uint32_t *)&@.var_D);\n"
                        : "  x = (uint32_t)@.var_mB;\n"
                          "  x += (uint32_t)@.var_D;\n")
            .replace('@', storage);
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true);
    // No body for fill: indexing the suffix is safe, relocating it isn't.
    const auto shared = view.text();
    QVERIFY2(shared.contains("uint32_t *const var_D = &var_9[8];"),
             qPrintable(shared));
    QVERIFY(shared.contains("uint32_t var_9[16];"));
    QVERIFY(shared.contains("  x = var_D[1];\n  x += var_D[0];"));
    QVERIFY(!shared.contains("var_mB"));
    QCOMPARE(view.originalSelection(0, shared.size()), source);
    compileSource(shared, header.startsWith("alignas"));

    const QJsonObject proof{{"bytes", 64}, {"scalar_bytes", 4}, {"offset", 32}};
    const int row = int(source.left(source.indexOf("  x = ")).count('\n'));
    const QVariantList rows{
        QVariantMap{{"line", row}, {"addresses", QVariantList{"0x90"}}}};
    view.reset(source, rows, {}, 0, false, true, proof);
    const QString shown = view.text();
    QVERIFY2(shown.contains("  uint32_t var_9;\n  " +
                            header.left(header.indexOf("struct")) +
                            "uint32_t var_D[8];\n  uint32_t x;"),
             qPrintable(shown));
    QVERIFY(shown.contains("  var_9 = n;\n  fill((uintptr_t)var_D);"));
    QVERIFY(shown.contains("  x = var_D[1];\n  x += var_D[0];"));
    QVERIFY(shown.contains("  return x + var_9;"));
    QVERIFY(!shown.contains("var_mB") && !shown.contains("*const"));
    compileSource(shown, header.startsWith("alignas"));
    const int at = int(shown.indexOf("var_D[1]"));
    QCOMPARE(view.originalSelection(at, at + 8),
             narrow ? "*(uint32_t *)((char*)&frame7 + 36)" : "var_mB");
    QCOMPARE(view.sourceLineAt(at + 6), row);
    QCOMPARE(view.projectedPosition(view.originalPosition(at + 6)), at);
    QCOMPARE(view.mappedLine(row), shown.left(at).count('\n'));
    QCOMPARE(view.stackUses("var_D"),
             (std::optional{QVector<int>{row - 1, row, row + 1}}));
    QCOMPARE(view.originalSelection(0, shown.size()), source);
    view.setStackLayoutVisible(true);
    QCOMPARE(view.text(), source);
    QCOMPARE(view.mappings(), rows);
    if (!narrow)
      QCOMPARE(view.stackUses("var_D"),
               (std::optional{QVector<int>{row - 1, row + 1}}));
    view.setStackLayoutVisible(false);
    QCOMPARE(view.text(), shown);
    // An older page can prove separation without saying how the borrower
    // accesses the buffer. Only a stronger proof can relax its alignment.
    auto aligned = proof;
    const QString prefix = header.left(header.indexOf("struct"));
    for (const int bytes : {1, 2, 4, 8, 16, 32}) {
      aligned["alignment"] = bytes;
      view.reset(source, rows, {}, 0, false, true, aligned);
      QString expected = shown;
      QString reduced;
      if (bytes > 4)
        reduced = QString(prefix).replace("32", QString::number(bytes));
      expected.replace(prefix, reduced);
      QCOMPARE(view.text(), expected);
      compileSource(expected, header.startsWith("alignas"));
      QCOMPARE(view.originalSelection(0, expected.size()), source);
      QCOMPARE(view.sourceLineAt(int(expected.indexOf("var_D[1]"))), row);
      view.setStackLayoutVisible(true);
      QCOMPARE(view.text(), source);
      QCOMPARE(view.mappings(), rows);
      view.setStackLayoutVisible(false);
      QCOMPARE(view.text(), expected);
    }
    for (const QJsonValue bad : QJsonArray{0, -2, 3, 64, 1.5, "4", true, {}}) {
      aligned["alignment"] = bad;
      view.reset(source, {}, {}, 0, false, true, aligned);
      QCOMPARE(view.text(), shown);
    }
    for (const auto &key : proof.keys()) {
      auto stale = proof;
      stale["alignment"] = 1;
      stale[key] = proof[key].toInt() + 1;
      view.reset(source, {}, {}, 0, false, true, stale);
      QCOMPARE(view.text(), shared);
    }
    // Matching sizes are not enough to transfer the alignment.
    view.reset(QString(source).replace("(32) struct", "(64) struct"), {}, {}, 0,
               false, true, proof);
    QCOMPARE(view.text(), QString(shared).replace("(32) ", "(64) "));
    // A later signed use or another address invalidates indexing too.
    if (!narrow) {
      const auto adjacent = QString(source).replace(
          "return x", "return(uint32_t)" + storage + ".var_mB");
      view.reset(adjacent, {}, {}, 0, false, true, proof);
      QVERIFY(view.text().contains("return(uint32_t)var_D[1] + var_9;"));
      compileSource(view.text(), header.startsWith("alignas"));
      for (const auto &extra :
           {"x = @.var_mB < 0;", "fill((uintptr_t)&@.var_mB);",
            "fill((uintptr_t)&@.var_9);"}) {
        const auto other = QString(source).replace(
            "  return",
            "  " + QString(extra).replace('@', storage) + "\n  return");
        view.reset(other, {}, {}, 0, false, true, proof);
        QVERIFY(view.text().contains("int32_t *const var_mB"));
        QVERIFY(view.text().contains("x = (uint32_t)*var_mB;"));
        compileSource(view.text(), header.startsWith("alignas"));
      }
    }
  }

  void sharedViewsRequireEveryAccessAndTheWholeExtent() {
    const QString source = "#include <stdint.h>\n"
                           "void fill(uintptr_t);\n"
                           "uint16_t f(uint16_t n) {\n"
                           "  _Alignas(16) struct {\n"
                           "    uint16_t var_9;\n"
                           "    uint8_t gap2[6];\n"
                           "    uint64_t var_mA;\n"
                           "    uint8_t var_2[24];\n"
                           "  } frame2;\n"
                           "  frame2.var_9 = n;\n"
                           "  fill((uintptr_t)(&frame2.var_mA));\n"
                           "  *(uint16_t *)((char*)&frame2 + 14) = n;\n"
                           "  return frame2.var_9;\n"
                           "}\n";
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true);
    QVERIFY(view.text().contains("_Alignas(16) uint16_t var_9[20];"));
    QVERIFY(view.text().contains("uint16_t *const var_mA = &var_9[4];"));
    QVERIFY(view.text().contains("  var_mA[3] = n;"));
    compileSource(view.text(), false);
    // A single late incompatible use rules out the entire array view.
    for (const auto &other :
         {QString(source).replace(" + 14", " + 15"),
          QString(source).replace(" + 14", " + n"),
          QString(source).replace(" + 14", " + 16"),
          QString(source).replace(" + 14", " + 6"),
          QString(source).replace("uint16_t *)", "int16_t *)"),
          QString(source).replace("var_mA));", "var_mA + 1));"),
          QString(source).replace("var_2[24]", "var_2[23]"),
          QString(source).replace("var_2[24]", "var_2[024]"),
          QString(source).replace("var_2", "named_tail"),
          QString(source).remove("    uint8_t gap2[6];\n"),
          QString(source).remove("_Alignas(16) "),
          QString(source)
              .replace("  _Alignas", "  goto L;\n  _Alignas")
              .replace("  fill(", "L:\n  fill("),
          QString(source).replace("return frame2.var_9;",
                                  "return frame2.var_9++;"),
          QString(source).replace("  return ",
                                  "  frame2.var_mA = n;\n  return "),
          QString(source).replace("  return ",
                                  "  frame2.var_2[2] = n;\n  return "),
          QString(source).replace("  return ",
                                  "  (void)&frame2.var_mA;\n  return "),
          QString(source).replace("  return ",
                                  "  (void)sizeof(frame2);\n  return "),
          QString(source).replace("  return ",
                                  "  (void)__builtin_object_size((void "
                                  "*)&frame2.var_9, 1);\n  return ")}) {
      view.reset(other, {}, {}, 0, false, true);
      QVERIFY2(view.text().contains("struct {"), qPrintable(other));
      QVERIFY(view.text().contains("frame.var_9 = n;"));
      QCOMPARE(view.originalSelection(0, view.text().size()), other);
    }
  }

  void aNamedReachableTailIsNotPadding_data() {
    stackLayoutIsOnlyAProjection_data();
  }

  void aNamedReachableTailIsNotPadding() {
    QFETCH(QString, header);
    QFETCH(QString, storage);
    // Both C writers can place a reachable run after the first typed
    // member and independent locals outside the record. Even without a
    // reference by name, that run is not a gap or part of the first type.
    const QString source =
        QStringLiteral("#include <stdint.h>\n"
                       "void consume(uintptr_t);\n"
                       "void f(void) {\n"
                       "  %1 {\n"
                       "    uint64_t var_m38;\n"
                       "    uint8_t var_m30[24];\n"
                       "  } %2;\n"
                       "  uint16_t var_m10 = 1;\n"
                       "  consume((uintptr_t)(&%2.var_m38));\n"
                       "}\n")
            .arg(header, storage);
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true);
    QCOMPARE(view.text(), QString(source).replace(storage, "frame"));
    QCOMPARE(view.stackUses("var_m30"), std::optional{QVector<int>{}});
    QVERIFY(!view.stackUses("var_m10"));
    compileSource(view.text(), header.startsWith("alignas"));
    view.setStackLayoutVisible(true);
    QCOMPARE(view.text(), source);
  }

  void namedByteRunCanHaveItsOwnAddressView() {
    const QString source = "#include <stdint.h>\n"
                           "void move_data(void *, const void *);\n"
                           "int32_t f(int32_t n) {\n"
                           "  _Alignas(32) struct frame_A {\n"
                           "    int32_t var_A;\n"
                           "    uint8_t var_E[20];\n"
                           "  } stack_storage;\n"
                           "  stack_storage.var_A = n;\n"
                           "  move_data((void *)&stack_storage.var_E, "
                           "(const void *)&stack_storage.var_A);\n"
                           "  return stack_storage.var_A;\n"
                           "}\n";
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true);
    const auto shown = view.text();
    QVERIFY(shown.contains("_Alignas(32) int32_t var_A[6];"));
    QVERIFY(shown.contains("uint8_t *const var_E = (uint8_t *)&var_A[1];"));
    QVERIFY(shown.contains("move_data((void *)var_E, (const void *)var_A);"));
    QCOMPARE(view.originalSelection(0, shown.size()), source);
    QCOMPARE(view.originalPosition(shown.indexOf("var_E")),
             source.indexOf("var_E"));
    QCOMPARE(view.stackUses("var_E"), std::optional{QVector<int>{8}});
    compileSource(shown, false);
    for (const auto &other :
         {QString(source).replace("var_E,", "var_E[1],"),
          QString(source).replace("&stack_storage.var_E",
                                  "stack_storage.var_E"),
          QString(source).replace("var_E[20]", "var_E[4][5]"),
          QString(source).replace(
              "  return ", "  stack_storage.var_E[0] = 1;\n  return ")}) {
      view.reset(other, {}, {}, 0, false, true);
      QVERIFY(view.text().contains("uint8_t var_E["));
      QVERIFY(view.text().contains("  } frame;"));
    }
  }

  void memberPointerCanReachItsNeighbours_data() {
    stackLayoutIsOnlyAProjection_data();
  }

  void memberPointerCanReachItsNeighbours() {
    QFETCH(QString, header);
    QFETCH(QString, storage);
    const QString source = QStringLiteral("#include <stdint.h>\n"
                                          "void fill(uint16_t *);\n"
                                          "uint16_t f(void) {\n"
                                          "  %1 {\n"
                                          "    uint16_t var_m148;\n"
                                          "    uint16_t var_m146;\n"
                                          "    uint8_t gap4[28];\n"
                                          "  } %2;\n"
                                          "  fill(&%2.var_m148);\n"
                                          "  return %2.var_m146;\n"
                                          "}\n")
                               .arg(header, storage);
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true);
    const auto expected =
        QString(source)
            .replace(storage, "frame")
            .replace(";\n    uint16_t var_m146;", ", var_m146;");
    QCOMPARE(view.text().simplified(), expected.simplified());
    QCOMPARE(view.originalSelection(0, view.text().size()), source);
    compileSource(view.text(), header.startsWith("alignas"));
    const auto decay = QString(source)
                           .replace("var_m148;", "var_m148[2];")
                           .replace("fill(&", "fill(");
    view.reset(decay, {}, {}, 0, false, true);
    QCOMPARE(view.text().simplified(),
             QString(decay).replace(storage, "frame").simplified());
    const auto subarray = QString(decay)
                              .replace("var_m148[2];", "var_m148[2][2];")
                              .replace(".var_m148);", ".var_m148[0]);");
    view.reset(subarray, {}, {}, 0, false, true);
    QCOMPARE(view.text().simplified(),
             QString(subarray).replace(storage, "frame").simplified());
  }

  void onlyCompleteUnambiguousFramesAreProjected() {
    const QString source = "void f() {\n"
                           "  _Alignas(16) struct frame_AB {\n"
                           "    uint8_t gap0[8];\n"
                           "    uint64_t var_m10;\n"
                           "  } stack_storage;\n"
                           "  use(stack_storage.var_m10);\n"
                           "}\n";
    LibraryCodeView view;
    for (const QString &other :
         {source.left(source.size() - 2),
          QString(source).replace("frame_AB", "object"),
          QString(source).replace("} stack_storage;", "} local;"),
          QString(source).replace(".var_m10", ".missing"),
          QString(source).replace("void f()", "void f(int var_m10)"),
          QString(source).replace("void f()", "void f(\n  int var_m10\n)"),
          QString(source).replace("  use(", "  struct frame_AB copy;\n  use("),
          QString(source).replace("  use(", "  int var_m10;\n  use("),
          QString(source).replace("uint64_t var_m10;", "    broken;"),
          QString(source).replace("uint64_t var_m10;", "broken;")}) {
      view.reset(other, {}, {}, 0, false, true);
      QCOMPARE(view.text(), other);
      QVERIFY(!view.compactStack());
    }
    view.reset(source, {}, {});
    QCOMPARE(view.text(), source);
    const QString unrelated = "void g() {\n"
                              "  struct {\n"
                              "    int width;\n"
                              "    int height;\n"
                              "  } frame0;\n"
                              "  consume(frame0.width);\n"
                              "}\n";
    view.reset(unrelated, {}, {}, 0, false, true);
    QCOMPARE(view.text(), unrelated);
    // A name confined to a type in the prelude is not a local collision.
    const QString prelude = "struct Other {\n  int var_m10;\n};\n";
    view.reset(prelude + source, {}, {}, 0, false, true);
    QVERIFY(view.text().startsWith(prelude));
    QVERIFY(view.text().contains("use(var_m10);"));
    // An explicitly read byte array is not dead padding.
    view.reset(QString(source).replace(".var_m10", ".gap0[3]"), {}, {}, 0,
               false, true);
    QVERIFY(view.text().contains("uint8_t gap0[8];"));
    QVERIFY(view.text().contains("use(gap0[3]);"));
  }

  void anonymousLayoutsRequireGeneratedMembers() {
    // The alignment and a numbered variable don't by themselves identify
    // a generated stack. Conversely a named slot can have natural alignment.
    const QString user = "void f() {\n"
                         "  alignas(16) struct {\n"
                         "    uint64_t width;\n"
                         "    uint64_t height;\n"
                         "  } frame0;\n"
                         "  use(frame0.width);\n"
                         "}\n";
    const QString named = "void f() {\n"
                          "  struct {\n"
                          "    uint8_t gap0[8];\n"
                          "    uint64_t result;\n"
                          "  } frame1;\n"
                          "  use(frame1.result);\n"
                          "}\n";
    LibraryCodeView view;
    view.reset(user, {}, {}, 0, false, true);
    QCOMPARE(view.text(), user);
    view.reset(named, {}, {}, 0, false, true);
    QCOMPARE(view.text(),
             "void f() {\n  uint64_t result;\n  use(result);\n}\n");
    view.setStackLayoutVisible(true);
    QCOMPARE(view.text(), named);
  }

  void compactStackComposesWithAssemblyAndParentFolds() {
    const QString intel = "__asm { mov ax, ds }";
    const QString att = "__asm__(\"movw %ds, %ax\")";
    const QString source = "void f() {\n"
                           "  _Alignas(16) struct frame_1 {\n"
                           "    uint32_t var_m4;\n"
                           "  } stack_storage;\n"
                           "  use(stack_storage.var_m4);\n"
                           "  " +
                           intel + ";\n}\n";
    const QVariantMap asmRow{
        {"line", 5},
        {"x86_asm",
         QVariantMap{{"source", intel}, {"intel", intel}, {"att", att}}}};
    LibraryCodeView view;
    view.reset(source, {asmRow}, {}, 0, false, true);
    view.setAssemblyATT(true);
    const QString reading = view.text();
    QVERIFY(reading.contains("use(var_m4);"));
    QVERIFY(reading.contains(att));
    QCOMPARE(view.assemblySource(reading.indexOf(att)).toString(), intel);
    QVERIFY(view.assemblySource(reading.indexOf("var_m4")).isEmpty());
    const auto parent = view.blockAt(reading.indexOf("use"));
    view.toggleRegion(parent);
    QVERIFY(!view.text().contains("var_m4"));
    view.setStackLayoutVisible(true);
    QVERIFY(view.isFolded(parent));
    view.setStackLayoutVisible(false);
    view.toggleRegion(parent);
    QCOMPARE(view.text(), reading);
    QCOMPARE(view.originalSelection(0, reading.size()), source);
  }

  void byteOnlyStorageKeepsItsExtentAndEveryAccess() {
    for (const auto &storage : {"stack_storage", "frame0"}) {
      const QString source = QStringLiteral("void f() {\n"
                                            "  _Alignas(16) uint8_t %1[96];\n"
                                            "  use(%1 + 32, %1[17]);\n"
                                            "}\n")
                                 .arg(storage);
      LibraryCodeView view;
      view.reset(source, {}, {}, 0, false, true);
      QCOMPARE(view.text(), QString(source).replace(storage, "frame"));
      QCOMPARE(view.originalSelection(0, view.text().size()), source);
      view.setStackLayoutVisible(true);
      QCOMPARE(view.text(), source);
      const auto taken = QString(source).replace("f()", "f(\n  int frame\n)");
      view.setStackLayoutVisible(false);
      view.reset(taken, {}, {}, 0, false, true);
      QCOMPARE(view.text(), taken);
    }
  }

  void intrinsicZerosNeedTheirExactOriginalStatement() {
    const QString source = QString::fromUtf8(R"(// 旧布局
#include <stdint.h>
#include <string.h>
void observe(void *);
void f(void) {
    _Alignas(16) struct {
        uint32_t var_m90;
        uint32_t var_m8C;
        uint64_t var_m88;
    } frame3;
    memset(&frame3.var_m90, 0, 0x10);
    observe(&frame3.var_m90);
}
)");
    const auto bytes = source.toUtf8();
    const int begin = int(bytes.indexOf("memset("));
    const int end = int(bytes.indexOf(';', begin)) + 1;
    const int row = int(bytes.left(begin).count('\n'));
    const QVariantList rows{QVariantMap{{"line", row}, {"address", "0xabc"}}};
    QJsonObject zero{
        {"begin", begin}, {"end", end}, {"offset", 0}, {"bytes", 16}};
    QJsonObject facts{
        {"bytes", 16}, {"objects", QJsonArray{}}, {"zeros", QJsonArray{zero}}};
    LibraryCodeView view;
    view.reset(source, rows, {}, 0, false, true, {}, {}, facts);
    const auto shown = view.text();
    QVERIFY2(shown.contains("frame.var_m90 = 0;\n    frame.var_m8C = 0;\n"
                            "    frame.var_m88 = 0;"),
             qPrintable(shown));
    QVERIFY(shown.contains("observe(&frame.var_m90);"));
    QCOMPARE(view.stackUses("var_m88"), (std::optional{QVector<int>{row}}));
    QCOMPARE(view.sourceLineAt(int(shown.indexOf("frame.var_m8C"))), row);
    const auto mappings = view.mappings();
    QCOMPARE(mappings.size(), 3);
    for (int i = 0; i < mappings.size(); ++i) {
      QCOMPARE(mappings[i].toMap()["line"].toInt(), view.mappedLine(row) + i);
      QCOMPARE(mappings[i].toMap()["address"].toString(), "0xabc");
    }
    QCOMPARE(view.originalSelection(0, shown.size()), source);
    compileSource(shown, false);
    view.setStackLayoutVisible(true);
    QCOMPARE(view.text(), source);
    QCOMPARE(view.mappings(), rows);
    view.setStackLayoutVisible(false);
    QCOMPARE(view.text(), shown);
    for (const auto key : {"begin", "end", "offset", "bytes"}) {
      auto bad = zero;
      bad[key] = bad.value(key).toInt() + 1;
      facts["zeros"] = QJsonArray{bad};
      view.reset(source, rows, {}, 0, false, true, {}, {}, facts);
      QVERIFY(!view.text().contains("var_m8C = 0;"));
    }
    view.reset(source, rows, {}, 0, false, true);
    QVERIFY(view.text().contains("memset(&frame.var_m90, 0, 0x10);"));
  }

  void nestedZeroNeedsTheMatchingCompletePointerRun() {
    const QString source = QString::fromUtf8(R"(// 共享记录
#include <stdint.h>
#include <string.h>
typedef struct Pair Pair;
struct Pair { uint64_t tag; void *input, *output; };
void observe(void *);
void f(void) {
    _Alignas(16) struct {
        uint64_t var_m38;
        Pair var_m30;
    } frame7;
    memset(&frame7.var_m30.input, 0, 16);
    observe(&frame7.var_m38);
    observe((uint8_t *)&frame7 + 4);
}
)");
    const auto bytes = source.toUtf8();
    const int begin = int(bytes.indexOf("memset("));
    const int end = int(bytes.indexOf(';', begin)) + 1;
    const int row = int(bytes.left(begin).count('\n'));
    const QVariantList rows{QVariantMap{{"line", row}, {"address", "0x123"}}};
    const QJsonObject zero{{"begin", begin},
                           {"end", end},
                           {"offset", 16},
                           {"bytes", 16},
                           {"slot", "var_m30"},
                           {"record", "Pair"},
                           {"pointers", QJsonArray{"input", "output"}}};
    LibraryCodeView view;
    const auto reset = [&](const QJsonObject &fill) {
      const QJsonObject facts{{"bytes", 32},
                              {"objects", QJsonArray{}},
                              {"zeros", QJsonArray{fill}}};
      view.reset(source, rows, {}, 0, false, true, {}, {}, facts);
    };
    reset(zero);
    const auto shown = view.text();
    QVERIFY2(shown.contains("frame.var_m30.input = 0;\n"
                            "    frame.var_m30.output = 0;"),
             qPrintable(shown));
    QVERIFY(shown.contains("} frame;"));
    QCOMPARE(view.sourceLineAt(int(shown.indexOf("frame.var_m30.output"))),
             row);
    QCOMPARE(view.mappings().size(), 2);
    QCOMPARE(view.originalSelection(0, shown.size()), source);
    compileSource(shown, false);
    view.setStackLayoutVisible(true);
    QCOMPARE(view.text(), source);
    view.setStackLayoutVisible(false);
    for (const auto &key : zero.keys()) {
      auto bad = zero;
      bad.remove(key);
      reset(bad);
      QVERIFY(view.text().contains("memset("));
    }
    for (const auto &names :
         {QJsonArray{"input"}, QJsonArray{"output", "input"},
          QJsonArray{"input", "input"}, QJsonArray{"input", "out[1]"}}) {
      auto bad = zero;
      bad["pointers"] = names;
      reset(bad);
      QVERIFY(view.text().contains("memset("));
    }
  }

  void borrowedObjectsKeepOnlyTheUnboundedWideTail() {
    const QString source = R"(#include <stddef.h>
#include <stdint.h>
typedef struct _UNICODE_STRING _UNICODE_STRING;
struct _UNICODE_STRING {
    uint16_t Length, MaximumLength;
    uint16_t *Buffer;
};
void RtlInitUnicodeString(struct _UNICODE_STRING *, const void *);
void *IoCreateSynchronizationEvent(struct _UNICODE_STRING *, void **);
int _snwprintf(wchar_t *, size_t, const wchar_t *, ...);
void f(void* arg0) {
    _Alignas(16) struct frame_71 {
        uint64_t var_m48;
        _UNICODE_STRING var_m40;
        uint8_t var_m30[16];
        uint8_t var_m20[32];
    } stack_storage;
    stack_storage.var_m48 = 0;
    _snwprintf((wchar_t *)&stack_storage.var_m30, 8, L"%d", *(int32_t *)(arg0 + 0x4));
    RtlInitUnicodeString((struct _UNICODE_STRING *)&stack_storage.var_m40, (const uint16_t *)&stack_storage.var_m30);
    IoCreateSynchronizationEvent((struct _UNICODE_STRING *)&stack_storage.var_m40, (void **)&stack_storage.var_m48);
    _snwprintf((wchar_t *)&stack_storage.var_m20, 16, L"%d", 3);
}
)";
    const auto part = [](int offset, const char *kind) {
      return QJsonObject{{"offset", offset}, {"kind", kind}};
    };
    QJsonArray parts{part(0, "handle"), part(8, "unicode"), part(24, "wide"),
                     part(40, "wide_view")};
    QJsonObject facts{
        {"bytes", 72}, {"objects", parts}, {"zeros", QJsonArray{}}};
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true, {}, {}, facts);
    const auto text = view.text();
    QVERIFY2(text.contains("void *var_m48;\n    _UNICODE_STRING var_m40;\n"
                           "    wchar_t var_m30[24];\n"
                           "    wchar_t *const var_m20 = &var_m30[8];"),
             qPrintable(text));
    QVERIFY(text.contains("*(int32_t *)((uint8_t *)arg0 + 0x4)"));
    QVERIFY(text.contains("RtlInitUnicodeString(&var_m40, var_m30);"));
    QVERIFY(text.contains("IoCreateSynchronizationEvent(&var_m40, &var_m48);"));
    QVERIFY(!text.contains("_Alignas") && !text.contains("stack_storage"));
    const int use = int(text.indexOf("var_m20, 16"));
    QCOMPARE(view.originalSelection(use, use + 7), "var_m20");
    QCOMPARE(view.originalSelection(0, text.size()), source);
    view.setStackLayoutVisible(true);
    QCOMPARE(view.text(), source);
    view.setStackLayoutVisible(false);
    QCOMPARE(view.text(), text);
    compileSource(text, false);
    parts[3] = part(40, "wide");
    facts["objects"] = parts;
    view.reset(source, {}, {}, 0, false, true, {}, {}, facts);
    QVERIFY(
        view.text().contains("wchar_t var_m30[8];\n    wchar_t var_m20[16];"));
    parts[3] = part(38, "wide");
    facts["objects"] = parts;
    view.reset(source, {}, {}, 0, false, true, {}, {}, facts);
    QVERIFY(view.text().contains("} frame;"));
  }

  void verifiedDescriptorConsumersAndPointerOutputs() {
    const QString source = R"(#include <stddef.h>
#include <stdint.h>
typedef struct _UNICODE_STRING _UNICODE_STRING;
struct _UNICODE_STRING { uint64_t a, b; };
typedef struct _DEVICE_OBJECT _DEVICE_OBJECT;
int _snwprintf(wchar_t *, size_t, const wchar_t *, ...);
void RtlInitUnicodeString(struct _UNICODE_STRING *, const void *);
int IoCreateDevice(void *, unsigned, struct _UNICODE_STRING *, unsigned, unsigned, unsigned, struct _DEVICE_OBJECT **);
int IoCreateSymbolicLink(struct _UNICODE_STRING *, struct _UNICODE_STRING *);
int IoDeleteSymbolicLink(struct _UNICODE_STRING *);
void f(uint64_t n) {
    _Alignas(16) struct {
        _DEVICE_OBJECT* var_m78;
        _UNICODE_STRING var_m70;
        _UNICODE_STRING var_m60;
        uint64_t var_m50;
        uint8_t var_m48[56];
    } frame1;
    _snwprintf((wchar_t *)(uintptr_t)(&frame1.var_m50), 16, L"%d", n);
    RtlInitUnicodeString((struct _UNICODE_STRING *)&frame1.var_m70, (const uint16_t *)&frame1.var_m50);
    IoCreateDevice(0, (unsigned)(1), (struct _UNICODE_STRING *)&frame1.var_m70, 0, 0, 0, (struct _DEVICE_OBJECT **)&frame1.var_m78);
    RtlInitUnicodeString((struct _UNICODE_STRING *)&frame1.var_m60, (const uint16_t *)&frame1.var_m50);
    IoCreateSymbolicLink((struct _UNICODE_STRING *)&frame1.var_m60, (struct _UNICODE_STRING *)&frame1.var_m70);
    IoDeleteSymbolicLink((struct _UNICODE_STRING *)(uintptr_t)(&frame1.var_m60));
}
)";
    const auto part = [](int offset, const char *kind) {
      return QJsonObject{{"offset", offset}, {"kind", kind}};
    };
    const QJsonArray parts{part(0, "pointer_output"), part(8, "unicode"),
                           part(24, "unicode"), part(40, "wide")};
    const QJsonObject facts{
        {"bytes", 104}, {"objects", parts}, {"zeros", QJsonArray{}}};
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true, {}, {}, facts);
    const auto text = view.text();
    QVERIFY2(text.contains("_DEVICE_OBJECT* var_m78;"), qPrintable(text));
    QVERIFY2(text.contains("wchar_t var_m50[32];"), qPrintable(text));
    QVERIFY(text.contains("L\"%d\", (int32_t)n);"));
    QVERIFY(text.contains("IoCreateSymbolicLink(&var_m60, &var_m70);"));
    QVERIFY(text.contains("IoDeleteSymbolicLink(&var_m60);"));
    QVERIFY(!text.contains("_Alignas") && !text.contains("frame"));
    QCOMPARE(view.originalSelection(0, text.size()), source);
    compileSource(text, false);
    // A named signed int already has the type consumed by %d.
    auto promoted = source;
    promoted.replace("uint64_t n", "int32_t n");
    view.reset(promoted, {}, {}, 0, false, true, {}, {}, facts);
    QVERIFY2(view.text().contains("L\"%d\", n);"), qPrintable(view.text()));
    QVERIFY(view.text().contains("_snwprintf(var_m50, "));
    // The proof is relative to the original record even if the first
    // addressed object is preceded by unused padding.
    auto padded = source;
    padded.insert(padded.indexOf("        _DEVICE_OBJECT*"),
                  "        uint8_t gap0[16];\n");
    const QJsonArray shifted{part(16, "pointer_output"), part(24, "unicode"),
                             part(40, "unicode"), part(56, "wide")};
    const QJsonObject prefix{
        {"bytes", 120}, {"objects", shifted}, {"zeros", QJsonArray{}}};
    view.reset(padded, {}, {}, 0, false, true, {}, {}, prefix);
    QCOMPARE(view.text(), text);
    QCOMPARE(view.originalSelection(0, text.size()), padded);
    for (const auto &replacement : {"gap0[8]", "var_m88[16]"}) {
      auto other = padded;
      other.replace("gap0[16]", replacement);
      view.reset(other, {}, {}, 0, false, true, {}, {}, prefix);
      QVERIFY(view.text().contains("} frame;"));
    }
    padded.insert(padded.lastIndexOf('}'), "    frame1.gap0[1] = 7;\n");
    view.reset(padded, {}, {}, 0, false, true, {}, {}, prefix);
    QVERIFY(view.text().contains("} frame;"));
    auto qualified = source;
    qualified.replace("_DEVICE_OBJECT* var_m78;",
                      "_DEVICE_OBJECT* const var_m78;");
    view.reset(qualified, {}, {}, 0, false, true, {}, {}, facts);
    QVERIFY(view.text().contains("} frame;"));
    for (const auto &change : {"IoDeleteSymbolicLink(", "IoCreateDevice(",
                               "IoCreateSymbolicLink("}) {
      auto other = source;
      other.replace(change, "unknown(");
      view.reset(other, {}, {}, 0, false, true, {}, {}, facts);
      QVERIFY2(view.text().contains("} frame;"), qPrintable(view.text()));
    }
  }

  void distinctNarrowAndFullOutputsKeepOnlyTheAccessedTypes() {
    const QString source = R"(#include <stdint.h>
void HalGetInterruptVector(int, int, int, int, uintptr_t, uintptr_t);
uint64_t f(void) {
    _Alignas(16) struct {
        uint64_t var_m38;
        uint64_t var_m30;
    } frame2;
    uint8_t a;
    uint64_t b;
    HalGetInterruptVector(1, 0, 2, 3, (uint64_t)(uintptr_t)(&frame2.var_m38), (uint64_t)(uintptr_t)(&frame2.var_m30));
    a = *(uint8_t *)&frame2.var_m38;
    b = frame2.var_m30;
    return a + b;
}
)";
    QJsonArray objects{QJsonObject{{"offset", 0}, {"kind", "byte_output"}},
                       QJsonObject{{"offset", 8}, {"kind", "word"}}};
    const QJsonObject facts{
        {"bytes", 16}, {"objects", objects}, {"zeros", QJsonArray{}}};
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true, {}, {}, facts);
    const auto text = view.text();
    QVERIFY2(text.contains("uint8_t var_m38;"), qPrintable(text));
    QVERIFY(text.contains("uint64_t var_m30;"));
    QVERIFY(text.contains("a = var_m38;"));
    QVERIFY(!text.contains("_Alignas") && !text.contains("frame"));
    QCOMPARE(view.originalSelection(0, text.size()), source);
    compileSource(text, false);
    for (const auto &bad : {"var_m38", "*(uint32_t *)&frame2.var_m38",
                            "*(uint8_t *)(&frame2.var_m38 + 1)"}) {
      auto other = source;
      other.replace("*(uint8_t *)&frame2.var_m38", bad);
      view.reset(other, {}, {}, 0, false, true, {}, {}, facts);
      QVERIFY(!view.text().contains("uint8_t var_m38;"));
    }
  }

  void guardedSizeReusesOnlyTheDeadCarrier() {
    // The 64-bit object is not the first one. Keep the source byte and
    // UTF-16 maps separate, including the omitted redundant assignment.
    const QString high = QString::fromUtf8(R"(#include <stdint.h>
typedef union _LARGE_INTEGER _LARGE_INTEGER;
union _LARGE_INTEGER {
    int64_t QuadPart;
    struct { uint32_t LowPart; int32_t HighPart; };
};
void HalTranslateBusAddress(int, int, int, unsigned long *, _LARGE_INTEGER *);
void ZwMapViewOfSection(int, int, void **, int, int, _LARGE_INTEGER *, uint64_t *, int, int, int);
void local(uint32_t *data, uint64_t difference) {
    /* 🧭 两个生命期 */
    _Alignas(16) struct frame_A {
        uint64_t var_m68;
        uint64_t var_m60;
        uint32_t var_m58;
        int32_t var_m54;
        uint64_t var_m50;
        uint32_t var_m40;
        uint8_t gap4[4];
        uint64_t var_m38;
        uint8_t var_m48[8];
    } stack_storage;
    int64_t saved;
    saved = *(uint32_t *)data;
    stack_storage.var_m40 = saved;
    stack_storage.var_m54 = saved;
    stack_storage.var_m58 = *(int32_t *)data;
    difference += (uint64_t)((uint32_t)(stack_storage.var_m58));
    difference += (uint32_t)(stack_storage.var_m58);
    difference += (uint64_t)((uint32_t)(stack_storage.var_m58 + 1));
    difference += (uint64_t)((uint32_t)(stack_storage.var_m58) + 1);
    HalTranslateBusAddress(1, 2, 3, (unsigned long *)&stack_storage.var_m54, (_LARGE_INTEGER*)&stack_storage.var_m68);
    HalTranslateBusAddress(1, 2, 4, (unsigned long *)&stack_storage.var_m40, (_LARGE_INTEGER*)&stack_storage.var_m38);
    stack_storage.var_m58 = difference;
    if (stack_storage.var_m54 == 0) {
        stack_storage.var_m60 = 0;
        stack_storage.var_m50 = stack_storage.var_m68;
        ZwMapViewOfSection(0, 0, (void **)&stack_storage.var_m60, 0, 0, (union _LARGE_INTEGER *)&stack_storage.var_m50, (uint64_t *)&stack_storage.var_m58, 1, 0, 0);
    }
}
)");
    auto llvm = high;
    llvm.replace("struct frame_A {", "struct {")
        .replace("stack_storage", "frame7")
        .replace("uint32_t var_m58;\n        int32_t var_m54;",
                 "uint64_t var_m58;")
        .replace("uint32_t var_m40;\n        uint8_t gap4[4];",
                 "uint64_t var_m40;")
        .replace("frame7.var_m40 = ", "*(uint32_t *)&frame7.var_m40 = ")
        .replace("int64_t saved;", "uint32_t saved;")
        .replace("(unsigned long *)&frame7.var_m54",
                 "(unsigned long *)(uintptr_t)(((char*)&frame7 + 20))")
        .replace("frame7.var_m54", "*(uint32_t *)((char*)&frame7 + 20)")
        .replace("(frame7.var_m58", "(*(uint32_t *)&frame7.var_m58")
        .replace("frame7.var_m58 = ", "*(uint32_t *)&frame7.var_m58 = ")
        .replace("uint64_t var_m68;", "_LARGE_INTEGER var_m68;")
        .replace("uint64_t var_m50;", "_LARGE_INTEGER var_m50;")
        .replace("frame7.var_m50 = frame7.var_m68;",
                 "frame7.var_m50.QuadPart = frame7.var_m68.QuadPart;");
    const QJsonArray objects{
        QJsonObject{{"offset", 0}, {"kind", "large_integer"}},
        QJsonObject{{"offset", 8}, {"kind", "pointer"}},
        QJsonObject{{"offset", 16}, {"kind", "guarded_size"}},
        QJsonObject{{"offset", 24}, {"kind", "large_integer"}},
        QJsonObject{{"offset", 32}, {"kind", "ulong"}},
        QJsonObject{{"offset", 40}, {"kind", "large_integer"}},
        QJsonObject{{"offset", 48}, {"kind", "unobserved"}}};
    const QJsonObject proof{
        {"bytes", 56}, {"objects", objects}, {"zeros", QJsonArray{}}};
    neverd::reading::StackProof cliProof;
    cliProof.Bytes = proof["bytes"].toInt();
    for (const auto &value : objects) {
      const auto object = value.toObject();
      cliProof.Objects.push_back(
          {object["offset"].toInt(), object["kind"].toString().toStdString()});
    }
    LibraryCodeView view;
    for (const auto &source : {high, llvm}) {
      view.reset(source, {}, {}, 0, false, true, {}, {}, proof);
      const auto text = view.text();
      QVERIFY2(text.contains("unsigned long saved;"), qPrintable(text));
      const auto cli =
          neverd::reading::compactStacks(source.toStdString(), cliProof);
      QVERIFY(cli);
      QCOMPARE(QString::fromStdString(*cli), text);
      // The optional CLI offset names apply to the surviving object,
      // not its former high half or the separate early carrier.
      const std::vector<neverd::reading::StackSlotName> slotsForNames{
          {"var_m58", -0x58}, {"var_m54", -0x54}};
      const auto withNames =
          neverd::reading::nameStackOffsets(*cli, slotsForNames);
      QVERIFY(withNames);
      auto expected = text;
      expected.replace("var_m58", "local_58");
      QCOMPARE(QString::fromStdString(*withNames), expected);
      QVERIFY(!neverd::reading::nameStackOffsets(source.toStdString(),
                                                 slotsForNames));
      QVERIFY(text.contains("uint64_t var_m58;"));
      QVERIFY(text.contains("var_m58 = (uint32_t)(difference);"));
      // Only the isolated, zero-extended read is the whole scalar. Keep
      // the carry out of bit 31 from changing either form of addition.
      QVERIFY(text.contains("difference += var_m58;"));
      QVERIFY(text.contains("difference += (uint32_t)(var_m58);"));
      QVERIFY(text.contains(
          "difference += (uint64_t)((uint32_t)((uint32_t)var_m58 + 1));"));
      QVERIFY(
          text.contains("difference += (uint64_t)((uint32_t)(var_m58) + 1);"));
      QVERIFY(text.contains("void *var_m60;"));
      QVERIFY(text.contains("_LARGE_INTEGER var_m68;"));
      QVERIFY(text.contains("uint8_t var_m48[8];"));
      QVERIFY(text.contains("unsigned long var_m40;"));
      QVERIFY(text.contains("var_m40 = saved;"));
      QVERIFY(text.contains(", &var_m40, &var_m38);"));
      QVERIFY(!text.contains("gap4"));
      QVERIFY(text.contains(", &saved, &var_m68);"));
      QVERIFY(text.contains(", &var_m50, &var_m58, 1,"));
      QVERIFY(text.contains("if (saved == 0) {"));
      const auto old = source.indexOf("var_m58, 1,");
      const auto at = text.indexOf("var_m58, 1,");
      QCOMPARE(view.originalPosition(at), old);
      QCOMPARE(view.originalSelection(at, at + 7), QString("var_m58"));
      const auto highUses = view.stackUses("saved");
      const auto lowUses = view.stackUses("var_m58");
      QVERIFY(highUses && lowUses);
      const auto call =
          source.first(source.indexOf("BusAddress(1")).count('\n');
      QVERIFY(highUses->contains(call));
      QVERIFY(!lowUses->contains(call));
      QVERIFY(!text.contains("var_m54") && !text.contains("_Alignas") &&
              !text.contains("frame") && !text.contains("stack_storage"));
      QCOMPARE(view.originalSelection(0, text.size()), source);
      compileSource(text, false);
      const auto hidden =
          source.first(source.lastIndexOf(" = saved;")).count('\n');
      QCOMPARE(view.mappedLine(hidden), -1);
      QVERIFY(view.unfoldSourceLine(hidden));
      QCOMPARE(view.text(), source);
      compileSource(view.text(), false);
      view.setStackLayoutVisible(false);
      QCOMPARE(view.text(), text);

      const auto keep = [&](QString other, QJsonObject evidence) {
        view.reset(other, {}, {}, 0, false, true, {}, {}, evidence);
        QVERIFY2(view.text().contains("} frame;"), qPrintable(view.text()));
        QVERIFY(!view.text().contains("unsigned long saved;"));
      };
      keep(source, {});
      auto shortProof = proof;
      shortProof["bytes"] = 32;
      keep(source, shortProof);
      auto extra = source;
      extra.insert(extra.lastIndexOf('}'), "    *data = (uint32_t)saved;\n");
      keep(extra, proof);
      auto foreign = source;
      foreign.replace("HalTranslateBusAddress(1", "other(1");
      keep(foreign, proof);
      auto undefined = source;
      undefined.replace("union _LARGE_INTEGER {", "union other {");
      keep(undefined, proof);
      auto stale = source;
      stale.replace(" == 0) {", " == 1) {");
      keep(stale, proof);
      auto misplaced = source;
      misplaced.replace("BusAddress(1, 2, 3, ", "BusAddress(1, 2, ");
      keep(misplaced, proof);
    }
    auto named = high;
    named.replace("gap4", "var_m3C");
    view.reset(named, {}, {}, 0, false, true, {}, {}, proof);
    QVERIFY(view.text().contains("} frame;"));

    // The writer can pass a union by copying all eight bytes of a scalar.
    // Its replacement must be a C17 expression, not a GNU statement block.
    auto byValue = high;
    byValue
        .replace("int, int, int, unsigned long *",
                 "int, int, _LARGE_INTEGER, unsigned long *")
        .replace("int64_t saved;",
                 "uint64_t bits;\n    int64_t saved;\n    bits = difference;")
        .replace("1, 2, 4,", "1, 2, (_LARGE_INTEGER){ .QuadPart = 4 },")
        .replace(
            "1, 2, 3,",
            "1, 2, ({ union _LARGE_INTEGER __neverd_record; uint64_t "
            "__neverd_piece0 = (uint64_t)(uintptr_t)(bits); __builtin_memcpy("
            "(unsigned char *)&__neverd_record + 0, &__neverd_piece0, 8); "
            "__neverd_record; }),");
    view.reset(byValue, {}, {}, 0, false, true, {}, {}, proof);
    QVERIFY(
        view.text().contains("(_LARGE_INTEGER){ .QuadPart = (int64_t)bits }"));
    compileSource(view.text(), false);
    byValue.replace("&__neverd_piece0, 8", "&__neverd_piece0, 4");
    view.reset(byValue, {}, {}, 0, false, true, {}, {}, proof);
    QVERIFY(view.text().contains("} frame;"));
    llvm.replace("&frame7 + 20", "&frame7 + 19");
    view.reset(llvm, {}, {}, 0, false, true, {}, {}, proof);
    QVERIFY(view.text().contains("} frame;"));
  }

  void wholeFrameEvidenceCanRelaxButNeverSeparate() {
    const QString bytes =
        QStringLiteral("#include <stdint.h>\n"
                       "void consume(uintptr_t);\n"
                       "void f(void) {\n"
                       "  /* 非 ASCII 🧭 } stack_storage; */\n"
                       "  _Alignas(16) struct frame_ABC {\n"
                       "    uint8_t var_m78[40];\n"
                       "  } stack_storage;\n"
                       "  consume((uintptr_t)&stack_storage.var_m78);\n"
                       "}\n");
    LibraryCodeView view;
    view.reset(bytes, {}, {}, 0, false, true);
    const auto original = view.text();
    QVERIFY(original.contains("_Alignas(16) uint8_t var_m78[40];"));
    const QJsonObject proof{
        {"bytes", 40}, {"alignment", 4}, {"element_bytes", 4}};
    view.reset(bytes, {}, {}, 0, false, true, {}, proof);
    const auto typed = view.text();
    QVERIFY2(typed.contains("  uint32_t var_m78[10];"), qPrintable(typed));
    QVERIFY(!typed.contains("_Alignas"));
    QVERIFY(typed.contains("consume((uintptr_t)&var_m78);"));
    QCOMPARE(view.originalSelection(0, typed.size()), bytes);
    compileSource(typed, false);
    view.setStackLayoutVisible(true);
    QCOMPARE(view.text(), bytes);
    view.setStackLayoutVisible(false);
    QCOMPARE(view.text(), typed);

    // A copy length is a bound, not an element type. With no uniform
    // word accesses retain the byte array and its minimum alignment.
    view.reset(bytes, {}, {}, 0, false, true, {},
               {{"bytes", 40}, {"alignment", 4}});
    QVERIFY(view.text().contains("_Alignas(4) uint8_t var_m78[40];"));
    for (const auto &bad : {QJsonObject{{"bytes", 39}, {"alignment", 4}},
                            QJsonObject{{"bytes", 40}, {"alignment", 3}},
                            QJsonObject{{"bytes", 40}, {"alignment", 32}}}) {
      view.reset(bytes, {}, {}, 0, false, true, {}, bad);
      QCOMPARE(view.text(), original);
    }
    for (const auto &use :
         {"stack_storage.var_m78[1] = 1;",
          "(void)sizeof(stack_storage.var_m78[0]);",
          "consume((uintptr_t)(&stack_storage.var_m78 + 1));"}) {
      auto other = bytes;
      other.insert(other.lastIndexOf('}'), QStringLiteral("  ") + use + "\n");
      view.reset(other, {}, {}, 0, false, true, {}, proof);
      QVERIFY(view.text().contains("uint8_t var_m78[40];"));
    }
  }

  void independentWordsRetainAllBytesAndPartialAccesses() {
    const QString source = R"(#include <stdint.h>
void consume(uintptr_t, uintptr_t, uintptr_t);
uint64_t f(uint32_t n) {
    _Alignas(16) struct {
        int64_t var_m58;
        uint8_t var_m50[8];
        uint64_t var_m48;
        uint8_t var_m40[16];
    } frame4;
    uint64_t v;
    *(uint32_t *)((char*)&frame4 + 8) = n;
    *(uint32_t *)((char*)&frame4 + 12) = 0;
    consume((uintptr_t)(&frame4.var_m58), (uintptr_t)(((char*)&frame4 + 8)), (uintptr_t)(&frame4.var_m48));
    v = *(uint64_t *)((char*)&frame4 + 8);
    return v;
}
)";
    QJsonArray objects;
    for (int offset : {0, 8, 16})
      objects.append(QJsonObject{{"offset", offset}, {"kind", "word"}});
    QJsonObject facts{
        {"bytes", 40}, {"objects", objects}, {"zeros", QJsonArray{}}};
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true, {}, {}, facts);
    const auto text = view.text();
    QVERIFY2(text.contains("int64_t var_m58;"), qPrintable(text));
    QVERIFY2(text.contains("uint64_t var_m50;"), qPrintable(text));
    QVERIFY(text.contains("uint64_t var_m48[3];"));
    QVERIFY(text.contains("*(uint32_t *)&var_m50 = n;"));
    QVERIFY(text.contains("*(uint32_t *)((char*)&var_m50 + 4) = 0;"));
    QVERIFY(text.contains("v = var_m50;"));
    QVERIFY(!text.contains("frame") && !text.contains("_Alignas"));
    QCOMPARE(view.stackUses("var_m50"),
             (std::optional{QVector<int>{10, 11, 12, 13}}));
    QCOMPARE(view.originalSelection(0, text.size()), source);
    view.setStackLayoutVisible(true);
    QCOMPARE(view.text(), source);
    view.setStackLayoutVisible(false);
    QCOMPARE(view.text(), text);
    compileSource(text, false);
    for (const auto &bad :
         {"(void)sizeof(frame4);", "frame4.var_m40[0] = 0;",
          "(void)frame4.var_m50[0];",
          "(void)((uintptr_t)(&frame4.var_m48 + 1));",
          "(void)((uintptr_t)(&frame4.var_m58 + 1));",
          "(void)((uintptr_t)(&frame4.var_m58) + 8);",
          "v = *(uint64_t *)((uint8_t *)&frame4.var_m58 + 4);",
          "v = *(uint64_t *)((char*)&frame4 + 12);",
          "v = *(uint32_t *)((char*)&frame4 + 24);"}) {
      auto other = source;
      other.insert(other.indexOf("    return v;"),
                   QStringLiteral("    ") + bad + "\n");
      view.reset(other, {}, {}, 0, false, true, {}, {}, facts);
      QVERIFY2(!view.text().contains("uint64_t var_m50;"),
               qPrintable(view.text()));
    }
    objects.removeAt(1);
    facts["objects"] = objects;
    view.reset(source, {}, {}, 0, false, true, {}, {}, facts);
    QVERIFY(view.text().contains("} frame;"));
  }

  void aNamedTailCanBelongToOneProvedAddressOnlyArray() {
    const QString source =
        QStringLiteral("#include <stdint.h>\n"
                       "void consume(uintptr_t);\n"
                       "void f(void) {\n"
                       "  _Alignas(16) struct {\n"
                       "    uint64_t var_m68;\n"
                       "    uint8_t var_m60[32];\n"
                       "  } frame3;\n"
                       "  consume((uintptr_t)(&frame3.var_m68));\n"
                       "}\n");
    LibraryCodeView view;
    const QJsonObject proof{
        {"bytes", 40}, {"alignment", 4}, {"element_bytes", 4}};
    view.reset(source, {}, {}, 0, false, true, {}, proof);
    const auto text = view.text();
    QVERIFY2(text.contains("  uint32_t var_m68[10];"), qPrintable(text));
    QVERIFY(!text.contains("frame") && !text.contains("var_m60"));
    const int use = int(text.lastIndexOf("var_m68"));
    QCOMPARE(view.originalSelection(use, use + 7), "var_m68");
    QCOMPARE(view.originalSelection(0, text.size()), source);
    view.setStackLayoutVisible(true);
    QCOMPARE(view.text(), source);
    view.setStackLayoutVisible(false);
    QCOMPARE(view.text(), text);
    compileSource(text, false);
    for (const auto &bad :
         {QJsonObject{}, QJsonObject{{"bytes", 40}, {"alignment", 4}},
          QJsonObject{{"bytes", 32}, {"alignment", 4}, {"element_bytes", 4}}}) {
      view.reset(source, {}, {}, 0, false, true, {}, bad);
      QVERIFY(view.text().contains("var_m60[32];"));
    }
    for (const auto &use : {"(void)frame3.var_m68;", "frame3.var_m60[3] = 0;",
                            "(void)sizeof(frame3.var_m60);",
                            "(void)((uintptr_t)(&frame3.var_m68 + 1));",
                            "(void)*(uint32_t *)((char*)&frame3 + 4);"}) {
      auto other = source;
      other.insert(other.lastIndexOf('}'), QStringLiteral("  ") + use + "\n");
      view.reset(other, {}, {}, 0, false, true, {}, proof);
      QVERIFY2(!view.text().contains("uint32_t var_m68[10];"),
               qPrintable(view.text()));
    }
  }

  void sharedFrameCombinesAdjacentDeclarationsWithoutReordering() {
    const QString source = QStringLiteral(
        "#include <stdint.h>\n"
        "typedef struct Note Note;\n"
        "struct Note { uint64_t size, value; };\n"
        "void use(void *, void *);\n"
        "void f(void) {\n"
        "  _Alignas(16) struct frame_C0 {\n"
        "    uint64_t var_mC0;\n"
        "    uint64_t var_mB8;\n"
        "    Note var_mB0;\n"
        "    Note var_mA0;\n"
        "    uint8_t var_m90[32];\n"
        "    uint8_t var_m70[40];\n"
        "    uint64_t *var_m48;\n"
        "    uint64_t *var_m40;\n"
        "    uint64_t var_m38;\n"
        "  } stack_storage;\n"
        "  use(&stack_storage.var_mC0, &stack_storage.var_mB8);\n"
        "  use(&stack_storage.var_mB0, &stack_storage.var_m70);\n"
        "}\n");
    LibraryCodeView view;
    for (const bool llvm : {false, true}) {
      const QString storage = llvm ? "frame3" : "stack_storage";
      auto original = QString(source).replace("stack_storage", storage);
      if (llvm)
        original.replace("struct frame_C0", "struct");
      view.reset(original, {}, {}, 0, false, true);
      auto expected = QString(original)
                          .replace(storage, "frame")
                          .replace(";\n    uint64_t var_mB8", ", var_mB8")
                          .replace(";\n    Note var_mA0", ", var_mA0")
                          .replace(";\n    uint8_t var_m70", ", var_m70");
      QCOMPARE(view.text(), expected);
      compileSource(view.text(), false);
      for (const auto *key : {"var_mB8", "var_mA0", "var_m70"}) {
        const int at = int(expected.indexOf(key));
        const int from = int(original.indexOf(key));
        QCOMPARE(view.originalPosition(at), from);
        QCOMPARE(view.projectedPosition(from), at);
        QCOMPARE(view.originalSelection(at, at + int(QString(key).size())),
                 QString(key));
      }
      QCOMPARE(view.originalSelection(0, expected.size()), original);
      view.setStackLayoutVisible(true);
      QCOMPARE(view.text(), original);
      view.setStackLayoutVisible(false);
      QCOMPARE(view.text(), expected);
    }
  }

  void aCheckedOffsetArgumentStillUsesTheWholeFrame() {
    const QString source =
        QStringLiteral("#include <stdint.h>\n"
                       "void borrow(uintptr_t, uint64_t);\n"
                       "void f(void) {\n"
                       "  _Alignas(16) struct {\n"
                       "    uint64_t var_m60;\n"
                       "    uint8_t var_m58[32];\n"
                       "  } frame1;\n"
                       "  *(uint32_t *)((char*)&frame1 + 12) = 2;\n"
                       "  borrow((uintptr_t)&frame1.var_m60, "
                       "(uint64_t)(uintptr_t)(((char*)&frame1 + 8)));\n"
                       "}\n");
    const QJsonObject proof{{"bytes", 40}, {"alignment", 8}};
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true);
    QVERIFY(view.text().contains("_Alignas(16)"));
    view.reset(source, {}, {}, 0, false, true, {}, proof);
    QCOMPARE(
        view.text(),
        QString(source).replace("frame1", "frame").remove("_Alignas(16) "));
    compileSource(view.text(), false);
    view.setStackLayoutVisible(true);
    QCOMPARE(view.text(), source);
    view.setStackLayoutVisible(false);
    for (const auto &other : {"16", "40", "9", "i", "8 + 1", "0x8"}) {
      view.reset(QString(source).replace(" + 8)", QString(" + %1)").arg(other)),
                 {}, {}, 0, false, true, {}, proof);
      QVERIFY2(view.text().contains("_Alignas(16)"), other);
    }
    view.reset(QString(source).replace(" + 8))", " + 8) + 1)"), {}, {}, 0,
               false, true, {}, proof);
    QVERIFY(view.text().contains("_Alignas(16)"));
    view.reset(QString(source).replace("(uint64_t)(uintptr_t)", "(uint64_t)"),
               {}, {}, 0, false, true, {}, proof);
    QVERIFY(view.text().contains("_Alignas(16)"));
  }

  void wholeFrameKeepsRelativeAddresses() {
    const QString source =
        QStringLiteral("#include <stdint.h>\n"
                       "void use(uintptr_t);\n"
                       "void f(void) {\n"
                       "  _Alignas(16) struct {\n"
                       "    uint64_t var_m60;\n"
                       "    uint8_t var_m58[32];\n"
                       "  } frame1;\n"
                       "  use((uintptr_t)(&frame1.var_m60));\n"
                       "}\n");
    const QJsonObject proof{{"bytes", 40}, {"alignment", 8}};
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true, {}, proof);
    QCOMPARE(
        view.text(),
        QString(source).replace("frame1", "frame").remove("_Alignas(16) "));
    compileSource(view.text(), false);
    const auto shared = QString(source).replace(
        "  use((uintptr_t)",
        "  frame1.var_m60 = 1;\n  use((uintptr_t)&frame1.var_m58);\n  "
        "use((uintptr_t)");
    view.reset(shared, {}, {}, 0, false, true, {}, proof);
    QVERIFY2(view.text().contains("uint64_t var_m60[5];"),
             qPrintable(view.text()));
    QVERIFY(!view.text().contains("_Alignas"));
    QVERIFY(view.text().contains("&var_m60[1]"));
    compileSource(view.text(), false);
    const auto observer = QString(source).replace(
        "  use(", "  (void)__alignof__(frame1);\n  use(");
    view.reset(observer, {}, {}, 0, false, true, {}, proof);
    QVERIFY(view.text().contains("_Alignas(16)"));
  }

  void alignmentOfDirectByteAccessesIsNotObservable() {
    for (const auto &storage : {"stack_storage", "frame3"}) {
      const QString source = QStringLiteral("#include <stdint.h>\n"
                                            "uint8_t f(uint8_t x) {\n"
                                            "  _Alignas(16) uint8_t %1[72];\n"
                                            "  %1[17] = x;\n"
                                            "  return %1[17];\n"
                                            "}\n")
                                 .arg(storage);
      LibraryCodeView view;
      view.reset(source, {}, {}, 0, false, true);
      QCOMPARE(
          view.text(),
          QString(source).replace(storage, "frame").remove("_Alignas(16) "));
      compileSource(view.text(), false);
      QCOMPARE(view.originalSelection(0, view.text().size()), source);
      view.setStackLayoutVisible(true);
      QCOMPARE(view.text(), source);
      view.setStackLayoutVisible(false);
      for (const auto &escape : {"&%1[17]", "%1 + 17", "%1"}) {
        QString other = source;
        other.replace("  return",
                      QStringLiteral("  x = (uintptr_t)(%1);\n  return")
                          .arg(QString::fromLatin1(escape).arg(storage)));
        view.reset(other, {}, {}, 0, false, true);
        QCOMPARE(view.text(), QString(other).replace(storage, "frame"));
      }
    }
  }

  void assemblyIsOnlyAProjectionOfTheMappedStatement() {
    const QString source = "void f() {\n  __asm { mov ax, ds }; /* 状态 */\n"
                           "  use(name);\n}\n";
    const QString intel = "__asm { mov ax, ds }";
    const QString att = "__asm__(\"movw %ds, %ax\")";
    const QVariantMap spellings{
        {"source", intel}, {"intel", intel}, {"att", att}};
    const QVariantList rows{QVariantMap{{"line", 1},
                                        {"x86_asm", spellings},
                                        {"addresses", QVariantList{"0x102"}}}};
    LibraryCodeView view;
    view.reset(source, rows, {}, 0, false, true);
    QCOMPARE(view.text(), source);
    view.setAssemblyATT(true);
    const QString shown = QString(source).replace(intel, att);
    QCOMPARE(view.text(), shown);
    QCOMPARE(view.mappedLine(1), 1);
    QCOMPARE(view.sourceLineAt(shown.indexOf(att)), 1);
    QCOMPARE(view.assemblySource(shown.indexOf(att)).toString(), intel);
    QVERIFY(view.assemblySource(shown.indexOf("name")).isEmpty());
    QCOMPARE(view.projectedPosition(source.indexOf("name")),
             shown.indexOf("name"));
    QCOMPARE(view.originalPosition(shown.indexOf("状态")),
             source.indexOf("状态"));
    QCOMPARE(view.originalSelection(0, shown.size()), source);
    QVERIFY(!view.anyFolded());
    QVERIFY(view.foldedRanges().isEmpty());
    view.setAssemblyATT(false);
    QCOMPARE(view.text(), source);
    view.setAssemblyATT(true);
    // Never apply stale assembly to another line after an edit.
    const QString changed = QString(source).replace(intel, "other()");
    view.reset(changed, rows, {}, 0, false, true);
    QCOMPARE(view.text(), changed);
  }

  void scalarInstructionCommentsLeaveTheirArgumentsEditable() {
    const QString call = "__inbyte(port);";
    const QString source = "  value = " + call + "\n  use(value);\n";
    const QString intel = call + " /* in al, dx */";
    const QString att = call + " /* inb %dx, %al */";
    const QVariantMap spellings{
        {"source", call}, {"intel", intel}, {"att", att}};
    const QVariantList rows{QVariantMap{{"line", 0}, {"x86_asm", spellings}}};
    LibraryCodeView view;
    view.reset(source, rows, {}, 0, false, true);
    QCOMPARE(view.text(), QString(source).replace(call, intel));
    QVERIFY(view.assemblySource(source.indexOf("port")).isEmpty());
    view.setAssemblyATT(true);
    QCOMPARE(view.text(), QString(source).replace(call, att));
    QCOMPARE(view.originalPosition(view.text().indexOf("use(")),
             source.indexOf("use("));
    QCOMPARE(view.originalSelection(0, view.text().size()), source);
    const QString changed = QString(source).replace("port", "other");
    view.reset(changed, rows, {}, 0, false, true);
    QCOMPARE(view.text(), changed);
  }

  void pageOffsetsBeyondWholeDocumentBudgetKeepUtf8Spans() {
    const QString source = QString::fromUtf8("// 中文\nreturn end - begin;\n");
    const qint64 offset = 512 * 1024 * 1024;
    const auto begin = source.left(source.indexOf("end")).toUtf8().size();
    const auto end = source.left(source.indexOf(';')).toUtf8().size();
    auto item = region("late", 0, 1);
    item["spans"] = QJsonArray{QJsonObject{{"begin_byte", offset + begin},
                                           {"end_byte", offset + end}}};
    LibraryCodeView view;
    view.reset(source, {}, {item}, offset);
    QCOMPARE(view.foldableCount(), 1);
    view.setFolded(true);
    QVERIFY(!view.text().contains("end - begin"));
    QCOMPARE(view.originalSelection(0, view.text().size()), source);
  }

  void generatedDetailsPreserveCopyNavigationAndVisibleBehavior() {
    for (const QString &alignment : {QString("_Alignas"), QString("alignas")}) {
      const QString source =
          "/* neverd.exception: encoding=dwarf-fde, status=complete, "
          "personality=__gxx_personality_v0\n"
          " * highir.structured_regions=1, fallback_regions=0\n"
          " * itanium.call_site[0]: [0x1000, 0x1004) pad=0x1010\n"
          " */\n"
          "void f() {\n  " +
          alignment +
          "(16) struct frame_1000 {\n"
          "    uint8_t gap0[8];\n    int64_t var_m8;\n"
          "  } stack_storage;\n"
          "  try {\n    call(stack_storage.var_m8);\n  } catch (...) {\n"
          "    cleanup();\n    throw;\n  }\n}\n";
      const QVariantList rows{
          QVariantMap{{"line", 7}, {"addresses", QVariantList{"0x1000"}}},
          QVariantMap{{"line", 12}, {"addresses", QVariantList{"0x1010"}}}};
      LibraryCodeView view;
      view.reset(source, rows, {}, 0, false, true);
      QCOMPARE(view.defaultDetailBlocks().size(), 1);
      view.setFoldedBlocks(view.defaultDetailBlocks());
      QVERIFY(!view.text().contains("gap0"));
      QVERIFY(!view.text().contains("itanium.call_site"));
      QVERIFY(view.text().contains("status=complete"));
      QVERIFY(view.text().contains("catch (...)"));
      QVERIFY(view.text().contains("cleanup();\n    throw;"));
      QCOMPARE(view.originalSelection(0, view.text().size()), source);
      QVERIFY(view.text().contains("int64_t var_m8;"));
      QVERIFY(view.text().contains("call(var_m8);"));
      QCOMPARE(view.mappings().size(), 2);
      view.setStackLayoutVisible(true);
      const auto folded = view.foldedBlocks();
      view.reset(source, rows, {}, 0, false, true);
      view.setFoldedBlocks(folded);
      QVERIFY(view.text().contains("gap0"));
      QVERIFY(!view.text().contains("itanium.call_site"));
      QVERIFY(view.unfoldSourceLine(2));
      QCOMPARE(view.text(), source);
      QCOMPARE(view.mappings(), rows);
    }
  }

  void aPagesBytesStandWhereFromUtf8ReadsThem() {
    // The engine names the places of a page by bytes, and the views read
    // each as QString::fromUtf8 reads the bytes before it.  PageBytes
    // answers every place and every run of a text as that does: of ASCII, of
    // characters of two, three and four bytes, with a mark of byte order at
    // the beginning, which QString::fromUtf8 passes over, and inside, and
    // with unpaired surrogates, including text whose UTF-8 byte count
    // equals its UTF-16 length despite containing non-ASCII characters.
    const QString smile = QString::fromUcs4(U"\U0001F600");
    const QStringList texts{
        QString(),
        QStringLiteral("int v7 = 0;\n"),
        QStringLiteral("café = naïve;"),
        QStringLiteral("// 中文 v7\n  v7 += v0;\n"),
        QStringLiteral("a") + smile + QStringLiteral("b") + smile,
        QString(QChar(0xfeff)) + QStringLiteral("ab"),
        QString(QChar(0xfeff)) + QStringLiteral("中") + smile,
        QStringLiteral("a") + QChar(0xfeff) + QStringLiteral("bé"),
        QStringLiteral("a") + QChar(0xd800) + QStringLiteral("b"),
        QStringLiteral("é") + QChar(0xdc00) + QStringLiteral("中"),
        QStringLiteral("é") + QChar(0xd800),
        QChar(0xdc00) + QStringLiteral("é"),
    };
    for (qsizetype which = 0; which < texts.size(); ++which) {
      const QString &text = texts[which];
      const QByteArray bytes = text.toUtf8();
      const neverd::gui::PageBytes page(text);
      QCOMPARE(page.size(), bytes.size());
      for (qsizetype byte = 0; byte <= bytes.size(); ++byte) {
        const auto where = [&](qsizetype end) {
          return QStringLiteral("text %1, bytes %2 to %3")
              .arg(which)
              .arg(byte)
              .arg(end)
              .toUtf8();
        };
        QVERIFY2(page.charsBefore(byte) ==
                     int(QString::fromUtf8(bytes.left(byte)).size()),
                 where(byte).constData());
        for (qsizetype end = byte + 1; end <= bytes.size(); ++end)
          QVERIFY2(page.spelled(byte, end - byte) ==
                       QString::fromUtf8(bytes.mid(byte, end - byte)),
                   where(end).constData());
      }
    }
  }

  void aHoldProjectsTheSourceAndItsFoldsOnce() {
    // A text read again takes its source and then each kind of fold it had:
    // under a hold that is one projection, the one each step by itself ends
    // in.
    const QString source = "#include <stdint.h>\n"
                           "int f(int v0) {\n"
                           "  if (v0) {\n"
                           "    v0 = g(v0);\n"
                           "  }\n"
                           "  return h(v0);\n"
                           "}\n";
    const QVariantList rows{
        QVariantMap{{"line", 3}, {"addresses", QVariantList{"0x1004"}}},
        QVariantMap{{"line", 5}, {"addresses", QVariantList{"0x1010"}}},
        QVariantMap{{"line", 9}, {"addresses", QVariantList{"0x1020"}}},
        QVariantMap{{"addresses", QVariantList{"0x1030"}}}};
    const QJsonArray regions{
        region("call", source.indexOf("h(v0)"), source.indexOf("h(v0)") + 5),
        QJsonObject{{"id", "prelude"},
                    {"kind", "prelude"},
                    {"display_name", "1 lines of includes and declarations"},
                    {"foldable", true},
                    {"mapping_status", "mapped"},
                    {"spans", QJsonArray{QJsonObject{{"begin_byte", 0},
                                                     {"end_byte", 18}}}}}};
    const auto fold = [&](LibraryCodeView &view) {
      view.reset(source, rows, regions, 0, false, true);
      view.setFolded(true);
      view.setRegionFolded("prelude", true);
      QSet<QString> blocks;
      for (const auto &block : view.blocks())
        blocks.insert(block.id);
      view.setFoldedBlocks(blocks);
    };
    LibraryCodeView stepwise;
    int stepwiseBuilt = 0;
    connect(&stepwise, &LibraryCodeView::changed, this,
            [&] { ++stepwiseBuilt; });
    fold(stepwise);
    QVERIFY(stepwise.libraryFolded());
    QVERIFY(stepwise.isFolded("prelude"));
    QVERIFY(!stepwise.foldedBlocks().isEmpty());
    LibraryCodeView held;
    int heldBuilt = 0;
    connect(&held, &LibraryCodeView::changed, this, [&] { ++heldBuilt; });
    {
      const LibraryCodeView::Hold hold(held);
      // The blocks are the source's, whatever is projected of it.
      held.reset(source, rows, regions, 0, false, true);
      held.setFolded(true);
      held.setRegionFolded("prelude", true);
      held.setFoldedBlocks(stepwise.foldedBlocks());
      QCOMPARE(heldBuilt, 0);
    }
    QCOMPARE(heldBuilt, 1);
    QVERIFY(stepwiseBuilt > 1);
    QCOMPARE(held.text(), stepwise.text());
    QCOMPARE(held.mappings(), stepwise.mappings());
    QCOMPARE(held.foldedBlocks(), stepwise.foldedBlocks());
    QCOMPARE(held.foldedRanges(), stepwise.foldedRanges());
    QCOMPARE(held.regions(), stepwise.regions());
    for (int line = -1; line < 9; ++line)
      QCOMPARE(held.displayLine(line), stepwise.displayLine(line));
    // A change outside any hold builds at once, as before.
    held.setFolded(false);
    QCOMPARE(heldBuilt, 2);
    QVERIFY(!held.libraryFolded());
  }

  void aRowsLineIsTheOneItsMappingShowsOn() {
    // mappedLine says of one source row what mappings() says of all of them:
    // the display line it shows on, and none for a row a folded block hides
    // or that is no line of the text.
    const QString source = "void f() {\n"
                           "  if (a) {\n"
                           "    b();\n"
                           "    c();\n"
                           "  }\n"
                           "  d();\n"
                           "}\n";
    QVariantList rows;
    for (int line = 0; line < 9; ++line)
      rows.append(QVariantMap{
          {"line", line},
          {"addresses", QVariantList{QStringLiteral("0x%1").arg(line)}}});
    LibraryCodeView view;
    view.reset(source, rows, {}, 0, false, true);
    const auto agree = [&] {
      QHash<QString, int> shown;
      for (const auto &row : view.mappings())
        shown.insert(
            row.toMap().value("addresses").toList().value(0).toString(),
            row.toMap().value("line").toInt());
      for (int line = -2; line < 12; ++line) {
        const QString address = QStringLiteral("0x%1").arg(line);
        QCOMPARE(view.mappedLine(line), shown.value(address, -1));
      }
    };
    agree();
    QCOMPARE(view.mappedLine(5), 5);
    QCOMPARE(view.mappedLine(8), -1);
    QSet<QString> blocks;
    for (const auto &block : view.blocks())
      if (block.line == 1)
        blocks.insert(block.id);
    QCOMPARE(blocks.size(), 1);
    view.setFoldedBlocks(blocks);
    agree();
    // The statements the fold hides map nowhere; what follows moves up.
    QCOMPARE(view.mappedLine(2), -1);
    QCOMPARE(view.mappedLine(3), -1);
    QVERIFY(view.mappedLine(5) < 5);
    view.setFoldedBlocks({});
    agree();
    QCOMPARE(view.mappedLine(5), 5);
  }

  void longLocalListsFoldToTheFirstDeclarationOnly() {
    for (const auto &record : {
             QString(),
             QStringLiteral("    _Alignas(16) struct frame_F00 {\n"
                            "        uint8_t gap0[8];\n"
                            "        uint64_t var_m8;\n"
                            "    } stack_storage;\n"),
             QStringLiteral("    struct {\n"
                            "        uint8_t gap0[8];\n"
                            "        uint64_t var_m8;\n"
                            "    } frame0;\n"),
         }) {
      QString source = "/* status: visible */\nuint64_t f(void) {\n" + record;
      const int header = source.count('\n');
      source += "    void* v1;\n";
      for (int i = 0; i < 19; ++i)
        source += QStringLiteral("    uint64_t v%1;\n").arg(i + 2);
      source += "    struct neverd_aggregate_ab12 pair;\n"
                "\n    uint8_t v2_known = 0;\n"
                "    uint8_t v3_known_bytes = 0;\n";
      const int work = source.count('\n');
      source += "    uint64_t saved = read();\n"
                "    if (saved) {\n        update();\n    }\n"
                "    return saved;\n}\n";
      const QVariantList rows{
          QVariantMap{{"line", header + 1},
                      {"addresses", QVariantList{"0x10"}}},
          QVariantMap{{"line", work}, {"addresses", QVariantList{"0x20"}}}};
      LibraryCodeView view;
      view.reset(source, rows, {}, 0, false, true);
      const auto details = view.defaultDetailBlocks();
      QCOMPARE(details.size(), 1);
      view.setFoldedBlocks(details);
      QVERIFY(view.text().contains("void* v1;"));
      QVERIFY(!view.text().contains("v20;"));
      QVERIFY(!view.text().contains("v2_known"));
      QVERIFY(!view.text().contains("v3_known_bytes"));
      QVERIFY(view.text().contains("uint64_t saved = read();"));
      QVERIFY(view.text().contains("update();"));
      QVERIFY(view.text().contains("/* status: visible */"));
      QCOMPARE(view.originalSelection(0, view.text().size()), source);
      QCOMPARE(view.mappedLine(header + 1), -1);
      QCOMPARE(view.mappedLine(work), view.mappedLine(header) + 1);
      QCOMPARE(view.mappings().size(), 1);
      const auto id = view.blockAt(view.text().indexOf("v1;"));
      QVERIFY(view.isFolded(id));
      if (!record.isEmpty()) {
        QVERIFY(view.compactStack());
        QVERIFY(view.text().contains("uint64_t var_m8;"));
        QVERIFY(!view.text().contains("gap0"));
        view.setStackLayoutVisible(true);
        QVERIFY(view.isFolded(id));
        QVERIFY(view.text().contains("gap0"));
        QVERIFY(!view.text().contains("v20;"));
        QCOMPARE(view.originalSelection(0, view.text().size()), source);
        view.setStackLayoutVisible(false);
      }
      QVERIFY(view.unfoldSourceLine(header + 1));
      QVERIFY(!view.isFolded(id));
      QVERIFY(view.text().contains("v20;"));
      QVERIFY(view.text().contains("v2_known"));
      QVERIFY(view.text().contains("v3_known_bytes"));
      QCOMPARE(view.mappings().size(), 2);
      if (!record.isEmpty())
        QVERIFY(!view.text().contains("gap0"));
      view.toggleRegion(id);
      QVERIFY(view.isFolded(id));
      const auto folded = view.foldedBlocks();
      view.reset(source, rows, {}, 0, false, true);
      view.setFoldedBlocks(folded);
      QVERIFY(!view.text().contains("v20;"));
      view.setFoldedBlocks({});
      view.setStackLayoutVisible(true);
      QCOMPARE(view.text(), source);
    }
  }

  void onlyPlainLeadingDeclarationsCanCollapse() {
    const QString locals = QStringLiteral("    uint32_t x;\n").repeated(32);
    const QString start = "void f() {\n";
    const QString end = "    return;\n}\n";
    for (const auto &source : {
             start + "    int32_t x;\n" + end,
             start +
                 "    struct {\n        int value;\n    } frame0 = get();\n" +
                 locals + end,
             start +
                 "    struct object {\n        int value;\n    } frame0;\n" +
                 locals + end,
             start + "    call();\n" + locals + end,
             start + "    uint64_t x = read();\n" + locals + end,
             start + "    /* diagnostic */\n" + locals + end,
             start + "    goto L;\n" + locals + "L:\n" + end,
             start + "    uint8_t x_known = check();\n" + locals + end,
             start + locals + "    call();\n",
             QString("struct item {\n") + locals + "};\n",
             QString("/*\n") + start + locals + end + "*/\n",
         }) {
      LibraryCodeView view;
      view.reset(source, {}, {}, 0, false, true);
      QVERIFY2(view.defaultDetailBlocks().isEmpty(), qPrintable(source));
    }
    LibraryCodeView view;
    view.reset(start + locals + end, {}, {}, 0, false, false);
    QVERIFY(view.defaultDetailBlocks().isEmpty());
  }

  void warningsAndOrdinaryRecordsDoNotCollapseByDefault() {
    for (const QString &status : {QString("complete"), QString("malformed")}) {
      const QString source =
          "/* neverd.exception: status=" + status +
          ", personality=__gxx_personality_v0\n"
          " * highir.structured_regions=0, fallback_regions=1\n"
          " * cannot recover cleanup\n */\n"
          "void f() {\n  struct frame_1000 {\n    int value;\n  } "
          "user_record;\n"
          "  if (user_record.value) {\n    effect();\n  }\n}\n";
      LibraryCodeView view;
      view.reset(source, {}, {}, 0, false, true);
      QVERIFY(view.defaultDetailBlocks().isEmpty());
      view.setFoldedBlocks(view.defaultDetailBlocks());
      QCOMPARE(view.text(), source);
    }
  }

  void nestedBlocksRetainChildrenCopyAndOriginalRows() {
    const QString source = QString::fromUtf8("int f(int v7) {\n"
                                             "  // 中文 😀\n"
                                             "  if (v7) {\n"
                                             "    while (v7) {\n"
                                             "      --v7;\n"
                                             "    }\n"
                                             "  } else {\n"
                                             "    v7 = 2;\n"
                                             "  }\n"
                                             "  return v7;\n"
                                             "}\n");
    const QVariantList rows{
        QVariantMap{{"line", 4}, {"addresses", QVariantList{"0x1234"}}}};
    LibraryCodeView view;
    view.reset(source, rows, {}, 0, false, true);
    QCOMPARE(view.blocks().size(), 4);
    QCOMPARE(view.foldableCount(), 0);
    view.setRegionFolded("source-block:3", true);
    view.setRegionFolded("source-block:2", true);
    QVERIFY(view.isFolded("source-block:3"));
    QCOMPARE(view.blocks().size(), 3); // The while header is hidden by if.
    QVERIFY(view.text().contains("if (v7) { /* … */\n  } else {"));
    QVERIFY(!view.text().contains("while"));
    QVERIFY(
        view.mappings().isEmpty()); // Hidden addresses do not map the header.
    QCOMPARE(view.originalSelection(0, view.text().size()), source);
    QCOMPARE(view.sourceLineAt(view.text().indexOf("  } else")), 6);
    view.setRegionFolded("source-block:2", false);
    QVERIFY(view.text().contains("while (v7) { /* … */"));
    QVERIFY(!view.text().contains("--v7"));
    QVERIFY(view.unfoldSourceLine(4));
    QCOMPARE(view.text(), source);
    QCOMPARE(view.mappings(), rows);
    view.setFolded(true); // Library fold-all does not fold source blocks.
    QVERIFY(!view.anyFolded());
  }

  void bracesInCommentsCharactersAndRawStringsDoNotFold() {
    const QString source = "int f() {\n"
                           "  // {\n"
                           "  /* } /* nested { */ still comment */\n"
                           "  const char *a = \"\\\" } {\";\n"
                           "  const char *b = R\"tag(\" {\n}\")tag\";\n"
                           "  auto c = r##\"\" {\n}\"##;\n"
                           "  auto d = `\" {\n}`;\n"
                           "  auto e = '{';\n"
                           "  if (e) {\n"
                           "    return 1;\n"
                           "  }\n"
                           "}\n";
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true);
    QCOMPARE(view.blocks().size(), 2);
    view.setRegionFolded("source-block:2", true);
    QVERIFY(view.text().contains("if (e) { /* … */"));
    QVERIFY(view.text().contains("R\"tag(\" {\n}\")tag\""));
    QCOMPARE(view.originalSelection(0, view.text().size()), source);
    for (const QString &malformed :
         {QString("if (x) {\n  x();\n"), QString("if (x) {\n  /*\n}\n"),
          QString("if (x) {\n  \"unterminated\n}\n")}) {
      view.reset(malformed, {}, {}, 0, false, true);
      QVERIFY(view.blocks().isEmpty());
      QVERIFY(!view.canFold());
      QCOMPARE(view.text(), malformed);
    }
  }

  void branchFoldStateSurvivesPresentationEdits() {
    LibraryCodeView view;
    const QString source = "int f() {\n  if (v7) {\n    --v7;\n  }\n}\n";
    view.reset(source, {}, {}, 0, false, true);
    view.setRegionFolded("source-block:2", true);
    const auto structure = view.blockStructure();
    const auto folded = view.foldedBlocks();
    view.reset(QString(source).replace("v7", "counter"), {}, {}, 0, false,
               true);
    QCOMPARE(view.blockStructure(), structure);
    view.setFoldedBlocks(folded);
    QVERIFY(view.text().contains("if (counter) { /* … */"));
    QVERIFY(!view.text().contains("--counter"));
  }

  void nestedLibrarySummariesStayIndependentAndCrossingBlocksStayOpen() {
    LibraryCodeView view;
    const QString source = "int f() {\n  if (x) {\n    call();\n  }\n}\n";
    const int call = source.indexOf("call");
    view.reset(source, {}, {region("call", call, call + 6)}, 0, false, true);
    view.setFolded(true);
    view.setRegionFolded("source-block:2", true);
    view.setRegionFolded("source-block:2", false);
    QVERIFY(view.libraryFolded());
    QVERIFY(view.text().contains("std::vector<unsigned int>::size"));
    view.setRegionFolded("source-block:2", true);
    QVERIFY(view.unfoldSourceLine(2));
    QVERIFY(!view.libraryFolded());
    QCOMPARE(view.text(), source);
    const int closing = source.indexOf("  }");
    view.reset(source, {}, {region("cross", call, closing + 3)}, 0, false,
               true);
    QVERIFY(!view.hasRegion("source-block:2"));
    QCOMPARE(view.foldableCount(), 1);
  }

  void manyBlocksDoNotConsumeTheWorkerRegionBudget() {
    QString source = "int f() {\n";
    for (int i = 0; i < 1000; ++i)
      source += "  if (x) {\n    call();\n  }\n";
    source += "}\n";
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true);
    QCOMPARE(view.blocks().size(), 1001);
    view.setRegionFolded("source-block:1", true);
    QCOMPARE(view.blocks().size(), 1);
    QCOMPARE(view.originalSelection(0, view.text().size()), source);
    QVERIFY(view.unfoldSourceLine(2500));
    QCOMPARE(view.blocks().size(), 1001);
  }

  void visibleHeaderRowsLeaveTheirBlocksFolded() {
    const QString source = "int f() {\n"
                           "  if (x) {\n"
                           "    call();\n"
                           "  }\n"
                           "  done();\n"
                           "}\n";
    LibraryCodeView view;
    view.reset(source, {}, {}, 0, false, true);
    view.setRegionFolded("source-block:2", true);
    // Revealing the header or closing row keeps the block folded; only a
    // hidden row expands it.
    QVERIFY(!view.unfoldSourceLine(1));
    QVERIFY(!view.unfoldSourceLine(3));
    QVERIFY(view.isFolded("source-block:2"));
    // The summary is the fold, the newline ending the header's row is not.
    const int summary = int(view.text().indexOf(QStringLiteral("/* … */")));
    QCOMPARE(view.regionAt(summary), QStringLiteral("source-block:2"));
    QVERIFY(view.regionAt(int(view.text().indexOf('\n', summary))).isEmpty());
    QVERIFY(view.unfoldSourceLine(2));
    QVERIFY(!view.isFolded("source-block:2"));

    // A library operation over whole rows, newlines included, expands from
    // its last row and not from the row after it.
    const QString rows = "a();\nb();\nc();\nd();\n";
    view.reset(rows, {}, {region("op", 5, 15)});
    view.setRegionFolded("op", true);
    QVERIFY(!view.unfoldSourceLine(3));
    QVERIFY(view.unfoldSourceLine(2));
  }

  void foldUnfoldAndCopyUseOriginalUtf8() {
    LibraryCodeView view;
    const QString source =
        QString::fromUtf8("/* 中文 😀 */\nreturn end - begin;\nnext();\n");
    const int begin = source.indexOf("end");
    const int end = source.indexOf(';');
    const auto item = region("one", source.left(begin).toUtf8().size(),
                             source.left(end).toUtf8().size());
    view.reset(source, {}, {item});
    QCOMPARE(view.text(), source);
    QCOMPARE(view.foldableCount(), 1);
    view.setFolded(true);
    QVERIFY(view.anyFolded());
    QVERIFY(!view.text().contains("end - begin"));
    QCOMPARE(view.regionAt(begin), QString("one"));
    QCOMPARE(view.originalSelection(0, view.text().size()), source);
    const int summaryEnd = view.text().indexOf(';');
    QCOMPARE(view.originalSelection(begin + 3, summaryEnd - 2),
             QString("end - begin"));
    QCOMPARE(view.sourceLineAt(summaryEnd + 2), 2);
    view.copySelection(0, view.text().size());
    QCOMPARE(QGuiApplication::clipboard()->text(), source);
    view.toggleRegion("one");
    QCOMPARE(view.text(), source);
    QVERIFY(!view.anyFolded());
  }

  void preludeFoldsApartFromLibraryOperations() {
    LibraryCodeView view;
    const QString source =
        "#include <stdint.h>\n\nint f(void) {\n  return size();\n}\n";
    const int call = source.indexOf("size()");
    auto prelude = region("prelude", 0, source.indexOf("int f") - 1);
    prelude["kind"] = "prelude";
    prelude["display_name"] = "2 lines of includes and declarations";
    view.reset(source, {},
               {prelude, region("call", call, call + int(qstrlen("size()")))});
    // Only library operations count for the fold-all switch.
    QCOMPARE(view.foldableCount(), 1);
    QVERIFY(view.canFold());
    view.setRegionFolded("prelude", true);
    QVERIFY(view.anyFolded());
    QVERIFY(!view.libraryFolded());
    QVERIFY(view.text().startsWith(
        "/* 2 lines of includes and declarations … */\nint f(void) {"));
    view.setFolded(true);
    QVERIFY(view.libraryFolded());
    view.setFolded(false);
    QVERIFY(view.isFolded("prelude"));
    QVERIFY(!view.libraryFolded());
    // The summary line copies as the lines it stands for.
    const int summaryEnd = view.text().indexOf('\n');
    QCOMPARE(view.originalSelection(0, summaryEnd),
             QString("#include <stdint.h>\n"));
    QCOMPARE(view.sourceLineAt(summaryEnd + 1), 2);
    // Source line 2 shows on display line 1, under the summary.
    QVERIFY(view.hasRegion("prelude"));
    QCOMPARE(view.displayLine(2), 1);
    QCOMPARE(view.displayLine(99), -1);
    view.toggleRegion("prelude");
    QCOMPARE(view.text(), source);
    QCOMPARE(view.displayLine(2), 2);
  }

  void disjointSpansPreserveInterleavedCodeAndNavigation() {
    LibraryCodeView view;
    const QString source = "first\nkeep\nlast\ntail\n";
    auto item = region("one", 0, 6);
    item["spans"] =
        QJsonArray{QJsonObject{{"begin_byte", 0}, {"end_byte", 6}},
                   QJsonObject{{"begin_byte", 11}, {"end_byte", 16}}};
    const QVariantList rows{
        QVariantMap{{"line", 3}, {"addresses", QVariantList{"0x1234"}}}};
    view.reset(source, rows, {item});
    view.setFolded(true);
    QVERIFY(view.text().contains("keep\n"));
    QCOMPARE(view.originalSelection(0, view.text().size()), source);
    const int tail = view.text().indexOf("tail");
    QCOMPARE(view.sourceLineAt(tail), 3);
    QCOMPARE(view.mappings().first().toMap()["line"].toInt(),
             view.text().left(tail).count('\n'));
    view.setFolded(false);
    QCOMPARE(view.mappings(), rows);
    QCOMPARE(view.text(), source);
  }

  void incompleteAndAmbiguousSpansStayExpanded() {
    LibraryCodeView view;
    const QString source = "0123456789";
    for (const QJsonArray &items :
         {QJsonArray{region("outside", 2, 11)},
          QJsonArray{region("one", 1, 6), region("two", 4, 8)},
          QJsonArray{region("same", 1, 3), region("same", 6, 8)}}) {
      view.reset(source, {}, items);
      QCOMPARE(view.foldableCount(), 0);
      view.setFolded(true);
      QCOMPARE(view.text(), source);
    }
    auto unknown = region("unknown", 0, 6);
    unknown["mapping_status"] = "unknown";
    view.reset(source, {}, {unknown});
    QCOMPARE(view.foldableCount(), 0);
  }

  void byteBoundariesDoNotSplitCharacters() {
    LibraryCodeView view;
    view.reset(QString::fromUtf8("甲乙"), {}, {region("one", 1, 4)});
    QCOMPARE(view.foldableCount(), 0);
    auto fractional = region("one", 0, 3);
    fractional["spans"] =
        QJsonArray{QJsonObject{{"begin_byte", 0.5}, {"end_byte", 3}}};
    view.reset(QString::fromUtf8("甲乙"), {}, {fractional});
    QCOMPARE(view.foldableCount(), 0);
    view.reset(QString::fromUtf8("甲乙"), {}, {region("one", 100, 103)}, 100);
    QCOMPARE(view.foldableCount(), 1);
    view.setFolded(true);
    QVERIFY(view.text().endsWith(QString::fromUtf8("乙")));
  }

  void appendAndReplacementInvalidateUnavailableRegions() {
    LibraryCodeView view;
    view.reset("01234", {}, {region("one", 0, 3)});
    view.setFolded(true);
    view.reset("0123456789", {}, {region("one", 0, 3)}, 0, true);
    QVERIFY(view.anyFolded());
    view.reset("0123456789", {}, {});
    QVERIFY(!view.anyFolded());
    QCOMPARE(view.text(), QString("0123456789"));
    view.reset("replacement", {}, {region("one", 0, 3)});
    QVERIFY(!view.anyFolded());
  }
};

QTEST_MAIN(LibraryCodeViewTests)
#include "LibraryCodeViewTests.moc"
