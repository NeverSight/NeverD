//===- AnswerSchema.h - Structured final answers ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_ANSWERSCHEMA_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_ANSWERSCHEMA_H

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>
#include <nlohmann/json-schema.hpp>

namespace neverd::harness {
class AnswerSchema {
public:
  using EvidenceCheck = std::function<bool(const QString &)>;

  explicit AnswerSchema(const nlohmann::json &schema);
  static std::shared_ptr<const AnswerSchema> load(const QString &path,
                                                  QString &error);
  QString validate(const QString &candidate) const;
  QString bindingInstructions() const;
  QString validateDelivery(const nlohmann::json &value,
                           const EvidenceCheck &canReadEvidence) const;
  // Called after schema validation and normalization of evidence bindings.
  QStringList missingEvidence(const nlohmann::json &value,
                              const QJsonArray &findings) const;
  const QString &text() const { return SchemaText; }
  // This is the model's draft schema. Delivery always uses the declaration.
  const QJsonObject &embeddedSchema() const { return EmbeddedSchema; }
  bool generatesCitationIndex() const { return GeneratesCitationIndex; }

private:
  QString validateValue(const nlohmann::json &value) const;
  nlohmann::json_schema::json_validator Validator;
  nlohmann::json Declaration;
  QString SchemaText;
  QJsonObject EmbeddedSchema;
  bool GeneratesCitationIndex = false;
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_ANSWERSCHEMA_H
