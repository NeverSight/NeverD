//===- ChatDelivery.h - User-declared chat output constraints ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_CHATDELIVERY_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_CHATDELIVERY_H

#include <QSet>
#include <QString>
#include <memory>
#include <optional>

namespace neverd::harness {
class AnswerSchema;

/// A declaration belongs to one plain user turn, never to model output or
/// restored context. No declaration is different from a failed check.
class ChatDelivery {
public:
  enum class Kind { None, Fields, Json, Csv };
  static std::optional<ChatDelivery> parse(QStringView prompt);
  Kind kind() const { return Format; }
  bool active() const { return Format != Kind::None; }
  bool accepts(const QString &text) const;

private:
  struct Range {
    int First, Last;
    QSet<int> Omit;
  };
  Kind Format = Kind::None;
  QString Separator, Ending;
  int Columns = 0, Column = 0;
  std::optional<Range> Sequence;
  std::shared_ptr<const AnswerSchema> Schema;
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_CHATDELIVERY_H
