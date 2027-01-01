//===- BytecodeReader.cpp - Read-only VM inputs ---------------------------===//
//
//                         NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep function and instruction IDs local to the selected VM component.
/// A JAR inventory can fit when one report for every method cannot.
//===----------------------------------------------------------------------===//

#include "BytecodeReader.h"

#include "../../common/DocumentKind.h"

#include "DiagnosticText.h"
#include "QueryService.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <utility>

namespace neverd::gui {
namespace {

int initialMember(const QJsonArray &members) {
  int first = -1;
  for (const auto &value : members) {
    const auto member = value.toObject();
    if (!member["selected"].toBool() || !BytecodeReader::selectable(member))
      continue;
    // Respect the reader's selected release. Prefer real bytecode to an
    // annotation, a native declaration, or a bundled copy of the source.
    const int id = member["id"].toInt();
    if (first < 0)
      first = id;
    for (const auto &method : member["methods"].toArray())
      if (method.toObject()["code_bytes"].toInteger() > 0)
        return id;
  }
  return first;
}

QString failure(const QJsonObject &report) {
  if (auto detail = BytecodeReader::diagnostic(report); !detail.isEmpty())
    return detail;
  for (const auto &value : report["components"].toArray()) {
    const auto item = value.toObject();
    if (auto detail = BytecodeReader::diagnostic(item); !detail.isEmpty())
      return QStringLiteral("%1: %2").arg(item["name"].toString(), detail);
  }
  return QCoreApplication::translate("BytecodeReader",
                                     "No readable code was found.");
}

} // namespace

bool BytecodeReader::selectable(const QJsonObject &member) {
  const auto kind = member["kind"].toString();
  return member["status"] == "available" ||
         (kind == "class" && !member["methods"].toArray().isEmpty()) ||
         (kind == "source" && member["status"] == "extracted_source");
}

QString BytecodeReader::diagnostic(const QJsonObject &object) {
  const auto notes = object["diagnostics"].toArray();
  return notes.isEmpty()
             ? QString()
             : workerDiagnostic(notes.first().toObject()["message"].toString());
}

void BytecodeReader::read(QueryService &service, QObject *owner,
                          Completion done) const {
  const auto key = script::operation(kind);
  const auto operation = QString::fromLatin1(key.data(), qsizetype(key.size()));
  QJsonObject payload{{"path", path}};
  const bool inventory = kind == BytecodeKind::Java && component < 0 &&
                         path.endsWith(".jar", Qt::CaseInsensitive);
  if (inventory)
    payload["options"] = QJsonObject{{"inventory", true}};
  else if (kind == BytecodeKind::Java && component >= 0)
    payload["options"] = QJsonObject{{"component", component}};
  else if (kind == BytecodeKind::Python && component >= 0)
    payload["component"] = component;
  service.subscribe(
      {operation,
       payload,
       QueryService::QuerySpec::Latest,
       {},
       QueryService::QuerySpec::Visible},
      owner,
      [input = *this, &service, owner, inventory,
       done = std::move(done)](const QJsonObject &reply) mutable {
        const auto status = reply["status"].toString();
        if (status != QLatin1String("ok")) {
          done({}, workerFailureText(reply, status));
          return;
        }
        const auto report = reply["payload"].toObject();
        if (!input.digest.isEmpty() && report["input_sha256"] != input.digest) {
          done({}, QCoreApplication::translate(
                       "BytecodeReader", "The file changed. Reload it before "
                                         "choosing another component."));
          return;
        }
        if (inventory) {
          const int member = initialMember(report["components"].toArray());
          if (member >= 0) {
            input.component = member;
            input.digest = report["input_sha256"].toString();
            input.read(service, owner, std::move(done));
            return;
          }
        }
        const auto functions = report["functions"].toArray();
        if (functions.isEmpty() ||
            (input.component >= 0 &&
             functions.first().toObject()["component"].toInt(-1) !=
                 input.component)) {
          done({}, failure(report));
          return;
        }
        // Keep the trusted reader identity separate from a human-readable
        // dialect (notably Python packages, .NET and Javascript).
        auto document = report;
        const auto language = script::languageKey(input.kind);
        document.insert(
            "document",
            QString::fromLatin1(language.data(), qsizetype(language.size())));
        done(document, {});
      });
}

} // namespace neverd::gui
