//===- FixtureMcp.cpp - Disposable snapshot transport fixture -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>
#include <QUrlQuery>
#include <QtEndian>
#ifdef Q_OS_WIN
#include <fcntl.h>
#include <io.h>
#endif

namespace {
int nativeFixture(QFile &input, QFile &output) {
  auto send = [&](QJsonObject value) {
    const auto bytes = QJsonDocument(value).toJson(QJsonDocument::Compact);
    QByteArray frame(4, '\0');
    qToBigEndian<quint32>(bytes.size(), frame.data());
    output.write(frame + bytes);
    output.flush();
  };
  send({{"type", "hello"},
        {"protocol_major", 1},
        {"capabilities",
         QJsonArray{"annotation_set", "history", "save", "resolve"}}});
  QString path, mode, hash;
  QJsonObject modes;
  bool saved = false;
  while (!input.atEnd()) {
    const auto header = input.read(4);
    if (header.size() != 4)
      return 0;
    const auto size = qFromBigEndian<quint32>(header.constData());
    QByteArray body;
    while (body.size() < size) {
      const auto part = input.read(size - body.size());
      if (part.isEmpty())
        return 0;
      body += part;
    }
    const auto request = QJsonDocument::fromJson(body).object();
    const auto operation = request["operation"].toString();
    QJsonObject result{{"type", "response"},
                       {"protocol_major", 1},
                       {"request_id", request["request_id"]},
                       {"revision", "1"},
                       {"project_id", "fixture"},
                       {"status", "ok"}};
    QJsonObject payload;
    if (operation == "open") {
      auto progress = result;
      progress["status"] = "progress";
      send(progress);
      const auto asked = request["payload"].toObject();
      path = asked["path"].toString();
      QFile file(path);
      file.open(QIODevice::ReadOnly);
      const auto bytes = file.readAll();
      mode = QString::fromUtf8(bytes);
      hash = QString::fromLatin1(
          QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
      // The load choice, as the engine keeps it beside the input: a file
      // whose bytes begin with "arm" is a 32-bit ARM image, and a writing
      // open saves the function modes it is given once they load.
      const bool arm = mode.startsWith("arm");
      QFile choice(path + ".load");
      if (choice.open(QIODevice::ReadOnly))
        modes = QJsonDocument::fromJson(choice.readAll()).object();
      choice.close();
      QString refusal;
      if (asked.contains("arm_function_modes")) {
        const auto given = asked["arm_function_modes"].toObject();
        if (!given.isEmpty() && !arm)
          refusal = "ARM function mode hints require a 32-bit ARM image\n";
        else if (given.contains("0xbad"))
          refusal = "ARM function mode hint at 0xbad did not decode a "
                    "reachable instruction in the asserted mode\n";
        else if (!asked["read_only"].toBool() && mode.startsWith("arm-locked"))
          refusal = "Cannot acquire the sidecar writer lock: Permission "
                    "denied";
        if (refusal.isEmpty()) {
          modes = given;
          if (!asked["read_only"].toBool()) {
            const auto saved = QJsonDocument(modes).toJson();
            if (!choice.open(QIODevice::WriteOnly) ||
                choice.write(saved) != saved.size())
              return 9;
            choice.close();
          }
        }
      }
      if (!refusal.isEmpty()) {
        result["status"] = "error";
        result["error"] =
            QJsonObject{{"code", "load_failed"}, {"message", refusal}};
      } else {
        QJsonObject load{{"loader", "auto"}};
        if (!modes.isEmpty())
          load["arm_function_modes"] = modes;
        payload = {{"sha256", hash},
                   {"architecture", arm ? "arm" : "x86_64"},
                   {"load_options", load}};
      }
    } else if (operation == "disasm") {
      const auto at = request["payload"].toObject()["address"].toString();
      if (!modes.contains(at)) {
        result["status"] = "error";
        result["error"] = QJsonObject{
            {"code", "engine_error"},
            {"message", "unknown or conflicting instruction mode at address"}};
      } else if (modes[at] == "arm") {
        payload = {
            {"items", QJsonArray{QJsonObject{{"mnemonic", "push"},
                                             {"operands", "{r11, lr}"}},
                                 QJsonObject{{"mnemonic", "add"},
                                             {"operands", "r11, sp, #4"}}}}};
      } else {
        payload = {{"items", QJsonArray{QJsonObject{{"mnemonic", "bx"},
                                                    {"operands", "lr"}}}}};
      }
    } else if (operation == "resolve")
      payload = {{"address", "0x1000"}, {"name", "Fixture"}, {"comment", ""}};
    else if (operation == "history") {
      if (saved && mode == "history_wait") {
        QFile marker(path + ".verifying");
        if (!marker.open(QIODevice::WriteOnly))
          return 10;
        continue; // Leave the post-save history request outstanding.
      } else if (saved && mode == "history_invalid") {
        payload = {{"available", false}};
      } else if (saved) {
        result["status"] = "error";
        result["error"] = QJsonObject{{"message", "Injected receipt failure"}};
      } else
        payload = {{"source_sha256", hash},
                   {"cursor", 0},
                   {"total", 0},
                   {"available", true}};
    } else if (operation == "annotation_set") {
      QFile marker(path + ".accepted");
      marker.open(QIODevice::Append);
      marker.write("accepted\n");
      marker.close();
      if (mode == "lost_write")
        return 0;
    } else if (operation == "save") {
      saved = true;
      payload = {{"saved", true}};
    }
    result["payload"] = payload;
    send(result);
  }
  return 0;
}
} // namespace

int main(int argc, char **argv) {
  QCoreApplication app(argc, argv);
#ifdef Q_OS_WIN
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
#endif
  QFile input, output;
  input.open(stdin, QIODevice::ReadOnly | QIODevice::Unbuffered);
  output.open(stdout, QIODevice::WriteOnly | QIODevice::Unbuffered);
  if (!app.arguments().contains("--file"))
    return nativeFixture(input, output);
  const auto inputPath =
      app.arguments().value(app.arguments().indexOf("--file") + 1);
  const bool modules = inputPath.endsWith("module.bin");
  // Resource offsets count Unicode scalar values, not UTF-16 code units.
  const auto content = (QString::fromUcs4(U"\U0001F50D") +
                        QString(600000, QChar(0x7ed3)) + " snapshot end")
                           .toStdU32String();
  const auto total = static_cast<qsizetype>(content.size());
  bool created = false;
  while (!input.atEnd()) {
    const auto request = QJsonDocument::fromJson(input.readLine()).object();
    if (!request.contains("id"))
      continue;
    const auto method = request["method"].toString();
    QJsonObject result;
    if (method == "initialize") {
      // An input no loader takes fails as the engine words it, location
      // and line end included.
      if (inputPath.endsWith("unloadable.bin")) {
        output.write(
            QJsonDocument(
                QJsonObject{{"jsonrpc", "2.0"},
                            {"id", request["id"]},
                            {"error",
                             QJsonObject{{"code", -32000},
                                         {"message", "unknown binary format: " +
                                                         inputPath + "\n"}}}})
                .toJson(QJsonDocument::Compact) +
            '\n');
        output.flush();
        continue;
      }
      if (inputPath.endsWith("capabilities.bin")) {
        QFile asked(inputPath + ".capabilities");
        const auto capabilities =
            QJsonDocument(
                request["params"].toObject()["capabilities"].toObject())
                .toJson(QJsonDocument::Compact);
        if (!asked.open(QIODevice::WriteOnly) ||
            asked.write(capabilities) != capabilities.size())
          return 8;
      }
      result = {{"protocolVersion", "2025-06-18"}};
    } else if (method == "tools/list") {
      QJsonArray tools;
      const bool sourceOnly = inputPath.endsWith("source-only.bin");
      if (modules)
        tools.append(
            QJsonObject{{"name", "optimize_llvm_ir"},
                        {"annotations", QJsonObject{{"readOnlyHint", true}}}});
      for (const auto *name :
           {"read_cfg", "read_file_bytes", "read_decompilation", "list_xrefs",
            "list_imports", "find_string_references", "list_call_tree"}) {
        QJsonObject tool{{"name", name},
                         {"inputSchema", QJsonObject{{"type", "object"}}},
                         {"annotations", QJsonObject{{"readOnlyHint", true}}}};
        if (sourceOnly && tool["name"] == "read_decompilation") {
          const QJsonObject representation{{"type", "string"},
                                           {"enum", QJsonArray{"source", "c"}}};
          tool["inputSchema"] = QJsonObject{
              {"type", "object"},
              {"properties", QJsonObject{{"representation", representation}}}};
        }
        tools.append(tool);
      }
      result = {{"tools", tools}};
    } else if (modules && method == "tools/call") {
      const auto params = request["params"].toObject();
      const auto args = params["arguments"].toObject();
      QJsonObject report;
      if (params["name"] == "read_decompilation") {
        report = {{"revision", "7"},
                  {"representation", "llvm"},
                  {"offset", 0},
                  {"complete", args["address"] != "partial"},
                  {"text", "define i64 @f() {\n  ret i64 1\n}\n"}};
      } else if (params["name"] == "optimize_llvm_ir") {
        // Echo the provider request; only the Harness understands evidence.
        report = args;
      } else {
        return 9;
      }
      const auto text = QJsonDocument(report).toJson(QJsonDocument::Compact);
      result = {{"content",
                 QJsonArray{QJsonObject{{"type", "text"},
                                        {"text", QString::fromUtf8(text)}}}}};
    } else if (method == "tools/call" &&
               request["params"].toObject()["name"] == "read_file_bytes") {
      const auto args = request["params"].toObject()["arguments"].toObject();
      QFile object(
          app.arguments().value(app.arguments().indexOf("--file") + 1));
      bool ok;
      auto offset = args["file_offset"].toString().toLongLong(&ok, 16);
      if (!ok || !object.open(QIODevice::ReadOnly) || !object.seek(offset))
        return 2;
      const auto data = object.read(args["size"].toInt());
      // A provider that does not say it names files locates the input.
      const auto text =
          QJsonDocument(QJsonObject{{"data", QString::fromLatin1(data.toHex())},
                                    {"revision", "1"},
                                    {"path", object.fileName()}})
              .toJson(QJsonDocument::Compact);
      result = {{"content",
                 QJsonArray{QJsonObject{{"type", "text"},
                                        {"text", QString::fromUtf8(text)}}}}};
    } else if (method == "tools/call" &&
               request["params"].toObject()["name"] == "read_decompilation") {
      const auto args = request["params"].toObject()["arguments"].toObject();
      const auto requested = args["address"].toString();
      // A function whose ARM or Thumb mode the image does not record: the
      // refusal as the tools word it for an agent.
      if (requested == "mode_fixture" || requested == "bare_mode_fixture") {
        // A function the engine names, or bytes at a bare address.
        QJsonObject error{{"code", "instruction_mode_unknown"},
                          {"message", "unknown or conflicting instruction "
                                      "mode at address."}};
        if (requested == "mode_fixture") {
          error["function"] = "0x1000";
          error["message"] = "ARM/Thumb mode cannot be established for "
                             "function at 0x1000.";
        }
        const QJsonObject refusal{
            {"revision", "1"}, {"status", "error"}, {"error", error}};
        result = {{"content",
                   QJsonArray{QJsonObject{
                       {"type", "text"},
                       {"text", QString::fromUtf8(QJsonDocument(refusal).toJson(
                                    QJsonDocument::Compact))}}}},
                  {"isError", true}};
        output.write(QJsonDocument(QJsonObject{{"jsonrpc", "2.0"},
                                               {"id", request["id"]},
                                               {"result", result}})
                         .toJson(QJsonDocument::Compact) +
                     '\n');
        output.flush();
        continue;
      }
      const bool countReads = inputPath.endsWith("source-count.bin");
      if (countReads) {
        QFile reads(inputPath + ".reads");
        if (!reads.open(QIODevice::WriteOnly | QIODevice::Append) ||
            reads.write("read\n") != 5)
          return 7;
      }
      const bool brief = requested == "brief_fixture" || requested == "0x1100";
      const int prelude = countReads && brief ? 2 : 0;
      const auto body = QString("int transform(int x) {\n") +
                        QString("  /* implementation */\n")
                            .repeated(requested == "brief_fixture" ? 0 : 12) +
                        "  return x + 37;\n}";
      const auto address = requested.startsWith("0x")     ? requested
                           : requested == "stale_fixture" ? "0x2000"
                                                          : "0x1000";
      if ((requested == "0x1100" || requested == "0x3000") &&
          args["expected_revision"] != "function-r1")
        return 5;
      const auto header =
          QJsonDocument(
              QJsonObject{
                  {"address", address},
                  {"revision",
                   requested == "0x3000" ? "function-r2" : "function-r1"},
                  {"representation", "c"},
                  {"offset", prelude},
                  {"prelude_lines", prelude},
                  {"total_lines", brief ? prelude + body.count('\n') + 1 : 56},
                  {"next_offset", brief ? QJsonValue() : QJsonValue(50)},
                  {"complete", brief}})
              .toJson(QJsonDocument::Compact);
      const auto text = QString::fromUtf8(header) + '\n' + body;
      result = {{"content",
                 QJsonArray{QJsonObject{{"type", "text"}, {"text", text}}}}};
    } else if (method == "tools/call" && request["params"].toObject()["name"] ==
                                             "find_string_references") {
      const auto args = request["params"].toObject()["arguments"].toObject();
      const auto filter = args["filter"].toString();
      if ((filter == "trace" || filter == "missing" || filter == "stale") &&
          args["expected_revision"] != "strings-r1")
        return 4;
      QJsonArray rows;
      if (filter != "missing")
        rows.append(QJsonArray{"0x1020", "fixture", "offset", "TRACE_MODE",
                               QJsonValue(), "0x1000"});
      if (filter == "anchors")
        rows.append(QJsonArray{"0x1110", "display", "offset", "TRACE_MODE",
                               QJsonValue(), "0x1100"});
      const bool hasMore = filter == "trace";
      if (hasMore)
        rows.append(QJsonArray{"0x1030", "fixture", "offset", "trace help",
                               QJsonValue(), "0x1000"});
      const auto text =
          QJsonDocument(
              QJsonObject{
                  {"revision", filter == "anchors" ? "function-r1"
                               : filter == "stale" ? "strings-r2"
                                                   : "strings-r1"},
                  {"complete", !hasMore},
                  {"total", rows.size() + int(hasMore)},
                  {"offset", args["offset"].toInteger()},
                  {"next_offset",
                   hasMore ? QJsonValue(rows.size()) : QJsonValue()},
                  {"columns", QJsonArray{"address", "function", "kind", "text",
                                         "via", "function_address"}},
                  {"rows", rows}})
              .toJson(QJsonDocument::Compact);
      result = {{"content",
                 QJsonArray{QJsonObject{{"type", "text"},
                                        {"text", QString::fromUtf8(text)}}}}};
    } else if (method == "tools/call" &&
               request["params"].toObject()["name"] == "list_imports") {
      const auto args = request["params"].toObject()["arguments"].toObject();
      const auto offset = args["offset"].toInteger();
      const auto text = QJsonDocument(QJsonObject{{"revision", "imports-r1"},
                                                  {"complete", true},
                                                  {"total", 0},
                                                  {"offset", offset},
                                                  {"next_offset", QJsonValue()},
                                                  {"modules", QJsonObject{}}})
                            .toJson(QJsonDocument::Compact);
      result = {{"content",
                 QJsonArray{QJsonObject{{"type", "text"},
                                        {"text", QString::fromUtf8(text)}}}}};
    } else if (method == "tools/call" &&
               request["params"].toObject()["name"] == "list_call_tree") {
      const auto args = request["params"].toObject()["arguments"].toObject();
      const auto entry = args["function"].toString();
      if (args["max_depth"].toInt() != 1 ||
          (entry != "0x1000" && entry != "0x1100"))
        return 6;
      const auto header = QJsonDocument(QJsonObject{{"revision", "function-r1"},
                                                    {"direction", "callees"},
                                                    {"complete", true}})
                              .toJson(QJsonDocument::Compact);
      result = {{"content", QJsonArray{QJsonObject{
                                {"type", "text"},
                                {"text", QString::fromUtf8(header) +
                                             "\n  display (0x1100)"}}}}};
    } else if (method == "tools/call" &&
               request["params"].toObject()["name"] == "list_xrefs") {
      const auto args = request["params"].toObject()["arguments"].toObject();
      const auto address = args["address"].toString();
      if (args["expected_revision"] != "function-r1" ||
          args["direction"] != "to" ||
          (address != "0x1000" && address != "0x1100" && address != "0x2000"))
        return 3;
      const auto revision = address == "0x2000" ? "function-r2" : "function-r1";
      const auto text =
          QJsonDocument(
              QJsonObject{{"revision", revision},
                          {"complete", true},
                          {"columns", QJsonArray{"from", "kind", "location"}},
                          {"rows", QJsonArray{QJsonValue(QJsonArray{
                                       "0x1010", "call", "caller"})}}})
              .toJson(QJsonDocument::Compact);
      result = {{"content",
                 QJsonArray{QJsonObject{{"type", "text"},
                                        {"text", QString::fromUtf8(text)}}}}};
    } else if (method == "tools/call") {
      created = true;
      result = {{"structuredContent",
                 QJsonObject{{"resource_uri", "neverd://result/1"},
                             {"revision", "r1"},
                             {"total_characters", total}}},
                {"content", QJsonArray{QJsonObject{{"type", "resource_link"},
                                                   {"uri", "neverd://result/1"},
                                                   {"name", "snapshot"}}}}};
    } else if (method == "resources/read") {
      if (!created) {
        output.write(
            QJsonDocument(
                QJsonObject{
                    {"jsonrpc", "2.0"},
                    {"id", request["id"]},
                    {"error",
                     QJsonObject{
                         {"code", -32000},
                         {"message",
                          "Snapshot does not belong to this process."}}}})
                .toJson(QJsonDocument::Compact) +
            '\n');
        output.flush();
        continue;
      }
      const QUrlQuery query(
          QUrl(request["params"].toObject()["uri"].toString()));
      const auto offset = query.queryItemValue("offset").toLongLong();
      const auto text = content.substr(offset, 32768);
      const auto next = offset + static_cast<qsizetype>(text.size());
      QJsonObject page{{"offset", offset},
                       {"total_characters", total},
                       {"revision", "r1"},
                       {"text", QString::fromStdU32String(text)},
                       {"complete", next == total},
                       {"next_offset", next}};
      if (offset == 32768 && inputPath.endsWith("gap.bin"))
        page["next_offset"] = next + 1;
      if (offset == 32768 && inputPath.endsWith("short.bin"))
        page["complete"] = true;
      result = {{"contents",
                 QJsonArray{QJsonObject{
                     {"text", QString::fromUtf8(QJsonDocument(page).toJson(
                                  QJsonDocument::Compact))}}}}};
    }
    output.write(QJsonDocument(QJsonObject{{"jsonrpc", "2.0"},
                                           {"id", request["id"]},
                                           {"result", result}})
                     .toJson(QJsonDocument::Compact) +
                 '\n');
    output.flush();
  }
  return 0;
}
