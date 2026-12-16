//===- ArmFunctionModes.cpp - Asserted ARM and Thumb function modes -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Read and save the function modes of an object's load choice through the
/// worker, which owns the choice kept beside the file.
///
//===----------------------------------------------------------------------===//

#include "ArmFunctionModes.h"

#include "Config.h"
#include "WorkerSession.h"
#include "common/binary/ARMModes.h"
#include "project/EvidenceStore.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>

namespace neverd::harness::arm_function_modes {
namespace {
struct Text {
  Q_DECLARE_TR_FUNCTIONS(neverd::harness::ArmFunctionModes)
};

/// The address of a mode map's key, or nothing where it is not one.
std::optional<quint32> address(const QString &key) {
  static const QRegularExpression pattern("^0[xX][0-9a-fA-F]{1,8}$");
  if (!pattern.match(key).hasMatch())
    return std::nullopt;
  return key.mid(2).toUInt(nullptr, 16);
}
QString spelled(quint32 value) { return "0x" + QString::number(value, 16); }

/// \p modes by address; nothing where a key is no address, a mode is neither
/// ARM nor Thumb, or two keys spell one address.
std::optional<QMap<quint32, QString>> ordered(const QJsonObject &modes) {
  QMap<quint32, QString> result;
  for (auto entry = modes.begin(); entry != modes.end(); ++entry) {
    const auto at = address(entry.key());
    const auto mode = entry.value().toString();
    if (!at || (mode != "arm" && mode != "thumb") || result.contains(*at))
      return std::nullopt;
    result.insert(*at, mode);
  }
  return result;
}

QString failure(const QJsonObject &result) {
  const auto text = result["error"].toObject()["message"].toString().trimmed();
  return text.isEmpty() ? Text::tr("NeverD did not answer.") : text;
}

/// One reading or saving of an object's function modes.
class Job final : public QObject {
public:
  AnalysisObject Object;
  QJsonObject Modes;
  QString Program;
  int Seconds = 0;
  bool Saving = false;
  WorkerSession *Session = nullptr;
  Done Finished;
  QJsonObject Saved;
  QJsonArray Decoded;
  QList<quint32> Shown;

  explicit Job(QObject *owner) : QObject(owner) {}

  /// A new worker with the object open: \p choice saved where it is given.
  void open(const QJsonObject &choice, WorkerSession::Done ready) {
    Session = new WorkerSession(this);
    Session->start(Program, Object, choice.isEmpty(), Seconds, std::move(ready),
                   choice);
  }
  void finish(QJsonObject result) {
    auto done = std::exchange(Finished, nullptr);
    const auto close = [this, done = std::move(done),
                        result = std::move(result)] {
      if (done)
        done(result);
      deleteLater();
    };
    if (Session)
      Session->stop(close);
    else
      close();
  }
  void fail(const QString &message) { finish({{"error", message}}); }

  void start() {
    open({}, [this](const QJsonObject &result) {
      if (result["status"] != "ok") {
        fail(failure(result));
        return;
      }
      const auto image = result["payload"].toObject();
      const auto choice = image["load_options"].toObject();
      const bool supported = image["architecture"] == "arm" &&
                             choice["loader"].toString("auto") == "auto";
      const auto modes = choice["arm_function_modes"].toObject();
      if (!Saving) {
        finish({{"supported", supported},
                {"modes", modes},
                {"text", text(modes)}});
        return;
      }
      if (!supported) {
        fail(unsupported());
        return;
      }
      // The reading session ends before the writing one takes the file.
      auto *reading = std::exchange(Session, nullptr);
      reading->stop([this, reading] {
        reading->deleteLater();
        save();
      });
    });
  }
  void save() {
    open({{"arm_function_modes", Modes}}, [this](const QJsonObject &result) {
      if (result["status"] != "ok") {
        fail(failure(result));
        return;
      }
      Saved = result["payload"]
                  .toObject()["load_options"]
                  .toObject()["arm_function_modes"]
                  .toObject();
      const auto asserted = ordered(Saved);
      if (!asserted || asserted != ordered(Modes)) {
        fail(Text::tr("NeverD did not keep the function modes as entered."));
        return;
      }
      Shown = asserted->keys().mid(0, kFunctionModePreviewFunctions);
      preview();
    });
  }
  /// What the next shown function begins with, then the answer.
  void preview() {
    if (Decoded.size() == Shown.size()) {
      finish({{"modes", Saved},
              {"text", text(Saved)},
              {"decoded", Decoded},
              {"more", ordered(Saved)->size() - Shown.size()}});
      return;
    }
    const auto at = Shown[Decoded.size()];
    Session->request(
        "disasm",
        {{"address", spelled(at)}, {"limit", kFunctionModePreviewInstructions}},
        false, [this, at](const QJsonObject &result) {
          QStringList code;
          for (const auto &item :
               result["payload"].toObject()["items"].toArray()) {
            const auto row = item.toObject();
            code.append(
                QString("%1 %2")
                    .arg(row["mnemonic"].toString(), row["operands"].toString())
                    .trimmed());
          }
          Decoded.append(QJsonObject{{"address", spelled(at)},
                                     {"mode", ordered(Saved)->value(at)},
                                     {"code", code.join("; ")},
                                     {"issue", result["status"] == "ok"
                                                   ? QString()
                                                   : failure(result)}});
          preview();
        });
  }
};

void run(const QString &worker, const AnalysisObject &object,
         const QJsonObject *modes, int timeoutSeconds, QObject *owner,
         Done done) {
  auto *job = new Job(owner);
  job->Object = object;
  job->Program = worker;
  job->Seconds = timeoutSeconds;
  job->Finished = std::move(done);
  if (modes) {
    job->Modes = *modes;
    job->Saving = true;
  }
  job->start();
}
} // namespace

QString unsupported() {
  return Text::tr("ARM/Thumb function modes apply to a 32-bit ARM image that "
                  "NeverD loads by its own format. This object is not one.");
}

bool refusedForMode(const QJsonObject &result) {
  const auto answer =
      QJsonDocument::fromJson(EvidenceStore::resultText(result).toUtf8());
  return answer.object()["error"].toObject()["code"].toString() ==
         binary_tools::arm_modes::UnknownModeCode;
}

std::optional<QString> refusedFunction(const QJsonObject &result) {
  const auto error =
      QJsonDocument::fromJson(EvidenceStore::resultText(result).toUtf8())
          .object()["error"]
          .toObject();
  if (error["code"].toString() != binary_tools::arm_modes::UnknownModeCode ||
      !error["function"].isString())
    return std::nullopt;
  return error["function"].toString();
}

bool namesMode(const QString &text) {
  static const QRegularExpression entry(
      QStringLiteral("0[xX][0-9a-fA-F]{1,8}\\s*[:\uFF1A]\\s*(arm|thumb)\\b"),
      QRegularExpression::CaseInsensitiveOption);
  return entry.match(text).hasMatch();
}

QString deliveryRequest(const QStringList &objects) {
  return QStringLiteral(
             "Reads of %1 were refused because the image does not record "
             "whether the code is ARM or Thumb. The user can assert that for "
             "good, in the object's menu under ARM/Thumb function modes, "
             "only if told what to enter. Resubmit with a caveat that lists "
             "each function entry you identified with its mode, written "
             "0xADDRESS:arm or 0xADDRESS:thumb and separated by commas, so "
             "that the user can paste the list. If you cannot tell an "
             "entry's mode, say so in the caveat instead.")
      .arg(objects.join(", "));
}

std::optional<QJsonObject> assumedModes(const QJsonObject &result) {
  if (result.contains("error"))
    return std::nullopt;
  const auto answer =
      QJsonDocument::fromJson(EvidenceStore::resultText(result).toUtf8())
          .object();
  const auto assumed = answer.value("assumed");
  if (!assumed.isObject())
    return std::nullopt;
  return assumed.toObject();
}

bool namesEvery(const QString &text, const QJsonObject &modes) {
  for (auto entry = modes.begin(); entry != modes.end(); ++entry) {
    const auto at = address(entry.key());
    if (!at)
      return false;
    // The address as written in any case and with leading zeros, then its
    // mode: what an answer or a pasted list has.
    const QRegularExpression named(
        QStringLiteral("0[xX]0*%1\\s*[:\uFF1A]\\s*%2\\b")
            .arg(QString::number(*at, 16), entry.value().toString()),
        QRegularExpression::CaseInsensitiveOption);
    if (!named.match(text).hasMatch())
      return false;
  }
  return true;
}

QString assumptionRequest(const QMap<QString, QJsonObject> &assumed) {
  QStringList objects;
  for (auto entry = assumed.begin(); entry != assumed.end(); ++entry)
    objects.append(
        QStringLiteral("%1 (%2)").arg(entry.key(), text(entry.value())));
  return QStringLiteral(
             "You decoded %1 with ARM/Thumb modes you assumed. They are your "
             "reading of the bytes, not the image's record. Resubmit with a "
             "caveat that lists each assumed mode as written here, "
             "0xADDRESS:arm or 0xADDRESS:thumb separated by commas, so that "
             "the user can check them and assert them under ARM/Thumb "
             "function modes.")
      .arg(objects.join("; "));
}

std::optional<QJsonObject> parse(const QString &text) {
  // Entries as ADDRESS:mode. Between them stands a comma, as the workbench
  // asks for, or what a list copied from an answer has: a semicolon, an
  // ideographic comma, spaces or line ends.
  static const QRegularExpression entry(
      QStringLiteral("(0[xX][0-9a-fA-F]+)\\s*[:\uFF1A]\\s*([A-Za-z0-9]+)"));
  static const QRegularExpression between(
      QStringLiteral("^[\\s,;\uFF0C\u3001\uFF1B]*$"));
  QJsonObject modes;
  QMap<quint32, QString> seen;
  qsizetype end = 0;
  for (auto found = entry.globalMatch(text); found.hasNext();) {
    const auto match = found.next();
    if (!between.match(text.mid(end, match.capturedStart() - end)).hasMatch())
      return std::nullopt;
    const auto at = address(match.captured(1));
    const auto mode = match.captured(2).toLower();
    if (!at || (mode != "arm" && mode != "thumb") || seen.contains(*at))
      return std::nullopt;
    seen.insert(*at, mode);
    modes.insert(spelled(*at), mode);
    end = match.capturedEnd();
  }
  if (!between.match(text.mid(end)).hasMatch())
    return std::nullopt;
  return modes;
}

QString text(const QJsonObject &modes) {
  const auto byAddress = ordered(modes);
  if (!byAddress)
    return {};
  QStringList entries;
  for (auto entry = byAddress->begin(); entry != byAddress->end(); ++entry)
    entries.append(spelled(entry.key()) + ':' + entry.value());
  return entries.join(", ");
}

void read(const QString &worker, const AnalysisObject &object,
          int timeoutSeconds, QObject *owner, Done done) {
  run(worker, object, nullptr, timeoutSeconds, owner, std::move(done));
}

void apply(const QString &worker, const AnalysisObject &object,
           const QJsonObject &modes, int timeoutSeconds, QObject *owner,
           Done done) {
  run(worker, object, &modes, timeoutSeconds, owner, std::move(done));
}

} // namespace neverd::harness::arm_function_modes
