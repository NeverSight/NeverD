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

#include <QCoreApplication>
#include <QJsonArray>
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

std::optional<QJsonObject> parse(const QString &text) {
  QJsonObject modes;
  if (text.trimmed().isEmpty())
    return modes;
  QMap<quint32, QString> seen;
  for (const auto &entry : text.split(',')) {
    const auto parts = entry.split(':');
    if (parts.size() != 2)
      return std::nullopt;
    const auto at = address(parts[0].trimmed());
    const auto mode = parts[1].trimmed().toLower();
    if (!at || (mode != "arm" && mode != "thumb") || seen.contains(*at))
      return std::nullopt;
    seen.insert(*at, mode);
    modes.insert(spelled(*at), mode);
  }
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
