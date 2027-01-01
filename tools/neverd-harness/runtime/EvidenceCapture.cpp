//===- EvidenceCapture.cpp - Materialize ND snapshot pages ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "EvidenceCapture.h"

#include "models/ModelProfile.h"
#include "project/EvidenceStore.h"

#include <QFileInfo>
#include <QJsonDocument>
#include <QUrlQuery>
#include <algorithm>

namespace neverd::harness {
EvidenceCapture::EvidenceCapture(AnalysisSession *engine)
    : QObject(engine), Engine(engine) {}
EvidenceCapture *EvidenceCapture::captureAndSave(
    AnalysisSession *engine, Project project, AnalysisObject object,
    QString runId, QString tool, QJsonObject arguments, QJsonObject result,
    AnalysisSession::Done done) {
  const auto location = result.take("desktopLocation").toObject();
  const auto attached = result.take("attachedLocation").toObject();
  auto evidence = EvidenceStore::descriptor(project, object, runId, tool,
                                            arguments, result);
  if (!location.isEmpty() && engine->native() &&
      !location["revision"].toString().isEmpty() &&
      location["revision"] == evidence["revision"]) {
    if (location.contains("document") && tool == "read_script_code") {
      evidence["documentLocation"] = location;
    } else {
      evidence["location"] = location;
      evidence["address"] = location["address"];
      evidence["analysisProject"] = QFileInfo(object.Path).canonicalFilePath();
    }
  }
  if (engine->attachedWorker() && !attached["revision"].toString().isEmpty() &&
      attached["revision"] == evidence["revision"]) {
    evidence["attachedLocation"] = attached;
    if (!attached.contains("document"))
      evidence["address"] = attached["address"];
  }
  evidence["analysisSession"] = engine->identity();
  if (engine->attached())
    evidence["attachedSession"] = true;
  auto *capture = new EvidenceCapture(engine);
  connect(
      capture, &EvidenceCapture::finished, capture,
      [project, result, evidence, done = std::move(done)](
          const QString &text, bool complete, const QString &issue) mutable {
        evidence["complete"] = complete;
        evidence["issue"] = issue;
        QString error;
        if (!EvidenceStore::save(project, evidence, text, error)) {
          done({{"error", tr("Cannot save ND evidence: %1").arg(error)}});
          return;
        }
        result["evidence_id"] = evidence["id"];
        result["evidence_url"] = "nd-evidence://" + evidence["id"].toString();
        result["evidence_complete"] = complete;
        if (!complete)
          result["evidence_issue"] = issue;
        done(result);
      });
  QTimer::singleShot(0, capture, [capture, result] { capture->start(result); });
  return capture;
}
void EvidenceCapture::start(const QJsonObject &result) {
  const auto metadata = EvidenceStore::resultMetadata(result);
  URI = metadata["resource_uri"].toString();
  Revision = metadata["revision"].toString();
  if (URI.isEmpty()) {
    Text = EvidenceStore::resultText(result);
    finish(true);
    return;
  }
  Total = metadata["total_characters"].toInteger(-1);
  if (!URI.startsWith("neverd://result/") || Total < 0 ||
      Total > model_limits::kMaxResponseBytes) {
    finish(false, tr("Unsupported ND snapshot identity or size."));
    return;
  }
  next();
}
void EvidenceCapture::next() {
  if (Cancelled || !Engine) {
    finish(false, tr("Evidence capture was interrupted; only captured pages "
                     "are available."));
    return;
  }
  QUrl uri(URI);
  QUrlQuery query;
  query.addQueryItem("offset", QString::number(Offset));
  if (!Revision.isEmpty())
    query.addQueryItem("expected_revision", Revision);
  uri.setQuery(query);
  Request =
      Engine->readResource(uri.toString(), [this](const QJsonObject &result) {
        Request = 0;
        if (result.contains("error")) {
          finish(false, result["error"].toString());
          return;
        }
        const auto page =
            QJsonDocument::fromJson(EvidenceStore::resultText(result).toUtf8())
                .object();
        if (page["offset"].toInteger(-1) != Offset ||
            !page["text"].isString() ||
            page["total_characters"].toInteger(-1) != Total ||
            (!Revision.isEmpty() && page["revision"] != Revision) ||
            !page["complete"].isBool()) {
          finish(false,
                 tr("ND returned an inconsistent evidence snapshot page."));
          return;
        }
        // neverd://result offsets count Unicode scalar values. Leave only
        // the verified prefix saved if a page skips text or ends early.
        const auto text = page["text"].toString();
        const auto end =
            Offset + std::count_if(text.cbegin(), text.cend(),
                                   [](QChar c) { return !c.isLowSurrogate(); });
        const auto complete = page["complete"].toBool();
        if (!complete && end == Offset) {
          finish(false, tr("ND snapshot pagination did not advance."));
          return;
        }
        if (end > Total || complete != (end == Total) ||
            (!complete && page["next_offset"].toInteger(-1) != end)) {
          finish(false,
                 tr("ND returned an inconsistent evidence snapshot page."));
          return;
        }
        Text += text;
        if (complete) {
          finish(true);
          return;
        }
        Offset = end;
        QTimer::singleShot(0, this, &EvidenceCapture::next);
      });
}
void EvidenceCapture::cancel() {
  Cancelled = true;
  if (Engine && Request)
    Engine->cancel(Request);
  else
    finish(false, tr("Evidence capture cancelled."));
}
void EvidenceCapture::finish(bool complete, const QString &issue) {
  if (Finished)
    return;
  Finished = true;
  emit finished(Text, complete, issue);
  deleteLater();
}
} // namespace neverd::harness
