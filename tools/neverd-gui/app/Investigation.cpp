//===- Investigation.cpp - Explicit handoffs to the live writer -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "DisassemblyView.h"
#include "MainWindow.h"
#include "PluginServices.h"

#include <QFileInfo>
#include <QLocalSocket>
#include <QMessageBox>
#include <QUuid>

namespace neverd::gui {
namespace {
using Peer = QPointer<QLocalSocket>;
void answer(Peer peer, const QString &status, const QString &message = {}) {
  if (peer)
    InstanceServer::reply(peer, {{"status", status}, {"message", message}});
}

// Only explicit pre-publication refusals leave the proposal actionable.
// A transport loss, journal failure or failed reload may follow a commit.
void publicationFailed(Peer peer, const QString &code, const QString &message,
                       const QString &stale) {
  if (code == "invalid_request" || code == "stale_project" ||
      code == "stale_revision" || code == "unsaved_changes" ||
      code == "input_changed" || code == "read_only")
    return answer(peer, "rejected", message.isEmpty() ? stale : message);
  answer(peer, "uncertain");
}

QMessageBox *preview(QWidget *parent, const QString &title,
                     const QString &text) {
  auto *box = new QMessageBox(QMessageBox::Question, title, {},
                              QMessageBox::Yes | QMessageBox::Cancel, parent);
  box->setAttribute(Qt::WA_DeleteOnClose);
  box->setTextFormat(Qt::PlainText);
  box->setText(text);
  box->setDefaultButton(QMessageBox::Cancel);
  box->setEscapeButton(QMessageBox::Cancel);
  return box;
}
} // namespace

void MainWindow::previewObservation(QWidget *owner, const QString &question) {
  const auto captured = session_.pluginServices().currentContext();
  const auto peer = investigation_;
  const auto target = destination_;
  const auto at = addressValue(captured["address"]);
  const auto base = imageBase();
  if (!peer || peer->state() != QLocalSocket::ConnectedState ||
      target["generation"] != instanceInfo()["generation"] ||
      target["revision"] != session_.revision() || question.isEmpty() || !at ||
      !base || *at < *base || session_.dirty() ||
      captured["selection_text"].toString().trimmed().isEmpty()) {
    emit session_.message(
        tr("Open saved evidence from Harness, finish pending edits, then enter "
           "a question at the selected address."),
        1);
    return;
  }
  auto *box = preview(
      owner, tr("Send selection to investigation?"),
      target["destination"].toString() + "\n" + session_.projectPath() + "\n" +
          target["evidence"].toString() + " · " +
          captured["address"].toString() + " · " + session_.revision() +
          "\n\n" + question + "\n\n" + captured["selection_text"].toString());
  box->setObjectName("InvestigationObservation");
  connect(peer, &QLocalSocket::disconnected, box, &QDialog::reject);
  connect(box, &QMessageBox::finished, this,
          [this, peer, target, captured, at, base, question](int result) {
            if (result != QMessageBox::Yes || !peer || investigation_ != peer ||
                destination_ != target || !session_.loaded() ||
                session_.dirty() || session_.opening() ||
                target["generation"] != instanceInfo()["generation"] ||
                target["revision"] != session_.revision() ||
                session_.pluginServices().currentContext() != captured)
              return;
            InstanceServer::reply(
                peer, {{"status", "observation"},
                       {"question", question},
                       {"text", captured["selection_text"].toString()},
                       {"revision", captured["revision"]},
                       {"address", hexAddress(*at)},
                       {"rva", hexAddress(*at - *base)},
                       {"project", session_.projectPath()}});
          });
  box->open();
}

void MainWindow::handleHandoff(QLocalSocket *socket,
                               const QJsonObject &request) {
  const Peer peer(socket);
  const auto info = instanceInfo();
  const auto kind = request["kind"].toString();
  const auto epoch = session_.epoch();
  const auto revision = session_.revision();
  const auto current = [this, epoch, revision, peer] {
    return peer && peer->state() == QLocalSocket::ConnectedState &&
           session_.loaded() && !session_.opening() && !session_.dirty() &&
           session_.epoch() == epoch && session_.revision() == revision;
  };
  const auto stale = tr("The project, build or revision changed, or there are "
                        "unsaved edits. Refresh the evidence.");
  if (kind == "document") {
    // A document is an immutable reader, not an edit target. A single
    // reveal never starts an observation channel or grants a writer.
    const auto reader = info["reader"].toObject();
    if (reader.isEmpty() || !peer ||
        peer->state() != QLocalSocket::ConnectedState ||
        reader["generation"].toString().isEmpty() ||
        request["generation"] != reader["generation"] ||
        request["project"] != reader["project"] ||
        request["revision"] != reader["revision"] ||
        request["sha256"] != reader["sha256"])
      return answer(peer, "rejected", stale);
    locateDocument(request["position"].toObject())
        .then(this, [peer, stale](bool shown) {
          if (!peer || peer->state() != QLocalSocket::ConnectedState)
            return;
          if (!shown)
            return answer(peer, "rejected", stale);
          // The verified destination may be floating over the main window.
          answer(peer, "revealed");
        });
    return;
  }
  if (!current() || revision.isEmpty() || request["revision"] != revision ||
      request["generation"] != info["generation"] ||
      request["project"] != info["project"] || inputSha256().size() != 64 ||
      request["sha256"] != inputSha256() || !imageBase())
    return answer(peer, "rejected", stale);
  const auto review = request["review"].toObject();
  const auto history = QJsonObject{{"limit", 1}, {"review", true}};
  const auto failed = [peer](const QString &, const QString &error) {
    answer(peer, "rejected", error);
  };
  session_.read(
      "history", history, socket,
      [this, peer, request, kind, current, epoch, revision, review, history,
       failed, stale](const QJsonObject &page) {
        if (!current() || page["source_sha256"] != inputSha256() ||
            page["state_revision"].toString().size() != 64 ||
            (kind != "receipt" && page["state_revision"] != request["state"]))
          return answer(peer, "rejected", stale);
        if (kind == "location") {
          const auto link = parseDeepLink(request["uri"].toString()).link;
          const auto target = link ? link->address(*imageBase()) : std::nullopt;
          const auto refs = request.value("references");
          if (!link || !link->rva || link->sha256 != inputSha256() || !target ||
              (!refs.isUndefined() &&
               ((refs != "to" && refs != "from") ||
                link->shownView() != LinkView::Disasm)) ||
              request["destination"].toString().isEmpty() ||
              request["evidence"].toString().isEmpty())
            return answer(peer, "rejected", stale);
          openLink(*link, [this, peer, current, request, target, refs,
                           stale](const QString &error) {
            if (!current() || !error.isEmpty())
              return answer(peer, "rejected", error.isEmpty() ? stale : error);
            if (investigation_ && investigation_ != peer)
              investigation_->disconnectFromServer();
            investigation_ = peer;
            destination_ = request;
            raiseWorkspace();
            // Use the verified destination and its listing. Focus can still
            // be in Harness or on a different tab when the link completes.
            if (!refs.isUndefined())
              showReferencesDialog(target, refs == "to", disassembly_);
            answer(peer, "linked");
          });
          return;
        }
        const auto address = addressValue(review["address"]);
        const bool undo =
            kind == "undo" || (kind == "receipt" && review["undo"].toBool());
        const auto mark =
            QJsonObject{{"id", review["id"]}, {"digest", review["digest"]}};
        if (!address || session_.openedFromDatabase() ||
            review["project"] !=
                QFileInfo(request["project"].toString()).canonicalFilePath() ||
            review["sha256"] != inputSha256() ||
            review["state"] != request["state"] ||
            QUuid(review["id"].toString()).isNull() ||
            review["digest"].toString().size() != 64 ||
            !review["before"].isString() ||
            review["after"].toString().isEmpty() ||
            review["evidence"].toString().isEmpty() ||
            (kind == "undo" && page["last_review"] != mark))
          return answer(peer, "rejected", stale);
        const QJsonObject query{{"query", hexAddress(*address)}};
        // Recovery only observes the marked command and a fresh name. It never
        // reissues an uncertain edit, even if the original name is still there.
        const bool receiptOnly = kind == "receipt";
        const auto verify = [this, peer, history, query, mark, review, undo,
                             epoch, stale, receiptOnly] {
          if (!peer || session_.epoch() != epoch)
            return;
          // A successful write itself turns on the Save prompt. Only its
          // immediate readback may see that flag; a later receipt request
          // still requires a clean session.
          const auto unchanged = [this, epoch, after = session_.revision(),
                                  receiptOnly] {
            if (session_.epoch() != epoch || session_.revision() != after)
              return false;
            return receiptOnly ? !session_.dirty()
                               : !session_.hasUncommittedChanges();
          };
          const auto unknown = [peer, stale](const QString &, const QString &) {
            answer(peer, "uncertain", stale);
          };
          session_.read(
              "history", history, peer,
              [this, peer, query, mark, review, undo, unchanged,
               unknown](const QJsonObject &head) {
                if (!peer ||
                    head[undo ? "next_review" : "last_review"] != mark ||
                    head["state_revision"].toString().size() != 64)
                  return unknown({}, {});
                session_.read(
                    "resolve", query, peer,
                    [peer, review, undo, head, unchanged,
                     unknown](const QJsonObject &value) {
                      if (!peer || !unchanged() ||
                          value["function_address"] != review["address"] ||
                          value["name"] != review[undo ? "before" : "after"])
                        return unknown({}, {});
                      InstanceServer::reply(
                          peer, {{"status", undo ? "undone" : "applied"},
                                 {"receipt",
                                  QJsonObject{
                                      {"id", review["id"]},
                                      {"digest", review["digest"]},
                                      {"source_sha256", head["source_sha256"]},
                                      {"state", head["state_revision"]},
                                      {"cursor", head["cursor"]},
                                      {"total", head["total"]},
                                      {"address", value["address"]},
                                      {"name", value["name"]}}}});
                    },
                    unknown);
              },
              unknown);
        };
        if (receiptOnly)
          return verify();
        session_.read(
            "resolve", query, peer,
            [this, current, peer, review, undo, epoch, revision, verify,
             stale](const QJsonObject &value) {
              if (!current() ||
                  value["function_address"] != review["address"] ||
                  value["name"] != review[undo ? "after" : "before"])
                return answer(peer, "rejected", stale);
              auto *box = preview(
                  raiseWorkspace(),
                  undo ? tr("Undo reviewed rename?")
                       : tr("Approve this rename?"),
                  session_.projectPath() + "\n" + review["address"].toString() +
                      " · " + value["name"].toString() + " → " +
                      review[undo ? "before" : "after"].toString() + "\n\n" +
                      review["rationale"].toString() + "\n\n" +
                      review["evidence"].toString());
              box->setObjectName("InvestigationRename");
              connect(peer, &QLocalSocket::disconnected, box, &QDialog::reject);
              connect(box, &QMessageBox::finished, this,
                      [this, peer, current, review, undo, epoch, revision,
                       verify, stale](int result) {
                        if (result != QMessageBox::Yes)
                          return answer(peer, "cancelled");
                        if (!current())
                          return answer(peer, "rejected", stale);
                        session_.publishReview(
                            review, undo, epoch, revision, verify,
                            [peer, stale](const QString &code,
                                          const QString &reason) {
                              publicationFailed(peer, code, reason, stale);
                            });
                      });
              box->open();
            },
            failed);
      },
      failed);
}
} // namespace neverd::gui
