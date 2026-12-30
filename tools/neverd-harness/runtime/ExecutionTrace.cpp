//===- ExecutionTrace.cpp - Public execution record ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "ExecutionTrace.h"

#include "Config.h"
#include "models/ModelProfile.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QUuid>

namespace neverd::harness {
namespace {
struct Text {
  Q_DECLARE_TR_FUNCTIONS(neverd::harness::ExecutionTrace)
};

/// \p result as an execution row shows it: whole while small, else its
/// leading text, marked as cut, beside the evidence that keeps it whole.
QJsonValue resultPreview(const QJsonObject &result) {
  const QByteArray text = QJsonDocument(result).toJson(QJsonDocument::Indented);
  if (text.size() <= kMaxExecutionResultBytes)
    return result;
  QByteArray head = text.left(kMaxExecutionResultBytes);
  // Do not end inside a UTF-8 sequence.
  while (!head.isEmpty() && (uchar(head.back()) & 0xC0) == 0x80)
    head.chop(1);
  if (!head.isEmpty() && uchar(head.back()) >= 0xC0)
    head.chop(1);
  return QJsonObject{{"evidence_id", result["evidence_id"]},
                     {"truncated", true},
                     {"bytes", text.size()},
                     {"preview", QString::fromUtf8(head)}};
}
} // namespace

// Only the import confirmation reports a normal user choice this way.
// Preserve the structured denial in the result, including when replaying a log.
bool ExecutionTrace::declinedObjectAddition(const QString &tool,
                                            const QJsonObject &result) {
  return tool == "add_analysis_object" && result["error_code"] == "denied";
}

std::optional<qsizetype> ExecutionTrace::observe(const QJsonObject &event) {
  const auto kind = event["kind"].toString();
  if (kind == "tool_request") {
    const auto arguments = event["arguments"].toObject();
    const auto tool = event["tool"].toString();
    const auto nested = arguments["arguments"];
    const auto target =
        tool == "nd_query"
            ? (nested.isString()
                   ? QJsonDocument::fromJson(nested.toString().toUtf8())
                         .object()
                   : nested.toObject())
            : arguments;
    const QString key =
        event["agentId"].toString() + '/' + event["callId"].toString();
    const auto node = event["node"].toObject();
    const auto index = Rows.size();
    Calls.insert(key, index);
    Rows.append(QJsonObject{
        {"id", key},
        {"tool", tool},
        {"name", tool == "nd_query" ? arguments["tool"] : event["tool"]},
        {"objectId", node["objectId"]},
        {"label", node["label"]},
        {"depth", node["depth"]},
        {"address", target["address"]},
        {"state", "running"},
        {"arguments", arguments},
        {"startedAt", event["time"]},
        {"startMs", event["elapsedMs"]},
        {"elapsedMs", 0}});
    return index;
  }
  if (kind == "tool_result" || kind == "tool_skipped") {
    const QString key =
        event["agentId"].toString() + '/' + event["callId"].toString();
    const auto result = event["result"].toObject();
    if (!Calls.contains(key)) {
      Calls.insert(key, Rows.size());
      Rows.append(QJsonObject{{"id", key},
                              {"name", event["tool"]},
                              {"label", event["node"].toObject()["label"]},
                              {"startMs", event["elapsedMs"]}});
    }
    const auto index = Calls[key];
    auto row = Rows[index].toObject();
    const auto tool = row.value("tool").toString(event["tool"].toString());
    row["state"] = kind == "tool_skipped"                 ? "skipped"
                   : result["cancelled"].toBool()         ? "cancelled"
                   : declinedObjectAddition(tool, result) ? "skipped"
                   : result.contains("error") || result["isError"].toBool()
                       ? "failed"
                       : "succeeded";
    // Keep only the stable address of a completed delegation available for
    // a draft. Its answer can be much larger than the public preview.
    if (row["state"] == "succeeded" && (row["tool"] == "spawn_subagent" ||
                                        row["tool"] == "followup_subagent")) {
      const auto name = result["task_name"].toString();
      if (ProjectStore::validSubagentName(name) &&
          row["arguments"].toObject()["task_name"] == name) {
        row["taskName"] = name;
        row["taskSessionId"] = event["sessionId"].toString();
      }
    }
    row["result"] = resultPreview(result);
    row["evidenceId"] = result["evidence_id"];
    row["elapsedMs"] = qMax<qint64>(0, event["elapsedMs"].toInteger() -
                                           row["startMs"].toInteger());
    Rows[index] = row;
    return index;
  }
  if (kind == "user_input_applied") {
    Rows.append(
        QJsonObject{{"id", event["inputId"]},
                    {"kind", kind},
                    {"name", Text::tr("Follow-up instruction received")},
                    {"label", event["node"].toObject()["label"]},
                    {"state", "succeeded"},
                    {"arguments", QJsonObject{{"text", event["text"]}}}});
    return Rows.size() - 1;
  }
  return std::nullopt;
}
QVariantList ExecutionTrace::read(const Project &project, const QString &runId,
                                  QString &error) {
  if (QUuid(runId).isNull() ||
      QUuid(runId).toString(QUuid::WithoutBraces) != runId) {
    error = Text::tr("Invalid run identity.");
    return {};
  }
  QFile file(QDir(ProjectStore::stateDirectory(project))
                 .filePath("runs/" + runId + "/events.jsonl"));
  if (!file.open(QIODevice::ReadOnly)) {
    error = file.errorString();
    return {};
  }
  ExecutionTrace trace;
  while (!file.atEnd()) {
    const auto line = file.readLine(model_limits::kMaxResponseBytes + 1);
    QJsonParseError parse;
    const auto document = QJsonDocument::fromJson(line, &parse);
    if (line.size() > model_limits::kMaxResponseBytes ||
        parse.error != QJsonParseError::NoError || !document.isObject()) {
      error = Text::tr("Invalid or incomplete execution record.");
      return {};
    }
    trace.observe(document.object());
  }
  return trace.rows();
}
} // namespace neverd::harness
