//===- HostTools.cpp - Standalone Harness commands and web reads ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Run host tools independently of the Monty guest and model transport.
//===----------------------------------------------------------------------===//

#include "BuiltinTools.h"

#include "neverd/plugin/Process.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <string>
#include <utility>
#include <vector>

namespace neverd::harness::builtin {
namespace {
// NPH owns the child process group/job and drains both pipes before Exit.
// Only the owner thread delivers a result, including on timeout and cancel.
class Command final : public QObject {
public:
  Command(QObject *owner, Done done)
      : QObject(owner), Callback(std::move(done)),
        Process(
            [this](auto work) {
              QMetaObject::invokeMethod(this, std::move(work),
                                        Qt::QueuedConnection);
            },
            [this](auto event) { receive(std::move(event)); },
            plugin::ProcessOutputBudget::PendingDelivery) {}

  void start(const QString &directory, const QJsonArray &argv, int timeout) {
    const auto program = QDir::fromNativeSeparators(argv.first().toString());
    const auto executable = program.contains('/')
                                ? QDir(directory).absoluteFilePath(program)
                                : QStandardPaths::findExecutable(program);
    if (executable.isEmpty())
      return finish({{"error", "Program not found on PATH: " + program}});
    std::vector<std::string> arguments;
    for (qsizetype i = 1; i < argv.size(); ++i)
      arguments.push_back(argv[i].toString().toStdString());
    std::string error;
    if (!Process.start(QFileInfo(executable).filesystemFilePath(), arguments,
                       QDir(directory).filesystemPath(), error))
      return finish({{"error", "Cannot start command: " +
                                   QString::fromStdString(error)}});
    QTimer::singleShot(timeout, this, [this] {
      stop(
          {{"error_code", "command_timeout"}, {"error", "Command timed out."}});
    });
  }

  void cancel() {
    stop({{"error", "Command cancelled."}, {"cancelled", true}});
  }

private:
  void stop(QJsonObject failure) {
    if (Failure.isEmpty())
      Failure = std::move(failure);
    Process.stop();
  }

  void receive(plugin::ProcessEvent event) {
    using Event = plugin::ProcessEvent;
    if (event.Type == Event::Exit) {
      if (!Failure.isEmpty())
        return finish(Failure);
      return finish({{"exit_code", event.ExitCode},
                     {"isError", event.ExitCode != 0},
                     {"stdout", QString::fromUtf8(Output)},
                     {"stderr", QString::fromUtf8(Errors)},
                     {"truncated", Truncated}});
    }
    if (event.Type == Event::Error)
      return stop({{"error", QString::fromStdString(event.Bytes)}});
    auto &stream = event.Type == Event::Output ? Output : Errors;
    const auto available = kHostResultBytes - stream.size();
    const auto size = static_cast<qsizetype>(event.Bytes.size());
    Truncated |= size > available;
    stream.append(event.Bytes.data(), qMin(size, available));
  }

  void finish(QJsonObject result) {
    deleteLater();
    Callback(std::move(result));
  }

  Done Callback;
  QJsonObject Failure;
  QByteArray Output, Errors;
  bool Truncated = false;
  plugin::Process Process;
};

class WebRead final : public QObject {
public:
  WebRead(QObject *owner, Done done)
      : QObject(owner), Callback(std::move(done)) {}

  void start(const QUrl &url, int timeout) {
    // A new manager per call: no model headers, cookies or authentication
    // cache.
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute,
                         QNetworkRequest::Manual);
    Reply = Network.get(request);
    Reply->setReadBufferSize(kHostResultBytes + 1);
    connect(Reply, &QNetworkReply::readyRead, this, [this] {
      if (Reply->bytesAvailable() > kHostResultBytes)
        read();
    });
    connect(Reply, &QNetworkReply::finished, this, &WebRead::read);
    QTimer::singleShot(timeout, this, [this] {
      finish({{"error_code", "fetch_timeout"},
              {"error", "Web request timed out."}});
    });
  }

  void cancel() {
    finish({{"error", "Web request cancelled."}, {"cancelled", true}});
  }

private:
  void read() {
    const int status =
        Reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (!status || (status < 400 && Reply->error() != QNetworkReply::NoError))
      return finish({{"error", Reply->errorString()}});
    const bool truncated = Reply->bytesAvailable() > kHostResultBytes;
    finish({{"url", Reply->url().toString()},
            {"status", status},
            {"isError", status < 200 || status >= 300},
            {"content_type",
             Reply->header(QNetworkRequest::ContentTypeHeader).toString()},
            {"truncated", truncated},
            {"text", QString::fromUtf8(Reply->read(kHostResultBytes))}});
  }

  void finish(QJsonObject result) {
    // Cancellation or the deadline can race finished before deferred deletion.
    auto done = std::exchange(Callback, {});
    if (!done)
      return;
    Reply->disconnect(this);
    if (Reply->isRunning())
      Reply->abort();
    deleteLater();
    done(std::move(result));
  }

  Done Callback;
  QNetworkAccessManager Network;
  QNetworkReply *Reply = nullptr;
};
} // namespace

Cancel runCommand(QObject *owner, const QString &directory,
                  const QJsonArray &argv, int timeout, Done done) {
  QPointer<Command> child = new Command(owner, std::move(done));
  child->start(directory, argv, timeout);
  return [child] {
    if (child)
      child->cancel();
  };
}

Cancel fetchUrl(QObject *owner, const QString &address, int timeout,
                Done done) {
  const QUrl url(address, QUrl::StrictMode);
  if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() ||
      (url.scheme() != "https" && url.scheme() != "http")) {
    done({{"error", "Expected an HTTP(S) URL without credentials."}});
    return {};
  }
  QPointer<WebRead> page = new WebRead(owner, std::move(done));
  page->start(url, timeout);
  return [page] {
    if (page)
      page->cancel();
  };
}
} // namespace neverd::harness::builtin
