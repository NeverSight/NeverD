//===- AnswerSchema.cpp - Structured final answers ------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "AnswerSchema.h"

#include "Config.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>

namespace neverd::harness {
namespace {
bool needsSchemaRoot(const nlohmann::json &schema) {
  if (schema.is_object() && (schema.contains("$id") || schema.contains("$ref")))
    return true;
  return schema.is_structured() &&
         std::any_of(schema.begin(), schema.end(), needsSchemaRoot);
}

class SchemaErrors final : public nlohmann::json_schema::error_handler {
public:
  QStringList Messages;
  void error(const nlohmann::json::json_pointer &pointer,
             const nlohmann::json &, const std::string &reason) override {
    Messages.append(
        QString::fromStdString("$" + pointer.to_string() + ": " + reason));
  }
};
} // namespace

AnswerSchema::AnswerSchema(const nlohmann::json &schema)
    : Validator(nullptr, nlohmann::json_schema::default_string_format_check),
      Declaration(schema), SchemaText(QString::fromStdString(schema.dump())) {
  // Validate the declaration before compiling its local references.
  static const nlohmann::json_schema::json_validator meta(
      nlohmann::json_schema::draft7_schema_builtin, nullptr,
      [](const std::string &, const std::string &) {});
  meta.validate(schema);
  if (schema.is_object() && schema.contains("$schema")) {
    const auto dialect = schema.at("$schema").get<std::string>();
    if (dialect != "http://json-schema.org/draft-07/schema#" &&
        dialect != "https://json-schema.org/draft-07/schema#" &&
        dialect != "http://json-schema.org/draft-07/schema" &&
        dialect != "https://json-schema.org/draft-07/schema")
      throw std::invalid_argument(
          QCoreApplication::translate("neverd::harness::HarnessServer",
                                      "Only JSON Schema draft 7 is supported.")
              .toStdString());
  }
  Validator.set_root_schema(schema);
  if (schema.is_object() && !needsSchemaRoot(schema)) {
    EmbeddedSchema = QJsonDocument::fromJson(SchemaText.toUtf8()).object();
    EmbeddedSchema.remove("$schema");
    // Expose only model-authored fields in the draft. The validator keeps
    // the original declaration including the generated citation index.
    auto properties = EmbeddedSchema.value("properties").toObject();
    const auto urls = properties.value("evidence_urls").toObject();
    if (urls["type"] == "array") {
      auto required = EmbeddedSchema.value("required").toArray();
      const auto index =
          std::find(required.begin(), required.end(), "evidence_urls");
      if (index != required.end()) {
        GeneratesCitationIndex = true;
        properties.remove("evidence_urls");
        EmbeddedSchema["properties"] = properties;
        required.erase(index);
        EmbeddedSchema["required"] = required;
      }
    }
  }
}

std::shared_ptr<const AnswerSchema> AnswerSchema::load(const QString &path,
                                                       QString &error) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    error = file.errorString();
    return {};
  }
  if (file.size() > kMaxStateBytes) {
    error = QCoreApplication::translate(
        "neverd::harness::HarnessServer",
        "Output schema exceeds the document size limit.");
    return {};
  }
  try {
    const auto bytes = file.readAll();
    return std::make_shared<AnswerSchema>(
        nlohmann::json::parse(bytes.constBegin(), bytes.constEnd()));
  } catch (const std::exception &e) {
    error = QString::fromUtf8(e.what());
    return {};
  }
}

QString AnswerSchema::bindingInstructions() const {
  QString path = "/items";
  const auto properties = EmbeddedSchema["properties"].toObject();
  for (const auto &name : EmbeddedSchema["required"].toArray()) {
    const auto key = name.toString();
    const auto field = properties[key].toObject();
    if (field["type"] != "array" || key == "evidence_urls" ||
        field["maxItems"].toInt(2) < 2 ||
        field["items"].toObject()["type"] == "object")
      continue;
    path = QString::fromStdString(
        (nlohmann::json::json_pointer{} / key.toStdString()).to_string());
    break;
  }
  return QStringLiteral("JSON pointer in value. One per item (%1/0, %1/1). "
                        "Use %1 only for an empty list.")
      .arg(path);
}

QString AnswerSchema::validate(const QString &candidate) const {
  try {
    const auto bytes = candidate.toUtf8();
    const auto value =
        nlohmann::json::parse(bytes.constBegin(), bytes.constEnd());
    return validateValue(value);
  } catch (const std::exception &e) {
    return QString::fromUtf8(e.what());
  }
}

QString AnswerSchema::validateValue(const nlohmann::json &value) const {
  SchemaErrors errors;
  Validator.validate(value, errors);
  errors.Messages.removeDuplicates();
  return errors.Messages.join('\n');
}

QString
AnswerSchema::validateDelivery(const nlohmann::json &value,
                               const EvidenceCheck &canReadEvidence) const {
  QStringList issues;
  if (const auto error = validateValue(value); !error.isEmpty())
    issues.append(error);
  if (!value.is_object() || !value.contains("evidence_urls") ||
      !value.at("evidence_urls").is_array())
    return issues.join('\n');

  const QString prefix = "nd-evidence://";
  for (const auto &link : value.at("evidence_urls")) {
    if (!link.is_string())
      continue;
    const auto url = QString::fromStdString(link.get<std::string>());
    if (url.startsWith(prefix) && !canReadEvidence(url.mid(prefix.size())))
      issues.append("Evidence in /evidence_urls is unavailable in this task: " +
                    url);
  }
  issues.removeDuplicates();
  return issues.join('\n');
}

QStringList AnswerSchema::missingEvidence(const nlohmann::json &value,
                                          const QJsonArray &findings) const {
  using Json = nlohmann::json;
  using Pointer = Json::json_pointer;
  QSet<QString> bound;
  for (const auto &item : findings) {
    const auto finding = item.toObject();
    if (!finding.contains("field"))
      continue;
    // A binding inside an object also identifies its containing list item.
    Pointer path(finding["field"].toString().toStdString());
    const auto &field = value.at(path);
    // A scoped miss can document an empty collection. It cannot establish
    // a scalar (including false) or an individual member of a nonempty list.
    if (finding["status"] == "not_observed" &&
        !(field.is_structured() && field.empty()))
      continue;
    if (field.is_null() && finding["field_status"] != "observed_null")
      continue;
    while (!path.empty()) {
      bound.insert(QString::fromStdString(path.to_string()));
      path.pop_back();
    }
  }

  QStringList missing;
  const Json unspecified;
  const auto check = [&](auto &self, const Json &declaration, const Json &data,
                         const Pointer &path) -> void {
    // Required properties may live behind the same local references used by
    // a standalone schema. Only walk references along the submitted value.
    const auto *definition = &declaration;
    QSet<const Json *> visited;
    while (definition->contains("$ref") && !visited.contains(definition)) {
      visited.insert(definition);
      const auto &ref = definition->at("$ref").get_ref<const std::string &>();
      definition = &unspecified;
      if (ref == "#") {
        definition = &Declaration;
      } else if (ref.starts_with("#/")) {
        const Pointer target(ref.substr(1));
        if (Declaration.contains(target))
          definition = &Declaration.at(target);
      }
    }
    const auto &schema = *definition;
    if (data.is_array() && !data.empty()) {
      const auto items = schema.find("items");
      for (size_t i = 0; i < data.size(); ++i) {
        const auto *element = &unspecified;
        if (items != schema.end()) {
          if (!items->is_array())
            element = &*items;
          else if (i < items->size())
            element = &items->at(i);
        }
        self(self, *element, data[i], path / std::to_string(i));
      }
      return;
    }
    const auto required = schema.find("required");
    if (data.is_object() && required != schema.end() && !required->empty()) {
      const auto properties = schema.find("properties");
      for (const auto &name : *required) {
        const auto &key = name.get_ref<const std::string &>();
        // The delivery layer generates the citation list from these bindings.
        if (!data.contains(key) ||
            (path.empty() && key == "evidence_urls" && data.at(key).is_array()))
          continue;
        const auto child = path / key;
        if (properties != schema.end() && properties->contains(key))
          self(self, properties->at(key), data.at(key), child);
        else
          self(self, unspecified, data.at(key), child);
      }
      return;
    }
    const auto field = QString::fromStdString(path.to_string());
    if (!path.empty() && !bound.contains(field))
      missing.append(field);
  };
  check(check, Declaration, value, Pointer{});
  return missing;
}
} // namespace neverd::harness
