//===- TerminalResearch.cpp - Research workspace -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Navigate goals, evidence-linked research notes and explicitly scoped memory.

#include "TerminalActivity.h"
#include "TerminalScreen.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocale>

namespace neverd::harness::terminal {

QString goalStatus(const QVariantMap &goal) {
  const auto status = field(goal, "status");
  if (goal.value("reviewing").toBool())
    return guiText("GoalStrip", "Reviewing completion");
  if (status == "active") {
    if (goal.value("stalledRounds").toInt() > 0)
      return guiText("GoalStrip", "No new evidence · %1/%2")
          .arg(field(goal, "stalledRounds"), field(goal, "stallLimit"));
    return guiText("GoalStrip", "In progress");
  }
  if (status == "paused")
    return guiText("GoalStrip", "Paused");
  if (status == "completed")
    return guiText("GoalStrip", "Completed");
  if (status == "blocked")
    return guiText("GoalStrip", "Needs attention");
  if (status == "budget_exhausted")
    return guiText("GoalStrip", "Budget used up");
  if (status == "round_limit")
    return guiText("GoalStrip", "Round limit reached");
  if (status == "interrupted")
    return guiText("GoalStrip", "Last run interrupted");
  if (status == "failed")
    return guiText("GoalStrip", "Run failed");
  return guiText("GoalStrip", "Goal");
}

QString goalProgress(const QVariantMap &goal) {
  if (field(goal, "id").isEmpty())
    return {};
  const auto budget = goal.value("tokenBudget").toLongLong();
  const auto status =
      budget > 0
          ? guiText("GoalStrip", "%1  ·  Round %2 of %3  ·  %4%5 / %6 tokens")
          : guiText("GoalStrip", "%1  ·  Round %2 of %3  ·  %4%5 tokens");
  auto used = status.arg(
      goalStatus(goal), field(goal, "rounds"), field(goal, "roundLimit"),
      goal.value("estimated").toBool() ? "~" : "",
      QLocale().toString(goal.value("usedTokens").toLongLong()));
  return budget > 0 ? used.arg(QLocale().toString(budget)) : used;
}

namespace {
QString describeGoal(const QVariantMap &state) {
  QStringList summary{
      field(state, "objective"),
      goalProgress(state),
      guiText("GoalEditor", "Completion review · %1/%2")
          .arg(field(state, "reviewCount"), field(state, "reviewLimit")),
      field(state, "summary"),
      field(state, "reviewNote"),
      field(state, "error")};
  if (!field(state, "evidence").isEmpty())
    summary << guiText("GoalEditor", "Recorded evidence") + "\n" +
                   field(state, "evidence");
  if (!field(state, "nextStep").isEmpty())
    summary
        << guiText("GoalEditor", "Next step: %1").arg(field(state, "nextStep"));
  if (state.value("estimated").toBool() &&
      field(state, "status") == "budget_exhausted")
    summary << guiText(
        "GoalStrip",
        "The budget includes estimates. Check actual usage with the provider.");
  summary.removeAll({});
  return summary.join("\n\n");
}
} // namespace

void WorkspaceScreen::researchCommands() {
  command(
      "research", guiText("Main", "Research log"), [this] { research(); },
      "log plan questions steps");
  if (!isSide())
    command("goal", guiText("GoalEditor", "Persistent goal"),
            [this] { goal(Argument); });
  command("memory", guiText("WorkspaceSettings", "Memory"),
          [this] { memory(); });
  command("experts", guiText("ExpertTeam", "Expert team"),
          [this] { experts(); });
  command("batch", guiText("ExpertTeam", "Batch scripts"),
          [this] { batchOptions(); });
}

void WorkspaceScreen::research() {
  const auto plan = Client.researchPlan(isSide());
  picker(guiText("Main", "Research log") + "  ·  " +
         (isSide() ? guiText("ResearchView", "Current side chat")
                   : guiText("ResearchView", "Main conversation")));
  if (!isSide())
    choose(guiText("GoalEditor", "Persistent goal"), [this] { goal(); });
  const QMap<QString, QString> stages{
      {"pending", guiText("ResearchView", "Not started")},
      {"in_progress", guiText("ResearchView", "In progress")},
      {"completed", guiText("ResearchView", "Completed")},
      {"blocked", guiText("ResearchView", "Blocked")}};
  const auto steps = plan.value("steps").toList();
  for (const auto &entry : steps) {
    const auto row = entry.toMap();
    const auto status = field(row, "status");
    const auto title =
        stages.value(status, status) + "  ·  " + field(row, "title");
    choose(title, [this, row, title] {
      auto ids = row.value("evidence_ids").toStringList();
      auto text = field(row, "summary");
      if (ids.isEmpty())
        reader(title,
               text + "\n\n" +
                   guiText("ResearchView",
                           "No NeverD evidence is attached to this step."));
      else
        details(title, text + "\n" + ids.join("\n"),
                TerminalText::tr("Evidence"), [this, ids] {
                  picker(TerminalText::tr("Evidence"));
                  for (const auto &id : ids)
                    choose(guiText("ResearchView", "Evidence · %1").arg(id),
                           [this, id] { readEvidence(id); });
                  Back = [this] { research(); };
                });
      Back = [this] { research(); };
    });
  }
  const auto questions = plan.value("questions").toStringList();
  auto title = guiText("ResearchView", "Open questions");
  choose(title + "  ·  " + QString::number(questions.size()),
         [this, title, questions] {
           reader(title, questions.empty()
                             ? guiText("ResearchView", "Nothing recorded yet")
                             : questions.join("\n\n"));
           Back = [this] { research(); };
         });
  choose(guiText("Main", "Analysis progress"), [this] { activity(); });
  choose(guiText("ExpertTeam", "Expert team"), [this] { experts(); });
  choose(guiText("ReviewView", "Refresh"), [this] {
    Client.refreshResearch();
    research();
  });
}

void WorkspaceScreen::goal(QString objective) {
  const auto state = Client.goal();
  const bool exists = !field(state, "id").isEmpty();
  const bool edit = exists && field(state, "status") != "completed" &&
                    !state.value("reviewLimitReached").toBool();
  const auto title = guiText("GoalEditor", "Persistent goal");
  auto open = [this, state, title, objective](bool update) {
    const auto button = update ? guiText("GoalEditor", "Save and resume")
                               : guiText("GoalEditor", "Start goal");
    QVariantMap defaults{
        {"objective",
         objective.isEmpty() && update ? field(state, "objective") : objective},
        {"tokenBudget",
         state.value(update ? "tokenBudget" : "defaultTokenBudget")
             .toLongLong()},
        {"roundLimit",
         state.value(update ? "roundLimit" : "defaultRoundLimit").toInt()}};
    options(
        {title,
         defaults,
         {{"objective",
           guiText("GoalEditor",
                   "Describe the expected outcome and when it is complete…"),
           {},
           {},
           true},
          {"tokenBudget", guiText("GoalEditor", "Total token budget") +
                              "  ·  0 = " + guiText("GoalEditor", "Unlimited")},
          {"roundLimit", guiText("GoalEditor", "Maximum rounds")}},
         button,
         [this, update, button, state](const QVariantMap &data) {
           const auto text = field(data, "objective").trimmed();
           const auto rounds = data.value("roundLimit").toInt();
           const auto budget = data.value("tokenBudget").toLongLong();
           if (text.isEmpty()) {
             Feedback = guiText(
                 "GoalEditor",
                 "Describe the expected outcome and when it is complete…");
             return;
           }
           auto summary = QStringList{
               text,
               guiText("GoalEditor", "Total token budget") + "  ·  " +
                   (budget ? QString::number(budget)
                           : guiText("GoalEditor", "Unlimited")),
               guiText("GoalEditor", "Maximum rounds") + "  ·  " +
                   QString::number(rounds),
               guiText("GoalEditor",
                       "Completion is checked in a separate request. The goal "
                       "pauses after %1 rounds without new evidence.")
                   .arg(field(state, "stallLimit"))};
           confirm(
               button, summary.join("\n\n"),
               [this, text, budget, rounds, update] {
                 if (update ? Client.updateGoal(text, budget, rounds)
                            : Client.startGoal(text, budget, rounds))
                   chat();
               },
               [this] { showOptions(); });
         },
         [this] { chat(); }});
  };
  if (!exists || !objective.isEmpty()) {
    open(edit);
    return;
  }
  picker(title + "  ·  " + goalStatus(state));
  choose(guiText("GoalEditor", "Current progress") + "  ·  " +
             field(state, "objective"),
         [this, title, state] {
           reader(title, describeGoal(state));
           Back = [this] { goal(); };
         });
  if (field(state, "status") == "active")
    choose(guiText("GoalEditor", "Pause goal"), [this] {
      Client.pauseGoal();
      chat();
    });
  if (Client.running())
    return;
  if (edit) {
    choose(guiText("GoalEditor", "Save and resume"), [open] { open(true); });
    const auto budget = state.value("tokenBudget").toLongLong();
    const bool needsLimits =
        field(state, "status") == "budget_exhausted" ||
        (budget > 0 && state.value("usedTokens").toLongLong() >= budget) ||
        state.value("rounds").toInt() >= state.value("roundLimit").toInt();
    if (field(state, "status") != "active" && !needsLimits)
      choose(guiText("GoalStrip", "Resume"), [this, state] {
        confirm(
            guiText("GoalStrip", "Resume"), describeGoal(state),
            [this] {
              if (Client.resumeGoal())
                chat();
            },
            [this] { goal(); });
      });
  }
  choose(guiText("GoalEditor", "Start new goal"), [open] { open(false); });
}

void WorkspaceScreen::memory() {
  Client.refreshMemory();
  picker(guiText("WorkspaceSettings", "Memory"));
  choose(guiText("MemoryView", "Project memory") + "  ·  " +
             QString::number(Client.projectMemory().size()),
         [this] { memoryEntries({}, Client.projectMemory(), false); });
  for (const auto &entry : Client.activeProject().value("objects").toList()) {
    auto row = entry.toMap();
    choose(guiText("MemoryView", "%1 · Object memory").arg(field(row, "name")),
           [this, id = field(row, "id")] {
             Client.selectObject(id);
             Client.refreshMemory();
             memoryEntries(id, Client.memory(), false);
           });
  }
  choose(guiText("WorkspaceSettings", "Memory") + "  ·  " +
             (Client.useMemory() ? guiText("MemoryView", "Recall on")
                                 : guiText("MemoryView", "Recall off")) +
             "  ·  " +
             (Client.generateMemory()
                  ? guiText("MemoryView", "Auto-organize on")
                  : guiText("MemoryView", "Auto-organize off")),
         [this] { workspaceAccess(); });
  if (!Client.memoryWorking()) {
    const auto label = guiText(
        "MemoryView", "Organize pending records now and retry failed ones");
    choose(label, [this, label] {
      confirm(
          label,
          guiText("MemoryView",
                  "After a task ends, memory is organized while idle and "
                  "recalled for related questions later."),
          [this] {
            Client.organizeMemory(true);
            chat();
          },
          [this] { memory(); });
    });
  }
  choose(guiText("ReviewView", "Refresh") + "  ·  " + Client.memoryStatus(),
         [this] { memory(); });
}

void WorkspaceScreen::memoryEntries(QString object, QVariantList entries,
                                    bool shared) {
  const auto title =
      shared ? guiText("MemoryView", "From other projects · Read-only")
      : object.isEmpty() ? guiText("MemoryView", "Project memory")
                         : guiText("MemoryView", "%1 · Object memory")
                               .arg(field(Client.selectedObject(), "name"));
  picker(title);
  Back = [this] { memory(); };
  if (!shared) {
    auto create = object.isEmpty() ? guiText("Main", "Add project memory")
                                   : guiText("Main", "Add object memory");
    choose(create, [this, create, object] {
      edit(create, {}, [this, object](const QString &text) {
        if (!text.trimmed().isEmpty() && Client.addMemory(object, text)) {
          Client.refreshMemory();
          memoryEntries(object,
                        object.isEmpty() ? Client.projectMemory()
                                         : Client.memory(),
                        false);
        }
        return false;
      });
      Back = [this] { memory(); };
    });
  }
  for (const auto &item : entries) {
    const auto row = item.toMap();
    auto label = field(row, "text").simplified();
    if (!field(row, "sourceProject").isEmpty())
      label = field(row, "sourceProject") + "  ·  " + label;
    if (row.value("conflict").toBool())
      label =
          guiText("MemoryView", "%1 · Conflict needs confirmation").arg(label);
    else if (row.value("superseded").toBool())
      label = guiText("MemoryView", "%1 · Superseded").arg(label);
    choose(label, [this, row, object, shared] {
      showMemoryEntry(row, object, shared);
    });
  }
  if (!object.isEmpty() && !shared) {
    if (Client.sharing())
      choose(guiText("MemoryView", "From other projects · Read-only"),
             [this, object] {
               memoryEntries(object, Client.sharedMemory(), true);
             });
    choose(guiText("Main", "Import object memory"),
           [this, object] { objectTransfer(object, true); });
    choose(guiText("Main", "Export object memory"),
           [this, object] { objectTransfer(object, false); });
  }
}

void WorkspaceScreen::showMemoryEntry(QVariantMap entry, const QString &object,
                                      bool shared) {
  auto source = entry.value("source").toMap();
  auto text = field(entry, "text");
  auto id = field(entry, "id");
  QStringList lines{text, field(entry, "sourceProject"),
                    field(entry, "createdAt")};
  if (!source.empty()) {
    lines
        << guiText("MemoryView", "Original quote · %1")
               .arg(field(source, "createdAt"))
        << field(source, "quote")
        << guiText("MemoryView", "Source task: %1").arg(field(source, "runId"));
    if (field(entry, "originProjectId") != ProjectId)
      lines << guiText("MemoryView",
                       "The evidence is stored in its source project; this "
                       "entry keeps the reference and original quote.");
  }
  lines.removeAll({});
  const auto title = guiText("WorkspaceSettings", "Memory");
  auto refresh = [this, object, shared] {
    Client.refreshMemory();
    memoryEntries(object,
                  shared             ? Client.sharedMemory()
                  : object.isEmpty() ? Client.projectMemory()
                                     : Client.memory(),
                  shared);
  };
  if (shared)
    reader(title, lines.join("\n\n"));
  else
    details(title, lines.join("\n\n"),
            guiText("Main", "Edit and confirm memory"),
            [this, entry, source, object, id, text, refresh, title] {
              picker(title);
              Back = refresh;
              if (field(entry, "originProjectId") == ProjectId) {
                for (const auto &item : source.value("evidence").toList()) {
                  auto snapshot = item.toMap();
                  const auto key = field(snapshot, "id");
                  choose(guiText("MemoryView",
                                 "Open the original evidence snapshot") +
                             "  ·  " + field(snapshot, "tool") + "  " +
                             field(snapshot, "address"),
                         [this, key] { readEvidence(key); });
                }
              }
              choose(guiText("MemoryView", "Edit or confirm this version…"),
                     [this, id, object, text, refresh] {
                       edit(guiText("Main", "Edit and confirm memory"), text,
                            [this, id, object, refresh](const QString &value) {
                              if (Client.editMemory(object, id, value))
                                refresh();
                              return false;
                            });
                       Back = refresh;
                     });
              const auto forget = guiText(
                  "MemoryView",
                  "Forget, and stop automatic organizing from adding it back");
              choose(forget, [this, id, object, text, forget, refresh] {
                confirm(
                    forget, text,
                    [this, id, object, refresh] {
                      if (Client.forgetMemory(object, id))
                        refresh();
                    },
                    refresh);
              });
            });
  Back = refresh;
}

void WorkspaceScreen::objectTransfer(QString object, bool importing) {
  const auto title = importing ? guiText("Main", "Import object memory")
                               : guiText("Main", "Export object memory");
  ask(title + "  ·  *.ndmemory.json", {},
      [this, object, importing, title](QString path) {
        if (path.isEmpty())
          return false;
        if (!importing && !path.endsWith(".json", Qt::CaseInsensitive))
          path += ".ndmemory.json";
        const auto file = QDir(field(Client.activeProject(), "directory"))
                              .absoluteFilePath(path);
        if (!importing &&
            (QFileInfo::exists(file) || QFileInfo(file).isSymLink())) {
          Feedback = guiText("neverd::harness::ProjectDocument",
                             "A file already exists at this path.");
          return false;
        }
        confirm(
            title, file,
            [this, object, importing, file] {
              if (Client.transferMemory(ProjectId, object, file, importing))
                chat();
            },
            [this] { memory(); });
        return false;
      });
  Back = [this] { memory(); };
}

namespace {
QString expertSetupHint(const WorkspaceClient &client, bool side, bool busy) {
  const auto settings = client.modelSettings();
  if (!busy && client.toolAccess() == "full" &&
      settings.value("maxAgents").toInt() >= 2 &&
      settings.value("maxDepth").toInt() >= 1 &&
      (side || field(client.goal(), "status") != "active"))
    return {};
  return guiText("ExpertTeam",
                 "Use an idle chat with full access, at least two agents and "
                 "one level of delegation.");
}

QString questionStatus(const QVariantMap &row) {
  const auto status = field(row, "status");
  if (status == "queued")
    return guiText("ExecutionView", "Queued");
  if (status == "working")
    return guiText("ExecutionView", "Running");
  if (status == "succeeded")
    return guiText("ExpertTeam", "Done without a check");
  if (status == "cancelled")
    return guiText("ExecutionView", "Stopped");
  if (status == "interrupted")
    return guiText("GoalStrip", "Last run interrupted");
  if (status == "exhausted")
    return guiText("ExpertTeam", "Limit reached");
  if (status == "blocked")
    return guiText("GoalStrip", "Needs attention");
  return guiText("ExecutionView", "Failed");
}

QString questionDetails(const QVariantMap &row, const QVariantMap &info,
                        const QString &full) {
  QStringList lines;
  if (field(row, "source") == "user")
    lines << guiText("ExpertTeam", "Assigned by you");
  else if (field(row, "source") == "agent")
    lines << guiText("ExpertTeam", "Assigned by the agent");
  lines << field(row, "assignment") << field(info, "activity");
  const auto updates =
      info.value("updatesApplied", row.value("updates_applied")).toInt();
  if (updates)
    lines << guiText("ExpertTeam", "Updates applied: %1").arg(updates)
          << info.value("lastUpdate", row.value("last_update")).toString();
  if (info.value("pendingUpdates").toInt())
    lines << guiText("ExpertTeam", "Updates pending: %1")
                 .arg(field(info, "pendingUpdates"));
  const auto used = info.value("tokens", row.value("tokens")).toLongLong();
  const auto limit = row.value("token_budget").toLongLong();
  if (used || limit) {
    const auto estimated =
        info.value("estimated", row.value("estimated")).toBool();
    auto tokens = (estimated ? "≈ " : "") + QLocale().toString(used);
    if (limit)
      tokens += "/" + QLocale().toString(limit);
    lines << guiText("ExpertTeam", "%1 tokens").arg(tokens);
  }
  if (row.value("time_limit_seconds").toInt())
    lines << guiText("ExpertTeam", "Time limit (s)") + " · " +
                 field(row, "time_limit_seconds");
  lines << field(row, "issue");
  if (field(row, "status") == "succeeded" && row.value("truncated").toBool() &&
      full.isEmpty())
    lines << guiText("neverd::harness::HarnessServer",
                     "Full expert answer unavailable.");
  lines.removeAll(QString{});
  const auto answer = full.isEmpty() ? field(row, "answer") : full;
  if (!answer.isEmpty())
    lines << "" << answer;
  return lines.join('\n');
}
} // namespace

QString WorkspaceScreen::expertStatus() const {
  const auto waiting = field(usage().value("run").toMap(), "waitingForExpert");
  if (!waiting.isEmpty())
    return guiText("ExecutionView", "Waiting for expert %1…").arg(waiting);
  const auto active = isSide() ? side()->expertActivity().size()
                               : Client.expertActivity().size();
  if (active)
    return guiText("ExpertTeam", "%1 active").arg(active);
  const auto team = isSide() ? side()->expertTeam() : Client.expertTeam();
  const auto latest = team.value(0).toMap();
  if (!latest.contains("source") || latest.contains("target"))
    return {};
  return field(latest, "task_name") + " · " + questionStatus(latest);
}

void WorkspaceScreen::experts() {
  // Older CLIs advertise checked assignments without a question limit.
  const bool canAsk = Client.expertLimits().value("questionLength").toInt() > 0;
  auto team = isSide() ? side()->expertTeam() : Client.expertTeam();
  const auto activity =
      isSide() ? side()->expertActivity() : Client.expertActivity();
  auto batch = isSide() ? side()->expertBatch() : Client.expertBatch();
  if (!field(batch, "batch_id").isEmpty()) {
    batch["task_name"] = batch["name"];
    batch["job_id"] = batch["batch_id"];
    team.push_front(batch);
  }
  picker(guiText("ExpertTeam", "Expert team"));
  for (const auto &item : team) {
    const auto row = item.toMap();
    auto job = field(row, "job_id");
    auto name = field(row, "task_name");
    const bool question =
        canAsk && !row.contains("target") && !row.contains("batch_id");
    const auto title = name + "  ·  " +
                       (question ? questionStatus(row) : field(row, "status"));
    const auto info = activity.value(job).toMap();
    const auto receipt = [row, info] {
      auto detail = row;
      if (!info.isEmpty())
        detail["activity"] = info;
      return QString::fromUtf8(QJsonDocument::fromVariant(detail).toJson());
    };
    choose(title, [this, row, job, name, title, info, question, receipt] {
      QString full;
      if (question && row.value("truncated").toBool() &&
          field(row, "status") == "succeeded")
        full = Client.expertAnswer(isSide(), name, job);
      const auto report =
          question ? questionDetails(row, info, full) : receipt();
      if (row.value("active").toBool() || field(row, "status") == "armed") {
        const auto button = field(row, "status") == "armed"
                                ? guiText("ExpertTeam", "Revoke")
                                : guiText("ModelSettings", "Cancel");
        const auto stop = [this, name, job, button, title] {
          confirm(
              button, title,
              [this, name, job] {
                if (Client.cancelExpert(isSide(), name, job))
                  chat();
              },
              [this] { experts(); });
        };
        if (info.value("canSteer").toBool()) {
          picker(title);
          choose(guiText("ExpertTeam", "Send update"), [this, name, job] {
            edit(name + " · " +
                     guiText("ExpertTeam", "What should this expert change?"),
                 {}, [this, name, job](QString text) {
                   if (text.trimmed().isEmpty())
                     return false;
                   if (Client.steerExpert(isSide(), name, job, text))
                     return true;
                   Feedback = guiText("ExpertTeam",
                                      "This job no longer accepts updates. "
                                      "Reopen the team to follow up.");
                   return false;
                 });
            Back = [this] { experts(); };
          });
          Choices.back().Summary = field(row, "assignment");
          choose(guiText("ExecutionView", "Details"), [this, title, report] {
            reader(title, report);
            Back = [this] { experts(); };
          });
          choose(button, stop);
        } else
          details(title, report, button, stop);
      } else if (!field(row, "batch_id").isEmpty())
        reader(title, report);
      else if (question)
        details(title, report, guiText("ExpertTeam", "Ask an expert"),
                [this, row] { expertQuestion(row); });
      else
        details(title, report, guiText("ExpertTeam", "New assignment"),
                [this, name] { expertOptions(name, false); });
      Back = [this] { experts(); };
    });
    Choices.back().Summary = field(row, "assignment");
    if (question)
      Choices.back().Details = [this, title, receipt] {
        reader(title, receipt());
        Back = [this] { experts(); };
      };
  }
  if (canAsk)
    choose(guiText("ExpertTeam", "Ask an expert"),
           [this] { expertQuestion(); });
  choose(guiText("ExpertTeam", "New assignment"),
         [this] { expertOptions({}, false); });
  choose(guiText("ExpertTeam", "Arm check"),
         [this] { expertOptions({}, true); });
  choose(guiText("ExpertTeam", "Batch scripts"), [this] { batchOptions(); });
  choose(guiText("ReviewView", "Refresh"), [this] { experts(); });
}

void WorkspaceScreen::expertQuestion(const QVariantMap &previous) {
  const auto limits = Client.expertLimits();
  const auto title = guiText("ExpertTeam", "Ask an expert");
  options(
      {title,
       {{"projectId", ProjectId},
        {"sessionId", isSide() ? SideId : SessionId},
        {"taskName", field(previous, "task_name")},
        {"tokenBudget",
         previous.value("token_budget", limits.value("tokens")).toLongLong()},
        {"timeLimitSeconds",
         previous.value("time_limit_seconds", limits.value("seconds"))
             .toInt()}},
       {{"taskName",
         guiText("ExpertTeam", "Expert name · reuse a name to continue")},
        {"task",
         guiText("ExpertTeam", "What should this expert investigate?"),
         {},
         {},
         true},
        {"tokenBudget", guiText("GoalEditor", "Total token budget")},
        {"timeLimitSeconds", guiText("ExpertTeam", "Time limit (s)")}},
       title,
       [this](const QVariantMap &data) {
         Feedback = expertSetupHint(Client, isSide(), !pending().isEmpty());
         if (!Feedback.isEmpty())
           return;
         if (Client.askExpert(isSide(), data))
           chat();
         else
           Feedback = guiText("ExpertTeam",
                              "Check the expert name, question and limits.");
       },
       [this] { experts(); }});
  Feedback = expertSetupHint(Client, isSide(), !pending().isEmpty());
  Choices.back().Summary =
      guiText("ExpertTeam", "Receive an answer without a file or check. Time "
                            "includes the queue. Model charges may apply.");
}

void WorkspaceScreen::expertOptions(QString name, bool check) {
  const auto limits = Client.expertLimits();
  const auto title = check ? guiText("ExpertTeam", "Arm check")
                           : guiText("ExpertTeam", "New assignment");
  QList<Option> rows{
      {"taskName",
       guiText("ExpertTeam", "Expert name · reuse a name to continue")}};
  if (!check)
    rows.append(Option{
        "task",
        guiText("ExpertTeam", "Describe the assignment and the expected file…"),
        {},
        {},
        true});
  rows.append(
      {{"target", guiText("ExpertTeam",
                          "Deliver to · UTF-8 path relative to the project")},
       {"script",
        guiText("ExpertTeam", "Trusted local checker · absolute path")},
       {"attempts", guiText("ExpertTeam", "Attempts")},
       {"timeoutMs", guiText("ExpertTeam", "Timeout (ms)")},
       {"tokenBudget", guiText("GoalEditor", "Total token budget")}});
  const auto button = check ? title : guiText("ExpertTeam", "Start expert");
  options({title,
           {{"projectId", ProjectId},
            {"sessionId", isSide() ? SideId : SessionId},
            {"attempts", limits.value("attempts").toInt()},
            {"timeoutMs", limits.value("timeout").toInt()},
            {"tokenBudget", limits.value("tokens").toLongLong()},
            {"taskName", name}},
           rows,
           button,
           [this, button, check](const QVariantMap &data) {
             Feedback = expertSetupHint(Client, isSide(),
                                        !pending().isEmpty() || running());
             if (!Feedback.isEmpty())
               return;
             if (field(data, "taskName").isEmpty() ||
                 field(data, "script").isEmpty() ||
                 field(data, "target").isEmpty() ||
                 (!check && field(data, "task").trimmed().isEmpty())) {
               Feedback = guiText("ExpertTeam",
                                  "Check the expert name, paths and limits.");
               return;
             }
             const auto summary =
                 QString::fromUtf8(QJsonDocument::fromVariant(data).toJson());
             confirm(
                 button, summary,
                 [this, data, check] {
                   if (check ? Client.armExpertCheck(isSide(), data)
                             : Client.startExpert(isSide(), data))
                     chat();
                 },
                 [this] { showOptions(); });
           },
           [this] { experts(); }});
}

void WorkspaceScreen::batchOptions() {
  const auto limits = Client.expertLimits();
  options(
      {guiText("ExpertTeam", "Batch scripts"),
       {{"projectId", ProjectId},
        {"sessionId", isSide() ? SideId : SessionId},
        {"attempts", limits.value("attempts").toInt()},
        {"timeoutMs", limits.value("timeout").toInt()},
        {"tokenBudget", limits.value("tokens").toLongLong()},
        {"repairReserveTokens", 0},
        {"manifest", "batch.json"}},
       {{"manifest",
         guiText("ExpertTeam", "Batch manifest · JSON in this project")},
        {"attempts", guiText("ExpertTeam", "Attempts")},
        {"timeoutMs", guiText("ExpertTeam", "Timeout (ms)")},
        {"tokenBudget", guiText("GoalEditor", "Total token budget")},
        {"repairReserveTokens",
         guiText("ExpertTeam", "Repair reserve (tokens)")}},
       guiText("ExpertTeam", "Review scripts"),
       [this](QVariantMap data) {
         auto reserve = data.value("repairReserveTokens").toLongLong();
         if (!reserve)
           data.remove("repairReserveTokens");
         else if (reserve >= data.value("tokenBudget").toLongLong()) {
           Feedback =
               guiText("ExpertTeam", "Set a reserve below the total budget.");
           return;
         }
         auto review = Client.previewBatch(field(data, "manifest"));
         if (field(review, "revision").isEmpty())
           return;
         data["revision"] = review.value("revision");
         const auto summary =
             QString::fromUtf8(QJsonDocument::fromVariant(review).toJson()) +
             "\n" +
             QString::fromUtf8(QJsonDocument::fromVariant(data).toJson());
         confirm(
             guiText("ExpertTeam", "Run batch"), summary,
             [this, data] {
               if (Client.startBatch(isSide(), data))
                 chat();
             },
             [this] { showOptions(); });
       },
       [this] { experts(); }});
}

} // namespace neverd::harness::terminal
