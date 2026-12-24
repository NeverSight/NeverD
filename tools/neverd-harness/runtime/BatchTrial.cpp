//===- BatchTrial.cpp - Check a directory of candidate files --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Both ordinary conversion and an expert's trial go through this path. A
/// proposal is a separate JSON input. The verifier never receives it.
//===----------------------------------------------------------------------===//
#include "ExpertBatch.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QTimer>
#include <QtConcurrentRun>
#include <functional>
#include <utility>

namespace neverd::harness {
namespace {
class TrialProcess final : public QObject {
public:
  TrialProcess(QObject *owner, BatchTrial trial, const BatchPlan &plan,
               builtin::Done done)
      : QObject(owner), Trial(std::move(trial)), Plan(plan),
        Done(std::move(done)) {}

  void start() {
    QString error;
    if (!createFreshBatchDirectory(Trial.Output, error))
      return fail(error);
    inspect(false, [this](const BatchTree &) {
      auto argv = Plan.Runner.Command;
      argv.append(Trial.Input);
      argv.append(Trial.Toolchain);
      argv.append(Trial.Output);
      if (!Trial.Proposal.isEmpty())
        argv.append(Trial.Proposal);
      command(argv, Step::Run);
    });
  }

  void cancel() {
    Cancelled = true;
    if (Stop)
      Stop();
  }

private:
  enum class Step { Run, Check, Replay };
  BatchTrial Trial;
  const BatchPlan &Plan;
  builtin::Done Done;
  builtin::Cancel Stop;
  bool Cancelled = false;
  QString Checked;

  void finish(QJsonObject result) {
    deleteLater();
    Done(std::move(result));
  }

  void fail(const QString &issue) { finish({{"error", issue}}); }

  // Never hash large assets on the foreground event loop. The pool task
  // only owns path/data copies; all state transitions stay on the owner.
  void inspect(bool output, std::function<void(const BatchTree &)> next) {
    QtConcurrent::run([task = Trial, output] {
      auto input = batchTree(task.Input);
      if (!input.Error.isEmpty())
        return input;
      if (input.Digest != task.InputHash)
        return BatchTree{{}, "Batch input changed: " + task.Input};
      auto chain = batchTree(task.Toolchain);
      if (!chain.Error.isEmpty())
        return chain;
      if (chain.Digest != task.ChainHash)
        return BatchTree{{}, "The staged toolchain changed during a trial."};
      return output ? batchTree(task.Output) : BatchTree{};
    }).then(this, [this, next = std::move(next)](const BatchTree &files) {
      if (Cancelled)
        return finish({{"cancelled", true}});
      QString error;
      if (!files.Error.isEmpty())
        return fail(files.Error);
      if (!Plan.unchanged(error))
        return fail(error);
      next(files);
    });
  }

  // Only an opt-in item requires a structured receipt. Preserve free-form
  // stdout for existing checkers and the actual diagnostic on nonzero exits.
  void verifyCounts(QJsonObject &result, const QJsonObject &expected) const {
    if (expected.isEmpty())
      return;
    const auto output = result.value("stdout").toString().toUtf8();
    const auto counts = QJsonDocument::fromJson(output).object();
    if (!result.value("truncated").toBool() && counts == expected)
      return;
    result["exit_code"] = 1;
    result["stderr"] = "Incomplete check counts. Expected checker JSON: " +
                       QString::fromUtf8(QJsonDocument(expected).toJson(
                           QJsonDocument::Compact));
  }

  void check(Step step) {
    auto args = Plan.Checker.Command;
    args.append(Trial.Input);
    args.append(Trial.Output);
    if (step == Step::Replay)
      args.append("--replay");
    command(args, step);
  }

  void command(const QJsonArray &argv, Step step) {
    Stop = builtin::runCommand(
        this, Plan.ProjectRoot, argv, Trial.TimeoutMs,
        [this, step](QJsonObject result) {
          Stop = {};
          const bool checking = step != Step::Run;
          result["stage"] = checking ? "checker" : "runner";
          if (step == Step::Replay)
            result["suite"] = "replay";
          if (Cancelled || result.contains("error") ||
              result["cancelled"].toBool())
            return finish(std::move(result));
          const bool success = result["exit_code"] == 0;
          inspect(checking || success, [this, step, success,
                                        result = std::move(result)](
                                           const BatchTree &files) mutable {
            if (step != Step::Run) {
              if (files.Digest != Checked)
                return fail("The checker changed a candidate file.");
              if (success && !files.Files) {
                // A checker that forgot to require an output cannot
                // certify an empty folder. Route this like a rejection.
                result["missing_output"] = true;
                result["exit_code"] = 1;
                result["stderr"] = "The runner produced no files.";
              } else if (success) {
                verifyCounts(result, step == Step::Check ? Trial.Checks
                                                         : Trial.ReplayChecks);
                // The extra suite can only add a gate. Check the same
                // output digest again after the second invocation.
                if (step == Step::Check && result["exit_code"] == 0 &&
                    !Trial.ReplayChecks.isEmpty())
                  return check(Step::Replay);
              }
              result["files_sha256"] = files.Digest;
              result["files"] = files.Files;
              return finish(std::move(result));
            }
            if (!success)
              return finish(std::move(result));
            Checked = files.Digest;
            check(Step::Check);
          });
        });
  }
};
} // namespace

BatchTrial BatchTrial::forItem(const BatchItem &item, const QString &inputHash,
                               const QString &chain, const QString &chainHash,
                               const QString &output, const QString &proposal,
                               bool requireReplay, int timeoutMs) {
  return {item.Input,
          inputHash,
          chain,
          chainHash,
          output,
          proposal,
          item.Checks,
          proposal.isEmpty() || requireReplay ? item.ReplayChecks
                                              : QJsonObject{},
          timeoutMs};
}

builtin::Cancel BatchTrial::run(QObject *owner, const BatchPlan &plan,
                                builtin::Done done) {
  QPointer<TrialProcess> process =
      new TrialProcess(owner, *this, plan, std::move(done));
  QTimer::singleShot(0, process, &TrialProcess::start);
  return [process] {
    if (process)
      process->cancel();
  };
}
} // namespace neverd::harness
