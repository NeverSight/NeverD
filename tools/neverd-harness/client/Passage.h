//===- Passage.h - Rendered chat selections --------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Capture and resolve a quote in the UTF-16 buffer of one rendered message.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_CLIENT_PASSAGE_H
#define NEVERD_TOOLS_HARNESS_CLIENT_PASSAGE_H

#include "../Config.h"

#include <QJsonValue>
#include <QList>
#include <QString>
#include <QStringView>
#include <QVariantMap>
#include <algorithm>

namespace neverd::harness::passage {

// Both text controls expose Qt's paragraph separators as LF when quoting.
// Keep all other characters, including hard spaces and frame boundaries.
inline bool matchesAt(const QString &body, int start, const QString &text) {
  if (start < 0 || start > body.size() || text.size() > body.size() - start)
    return false;
  const auto selected = QStringView(body).sliced(start, text.size());
  return selected == text ||
         selected.toString().replace(QChar::ParagraphSeparator, '\n') == text;
}

inline QVariantMap select(const QString &messageId, int version,
                          const QString &body, int start, const QString &text) {
  if (messageId.isEmpty() || text.trimmed().isEmpty() || !text.isValidUtf16() ||
      !matchesAt(body, start, text))
    return {};
  const auto end = start + text.size();
  auto first = std::max<qsizetype>(0, start - kPassageContextCharacters);
  auto last = std::min(body.size(), end + kPassageContextCharacters);
  if (body.at(first).isLowSurrogate())
    ++first;
  if (body.at(last - 1).isHighSurrogate())
    --last;
  return {{"messageId", messageId},
          {"version", std::max(1, version)},
          {"start", start},
          {"text", text},
          {"prefix", body.sliced(first, start - first)},
          {"suffix", body.sliced(end, last - end)}};
}

// Fold whitespace runs only for comparison. The returned selection must
// still index the original buffer, not the comparison string.
inline QString foldSpaces(QStringView text,
                          QList<qsizetype> *offsets = nullptr) {
  QString result;
  result.reserve(text.size());
  for (qsizetype i = 0; i < text.size(); ++i) {
    auto c = text.at(i);
    if (c.isSpace()) {
      if (result.endsWith(' '))
        continue;
      c = ' ';
    }
    if (offsets)
      offsets->append(i);
    result += c;
  }
  if (offsets)
    offsets->append(text.size());
  return result;
}

// The transcript owns message and version identity. Never break a tie in
// the rendered text using an old offset: a new copy can occupy that offset.
inline QVariantMap locate(const QString &body, const QVariantMap &anchor) {
  const auto start = QJsonValue::fromVariant(anchor.value("start")).toInt(-1);
  const auto text = anchor.value("text").toString();
  if (start < 0 || text.trimmed().isEmpty() || !text.isValidUtf16())
    return {};
  if (!anchor.contains("version") && !anchor.contains("prefix") &&
      !anchor.contains("suffix")) {
    if (!matchesAt(body, start, text))
      return {};
    return {{"start", start}, {"end", start + text.size()}};
  }

  QList<qsizetype> offsets;
  const auto rendered = foldSpaces(body, &offsets);
  const auto needle = foldSpaces(text);
  auto prefix = foldSpaces(anchor.value("prefix").toString());
  auto suffix = foldSpaces(anchor.value("suffix").toString());
  // A run straddling either selection edge belongs to the needle once.
  if (needle.startsWith(' ') && prefix.endsWith(' '))
    prefix.chop(1);
  if (needle.endsWith(' ') && suffix.startsWith(' '))
    suffix.remove(0, 1);

  qsizetype best = -1;
  int bestContext = -1;
  for (auto pos = rendered.indexOf(needle); pos >= 0;
       pos = rendered.indexOf(needle, pos + 1)) {
    const auto before = QStringView(rendered).first(pos);
    const auto after = QStringView(rendered).sliced(pos + needle.size());
    const int context =
        (!prefix.trimmed().isEmpty() && before.endsWith(prefix)) +
        (!suffix.trimmed().isEmpty() && after.startsWith(suffix));
    if (context > bestContext) {
      best = pos;
      bestContext = context;
    } else if (context == bestContext)
      best = -1;
  }
  if (best < 0)
    return {};

  const auto limit = best + needle.size();
  auto first = offsets.at(best);
  auto last = offsets.at(limit);
  // Selections can start or end partway through a run of spaces.
  const auto trimmed = QStringView(text).trimmed();
  const auto leading = trimmed.data() - text.constData();
  const auto trailing = text.size() - leading - trimmed.size();
  if (leading)
    first = std::max(first, offsets.at(best + 1) - leading);
  if (trailing)
    last = std::min(last, offsets.at(limit - 1) + trailing);
  return {{"start", first}, {"end", last}};
}

} // namespace neverd::harness::passage

#endif // NEVERD_TOOLS_HARNESS_CLIENT_PASSAGE_H
