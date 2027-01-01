//===- TerminalExecution.cpp - Tool calls and response statistics --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read one turn's saved trace. Reusing a result never repeats its call.

#include "TerminalScreen.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <utility>

namespace neverd::harness::terminal {
namespace {

QString duration(const QVariant &value) {
  if (value.isNull())
    return QStringLiteral("—");
  const auto ms = value.toLongLong();
  return ms < 1000 ? QString::number(ms) + " ms"
                   : guiText("ExecutionView", "%1 s")
                         .arg(QLocale().toString(ms / 1000.0, 'f', 2));
}

QString timing(const QVariantMap &turn, const char *key) {
  const auto count = [&](const char *name) -> QString {
    if (turn.value(name).isNull())
      return QStringLiteral("—");
    QString prefix;
    if (turn.value("incomplete").toBool())
      prefix += "≥";
    if (turn.value("estimated").toBool())
      prefix += "≈";
    return prefix + QLocale().toString(turn.value(name).toLongLong());
  };
  return guiText("TurnUsageLabel", "%1 in / %2 out · %3 elapsed")
      .arg(count("input"), count("output"), duration(turn.value(key)));
}

QString cacheUsage(const QVariantMap &turn) {
  const auto hits = turn.value("cached").toLongLong();
  const auto input = turn.value("input").toLongLong();
  if (turn.value("cached").isNull() || hits < 0 || hits > input)
    return guiText("TurnUsageLabel", "Cache unavailable");
  const auto count = QLocale().toString(hits);
  if (turn.value("cacheIncomplete").toBool())
    return guiText("TurnUsageLabel", "Cache hits %1 (partial)").arg(count);
  if (!input)
    return guiText("TurnUsageLabel", "Cache unavailable");
  const auto percent = 100.0 * hits / input;
  return guiText("TurnUsageLabel", "Cache hits %1 (%2%)")
      .arg(count,
           QLocale().toString(percent, 'f', percent == int(percent) ? 0 : 1));
}

QString decisionText(const QVariantMap &decision) {
  const auto reason = field(decision, "reason");
  const auto level = field(decision, "level");
  if (reason == "judge") {
    if (level == "low")
      return guiText("TurnUsageLabel", "Model assessment: mechanical task");
    if (level == "high")
      return guiText("TurnUsageLabel", "Model assessment: complex task");
    return guiText("TurnUsageLabel", "Model assessment: routine reasoning");
  }
  if (reason == "manual")
    return guiText("TurnUsageLabel", "Manual selection");
  if (reason == "steer")
    return guiText("TurnUsageLabel", "Revising current draft");
  if (reason == "recovery")
    return guiText("TurnUsageLabel", "Reply recovery");
  if (reason == "short")
    return guiText("TurnUsageLabel", "Short opening message");
  if (reason == "direct")
    return guiText("TurnUsageLabel", "Direct text transformation");
  if (reason == "deep")
    return guiText("TurnUsageLabel", "Explicit request for deep reasoning");
  if (reason == "fallback")
    return guiText("TurnUsageLabel",
                   "No valid assessment; using local fallback");
  if (reason == "history")
    return guiText("TurnUsageLabel", "Historical task feedback");
  if (reason == "chat")
    return guiText("TurnUsageLabel", "Conversation or longer request");
  if (reason == "complex")
    return guiText("TurnUsageLabel", "Complex or multi-part question");
  if (reason == "context")
    return guiText("TurnUsageLabel",
                   "Follow-up to complex or summarized context");
  if (reason == "analysis")
    return guiText("TurnUsageLabel", "Analysis or structured task");
  if (reason == "correction")
    return guiText("TurnUsageLabel", "Correction needed");
  if (reason == "read")
    return guiText("TurnUsageLabel", "Explicit project file read");
  if (reason == "tool")
    return guiText("TurnUsageLabel", "One tool result");
  if (reason == "tools")
    return guiText("TurnUsageLabel", "Multiple tool results");
  if (reason == "object_declined")
    return guiText("TurnUsageLabel", "Object addition declined");
  if (reason == "failure")
    return guiText("TurnUsageLabel", "Tool failure");
  return {};
}

QStringList phaseDetails(const QVariantMap &phases) {
  QStringList lines;
  qint64 queue = 0, body = 0;
  bool streaming = false, partial = false;
  for (const auto &key : QStringList{"judge", "answer", "summary", "retry"}) {
    const auto part = phases.value(key).toMap();
    queue += part.value("queueMs").toLongLong();
    if ((key == "answer" || key == "retry") && !part.value("bodyMs").isNull()) {
      body += part.value("bodyMs").toLongLong();
      streaming = true;
    }
  }
  auto add = [&](const QString &label, const QVariantMap &part) {
    if (part.isEmpty())
      return;
    partial |=
        part.value("estimated").toBool() || part.value("incomplete").toBool();
    lines << label + " ×" + field(part, "requests") + "  ·  " +
                 timing(part, "ms");
  };
  add(guiText("TurnUsageLabel", "Effort check"), phases.value("judge").toMap());
  add(guiText("TurnUsageLabel", "Answer"), phases.value("answer").toMap());
  add(guiText("TurnUsageLabel", "Brief replies"),
      phases.value("commentary").toMap());
  add(guiText("TurnUsageLabel", "Summary"), phases.value("summary").toMap());
  add(guiText("TurnUsageLabel", "Retry"), phases.value("retry").toMap());
  add(guiText("TurnUsageLabel", "Background summary"),
      phases.value("background").toMap().value("summary").toMap());
  if (!lines.isEmpty())
    lines.prepend(guiText("TurnUsageLabel",
                          "Queue %1 · First text %2 · Body %3 · Retry wait %4")
                      .arg(duration(queue),
                           duration(phases.value("firstTextMs")),
                           streaming ? duration(body) : QStringLiteral("—"),
                           duration(phases.value("retryWaitMs", 0))));
  if (phases.value("prepared").toBool())
    lines << guiText("TurnUsageLabel", "Prepared summary used");
  if (partial)
    lines << guiText("TurnUsageLabel",
                     "— unavailable · ≈ estimated · ≥ partial");
  return lines;
}

QString json(const QVariant &value) {
  return QString::fromUtf8(QJsonDocument::fromVariant(value).toJson())
      .trimmed();
}

// Keep the same fields as ExecutionView.callInfo, including any truncation
// metadata the runtime puts in its preview. Do not copy internal session IDs.
QVariantMap callInfo(const QVariantMap &row) {
  QVariantMap data;
  for (const auto *key : {"name", "tool", "label", "address", "state",
                          "elapsedMs", "arguments", "result"})
    if (row.contains(key))
      data.insert(key, row.value(key));
  return data;
}

QString failureReason(const QVariantMap &row) {
  const auto result = row.value("result").toMap();
  const auto error = result.value("error");
  auto reason = error.toString();
  if (reason.isEmpty())
    reason = field(error.toMap(), "message");
  if (reason.isEmpty())
    reason = field(result, "message");
  return reason.trimmed().section('\n', 0, 0).trimmed();
}

QString callState(const QString &state) {
  if (state == "queued")
    return guiText("ExecutionView", "Queued");
  if (state == "succeeded")
    return guiText("ExecutionView", "Done");
  if (state == "failed")
    return guiText("ExecutionView", "Failed");
  if (state == "cancelled")
    return guiText("ExecutionView", "Stopped");
  if (state == "skipped")
    return guiText("ExecutionView", "Skipped");
  if (state == "running")
    return guiText("ExecutionView", "Running");
  return state;
}
} // namespace

void WorkspaceScreen::execution(const QString &run, bool failedOnly) {
  const auto calls = Client.execution(run);
  const auto title = guiText("ExecutionView", "Execution");
  if (calls.isEmpty()) {
    reader(title, guiText("ExecutionView", "No tool calls in this round yet."));
    return;
  }
  QVariantList failures;
  for (const auto &item : calls) {
    const auto row = item.toMap();
    if (field(row, "state") == "failed")
      failures << callInfo(row);
  }
  failedOnly &= !failures.isEmpty();
  picker(title + "  ·  " + QString::number(calls.size()) +
         (failures.isEmpty() ? QString{}
                             : "    " + guiText("ExecutionView", "Failed") +
                                   " " + QString::number(failures.size())));
  if (!failures.isEmpty()) {
    choose(failedOnly ? guiText("ExecutionView", "Clear filter")
                      : guiText("ExecutionView", "Show failed calls only"),
           [this, run, failedOnly] { execution(run, !failedOnly); });
    choose(guiText("ExecutionView", "Copy failed calls"),
           [this, failures, run, failedOnly] {
             copyText(json(failures));
             Back = [this, run, failedOnly] { execution(run, failedOnly); };
           });
  }
  for (const auto &item : calls) {
    const auto row = item.toMap();
    const auto state = field(row, "state");
    if (failedOnly && state != "failed")
      continue;
    const auto arguments = row.value("arguments").toMap();
    QStringList names{callState(state), field(row, "name"), field(row, "tool"),
                      field(row, "address"), field(arguments, "path")};
    if (state == "failed")
      names << failureReason(row);
    names << field(row, "label") << duration(row.value("elapsedMs"));
    names.removeAll({});
    names.removeDuplicates();
    const auto name = names.join("  ·  ");
    choose(name, [this, row, run, failedOnly] {
      callDetails(row, [this, run, failedOnly] { execution(run, failedOnly); });
    });
  }
}

void WorkspaceScreen::callDetails(QVariantMap row, Action back) {
  const auto id = field(row, "evidenceId");
  const auto data = callInfo(row);
  const auto result = row.value("result").toMap();
  const auto arguments = row.value("arguments").toMap();
  const auto name = callState(field(row, "state")) + "  ·  " +
                    field(row, "tool") + "  ·  " +
                    duration(row.value("elapsedMs"));
  const auto restore = [this, row, back] { callDetails(row, back); };
  const auto copy = [this, data, restore] {
    copyText(json(data));
    Back = restore;
  };
  QString body;
  if (!field(arguments, "question").isEmpty() &&
      !field(result, "advice").isEmpty())
    body = field(arguments, "question") + "\n\n" + field(result, "model") +
           "\n" + field(result, "advice");
  else
    body = json(QVariantMap{{"arguments", row.value("arguments")},
                            {"result", row.value("result")}});
  const auto label = guiText("ExecutionView", "Copy tool call");
  if (!id.isEmpty()) {
    details(name, body, guiText("ExecutionView", "Evidence"),
            [this, id] { readEvidence(id); });
    ReaderKeys.push_back({Event::CtrlY, "Ctrl-Y " + label, copy});
  } else
    details(name, body, label, copy);
  const auto task = field(row, "taskName");
  const auto session = isSide() ? SideId : SessionId;
  if (!task.isEmpty() && !ProjectId.isEmpty() &&
      row.contains("taskSessionId") && field(row, "taskSessionId") == session &&
      Client.toolAccess() == "full") {
    ReaderKeys.push_back(
        {Event::CtrlB,
         "Ctrl-B " + guiText("ExecutionView", "Follow up in draft"),
         [this, task, session, restore] {
           // Only the recorded task identity in the current session can
           // offer a follow-up, never a name found in arbitrary tool text.
           if (session != (isSide() ? SideId : SessionId) ||
               Client.toolAccess() != "full")
             return;
           const auto quoted =
               QJsonDocument(QJsonArray{task}).toJson(QJsonDocument::Compact);
           const auto address =
               "followup_subagent(task_name=" +
               QString::fromUtf8(quoted.mid(1, quoted.size() - 2)) + ")";
           const auto prompt =
               guiText("ExecutionView", "Continue with %1:").arg(address) + " ";
           confirm(
               guiText("ExecutionView", "Follow up in draft"), prompt,
               [this, prompt] { insertPrompt(prompt); }, restore);
         }});
  }
  Back = std::move(back);
}

void WorkspaceScreen::usageView(const QVariantMap &turn) {
  const auto title = guiText("TurnUsageLabel", "Timing and usage");
  QStringList lines{timing(turn, "elapsedMs")};
  if (turn.contains("cached") || turn.contains("cacheIncomplete"))
    lines << cacheUsage(turn);
  const auto effort = turn.value("effort").toMap();
  const auto level = field(effort, "level");
  if (!level.isEmpty()) {
    const auto value = level == "default"
                           ? guiText("TurnUsageLabel", "Provider default")
                           : effortName(level);
    QStringList fields{guiText("ModelSettings", "Reasoning effort"), value,
                       decisionText(effort)};
    fields.removeAll({});
    lines << fields.join("  ·  ");
  }
  const auto phases = phaseDetails(turn.value("phases").toMap());
  if (!phases.isEmpty())
    lines << "" << phases;
  details(title, lines.join('\n'), guiText("ExecutionView", "Details"),
          [this, title, turn] {
            reader(title, json(turn));
            Back = [this, turn] { usageView(turn); };
          });
}

} // namespace neverd::harness::terminal
