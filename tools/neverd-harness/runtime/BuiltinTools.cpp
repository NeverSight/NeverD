//===- BuiltinTools.cpp - Local project search and computation ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "BuiltinTools.h"

#include "Config.h"
#include "platform/AppPaths.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QStringDecoder>
#include <QTemporaryDir>
#include <QTimer>
#include <QtConcurrentRun>
#include <algorithm>
#include <atomic>
#include <memory>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace neverd::harness::builtin {
namespace {
QJsonObject findMatches(const QString &directory, const QString &glob,
                        const QString &query, int offset, int limit,
                        const std::atomic_bool &stop) {
  // Compare entries and their root in the same namespace (e.g. on macOS
  // /var is an alias for /private/var). Only resolve the chosen root;
  // continue to exclude links and junctions below it.
  const auto canonical = QDir(directory).canonicalPath();
  const QRegularExpression pattern(
      QRegularExpression::wildcardToRegularExpression(
          glob.isEmpty() ? QStringLiteral("*") : glob));
  if (canonical.isEmpty() || !pattern.isValid() || glob.contains('/') ||
      glob.contains('\\') || query.contains('\n'))
    return {{"error", "Use an existing project, a filename glob and a "
                      "single-line literal query."}};
  const QDir root(canonical);
  QStringList pending{canonical};
  QJsonArray matches;
  qint64 seen = 0;
  const auto append = [&](QJsonObject row) {
    if (seen++ >= offset) {
      if (matches.size() == limit)
        return false;
      matches.append(row);
    }
    return true;
  };
  const auto page = [&](bool more) {
    return QJsonObject{
        {"matches", matches},
        {"has_more", more},
        {"next_offset", more ? QJsonValue(qint64(offset) + matches.size())
                             : QJsonValue::Null}};
  };
  while (!pending.isEmpty() && !stop) {
    const auto entries =
        QDir(pending.takeLast())
            .entryInfoList(QDir::AllEntries | QDir::Hidden |
                               QDir::NoDotAndDotDot | QDir::NoSymLinks,
                           QDir::Name | QDir::DirsFirst);
    for (const auto &entry : entries) {
      if (stop)
        break;
      if (isHarnessStatePath(entry.fileName()) || entry.fileName() == ".git")
        continue;
      const auto path = entry.canonicalFilePath();
      const auto relative = root.relativeFilePath(path);
      if (path.isEmpty() || relative == ".." || relative.startsWith("../") ||
          QDir::isAbsolutePath(relative) || entry.isSymLink() ||
          entry.isJunction())
        continue;
      if (entry.isDir()) {
        pending.append(path);
        continue;
      }
      if (!entry.isFile() || !pattern.match(entry.fileName()).hasMatch())
        continue;
      if (query.isEmpty()) {
        if (!append({{"path", relative}}))
          return page(true);
        continue;
      }
      QFile file(path);
      if (entry.size() > kMaxPreviewBytes || !file.open(QIODevice::ReadOnly))
        continue;
      const auto bytes = file.read(kMaxPreviewBytes + 1);
      QStringDecoder decoder(QStringDecoder::Utf8,
                             QStringConverter::Flag::Stateless);
      const QString text = decoder(bytes);
      if (bytes.size() > kMaxPreviewBytes || bytes.contains('\0') ||
          decoder.hasError())
        continue;
      qsizetype start = 0;
      int number = 1;
      while (start < text.size() && !stop) {
        auto end = text.indexOf('\n', start);
        if (end < 0)
          end = text.size();
        const auto line = QStringView(text).mid(start, end - start);
        const auto hit = line.indexOf(query);
        if (hit >= 0) {
          const auto first =
              std::max<qsizetype>(0, hit - kProjectSearchExcerpt / 3);
          if (!append({{"path", relative},
                       {"line", number},
                       {"column", hit + 1},
                       {"text", line.mid(first, kProjectSearchExcerpt)
                                    .toString()
                                    .remove('\r')}}))
            return page(true);
        }
        start = end + 1;
        ++number;
      }
    }
  }
  return stop ? QJsonObject{{"error", "Cancelled."}, {"cancelled", true}}
              : page(false);
}

QString scriptTimeout(int seconds) {
  return QStringLiteral("Python exceeded its wall-time limit. "
                        "This call had %1 seconds. The task can continue.")
      .arg(seconds);
}

constexpr QLatin1StringView kScriptName{"analysis.py"};

// A frame in the script counts the setup line. Report the line the model
// wrote.
QString scriptError(const QString &text) {
  static const QRegularExpression frame(
      QStringLiteral("File \"%1\", line (\\d+)")
          .arg(QRegularExpression::escape(QString(kScriptName))));
  QString result;
  qsizetype copied = 0;
  for (auto matches = frame.globalMatch(text); matches.hasNext();) {
    const auto match = matches.next();
    result += QStringView(text).mid(copied, match.capturedStart(1) - copied);
    result += QString::number(
        std::max<qlonglong>(1, match.captured(1).toLongLong() - 1));
    copied = match.capturedEnd(1);
  }
  return result + QStringView(text).mid(copied);
}

class ScriptProcess final : public QObject {
public:
  ScriptProcess(QObject *owner, Done done)
      : QObject(owner), Callback(std::move(done)) {}
  void start(const QString &code, const QJsonObject &inputs,
             const QJsonValue &evidence, const QJsonObject &sources,
             int seconds) {
    if (code.trimmed().isEmpty()) {
      finish({{"error", "Provide Python code. Use print() for results."}});
      return;
    }
    const auto encoded = QJsonDocument(QJsonObject{{"inputs", inputs},
                                                   {"evidence", evidence},
                                                   {"sources", sources}})
                             .toJson(QJsonDocument::Compact);
    if (encoded.size() > kMaxStateBytes) {
      finish({{"error", "Script inputs exceed the data limit."}});
      return;
    }
    // The setup is the script's first line and the model's code follows it,
    // so a traceback's line numbers differ from the model's own by one.
    const QByteArray program = "import json; _nd = json.loads(bytes.fromhex('" +
                               encoded.toHex() +
                               "').decode('utf-8')); inputs = _nd['inputs']; "
                               "evidence = _nd['evidence']; "
                               "sources = _nd['sources']\n" +
                               code.toUtf8();
    QFile file(Temp.filePath(kScriptName));
    if (!Temp.isValid() || !file.open(QIODevice::WriteOnly) ||
        file.write(program) != program.size() || !file.flush()) {
      finish({{"error", "Cannot prepare the temporary script."}});
      return;
    }
    file.close();
    QString helper = QDir(QCoreApplication::applicationDirPath())
                         .filePath("neverd-harness-python");
#ifdef Q_OS_WIN
    helper += ".exe";
    Process.setCreateProcessArgumentsModifier(
        [](QProcess::CreateProcessArguments *args) {
          args->flags |= CREATE_NO_WINDOW;
        });
#endif
    Process.setWorkingDirectory(Temp.path());
    Process.setProcessEnvironment(QProcessEnvironment{});
    connect(&Process, &QProcess::started, this,
            [this] { Process.closeWriteChannel(); });
    connect(&Process, &QProcess::readyReadStandardOutput, this,
            [this] { drain(); });
    connect(&Process, &QProcess::readyReadStandardError, this,
            [this] { drain(); });
    connect(&Process, &QProcess::errorOccurred, this,
            [this](QProcess::ProcessError e) {
              if (e == QProcess::FailedToStart)
                finish({{"error", "Cannot launch the bundled Python runtime: " +
                                      Process.errorString()}});
            });
    connect(&Process, &QProcess::finished, this,
            [this, seconds](int exitCode, QProcess::ExitStatus status) {
              drain();
              if (!Failure.isEmpty()) {
                finish({{"error", Failure},
                        {"error_code", FailureCode},
                        {"cancelled", Cancelled}});
              } else if (status != QProcess::NormalExit || exitCode) {
                const auto message =
                    scriptError(QString::fromUtf8(Errors).trimmed());
                // The runtime enforces the same wall-time limit as the timer
                // below and may report it first.
                if (message.contains("feed time limit exceeded"))
                  finish({{"error", scriptTimeout(seconds)},
                          {"error_code", "python_timeout"},
                          {"cancelled", false}});
                else
                  finish(
                      {{"error", QStringLiteral("Python failed: ") + message},
                       {"error_code", message.contains("MemoryError")
                                          ? "python_memory"
                                          : "python_failed"}});
              } else
                finish({{"stdout", QString::fromUtf8(Output)},
                        {"exit_code", exitCode}});
            });
    QTimer::singleShot(seconds * 1000, this, [this, seconds] {
      stop("python_timeout", scriptTimeout(seconds));
    });
    // Name the script relative to its directory: a traceback goes to the
    // model, and the temporary folder's path names the user's account.
    Process.start(helper,
                  {"--max-memory", QString::number(kScriptMemoryMiB) + "MB",
                   "--max-feed-duration", QString::number(seconds),
                   "--max-total-sleep", "0", kScriptName});
  }
  void cancel() {
    Cancelled = true;
    stop("cancelled", "Cancelled.");
  }

private:
  void stop(const QString &code, const QString &reason) {
    if (Failure.isEmpty()) {
      Failure = reason;
      FailureCode = code;
    }
    if (Process.state() != QProcess::NotRunning)
      Process.kill();
  }
  void drain() {
    auto output = Process.readAllStandardOutput();
    auto errors = Process.readAllStandardError();
    if (output.size() + errors.size() + Output.size() + Errors.size() >
        kScriptOutputBytes) {
      stop("python_output",
           "Python output exceeds the byte limit. Print a smaller result.");
      return;
    }
    Output += output;
    Errors += errors;
  }
  void finish(QJsonObject result) {
    if (Callback) {
      auto done = std::move(Callback);
      deleteLater();
      done(std::move(result));
    }
  }
  QTemporaryDir Temp;
  QProcess Process;
  QByteArray Output, Errors;
  QString Failure, FailureCode;
  bool Cancelled = false;
  Done Callback;
};
} // namespace

Cancel search(QObject *owner, const QString &directory, const QString &glob,
              const QString &query, int offset, int limit, Done done) {
  auto stop = std::make_shared<std::atomic_bool>(false);
  auto *watch = new QFutureWatcher<QJsonObject>(owner);
  QObject::connect(watch, &QObject::destroyed, [stop] { *stop = true; });
  QObject::connect(watch, &QFutureWatcher<QJsonObject>::finished, watch,
                   [watch, done = std::move(done)] {
                     const auto result = watch->result();
                     watch->deleteLater();
                     done(result);
                   });
  watch->setFuture(QtConcurrent::run([=] {
    return findMatches(directory, glob, query, offset, limit, *stop);
  }));
  return [stop] { *stop = true; };
}
Cancel runPython(QObject *owner, const QString &code, const QJsonObject &inputs,
                 const QJsonValue &evidence, Done done,
                 const QJsonObject &sources, int seconds) {
  QPointer<ScriptProcess> process = new ScriptProcess(owner, std::move(done));
  process->start(code, inputs, evidence, sources, seconds);
  return [process] {
    if (process)
      process->cancel();
  };
}
} // namespace neverd::harness::builtin
