//===- FilterExcerpt.h - Keep a filter hit in view -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Single-line picker labels in the workbench and standalone Harness.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_FILTEREXCERPT_H
#define NEVERD_GUI_APP_FILTEREXCERPT_H

#include <QFontMetricsF>
#include <QString>
#include <QStringList>

namespace neverd::gui {

/// Prefer the normal cut. Only move it when it would hide a word the
/// reader typed. Keep some context before the hit and as much of the
/// distinguishing suffix as will fit. Never shorten the underlying value.
inline QString filterExcerpt(const QString &text, const QStringList &words,
                             const QFontMetricsF &metrics, qreal width,
                             Qt::TextElideMode mode) {
  const auto shown = metrics.elidedText(text, mode, width);
  if (shown == text)
    return shown;
  for (auto it = words.crbegin(); it != words.crend(); ++it) {
    const auto &word = *it;
    const auto at = text.indexOf(word, 0, Qt::CaseInsensitive);
    if (at < 0 || word.isEmpty() || shown.contains(word, Qt::CaseInsensitive))
      continue;
    const auto end = metrics.elidedText(text, Qt::ElideLeft, width);
    if (end.contains(word, Qt::CaseInsensitive))
      return end;
    const auto mark = metrics.horizontalAdvance(QStringLiteral("…"));
    const auto hitWidth = metrics.horizontalAdvance(text.mid(at, word.size()));
    // Don't trade distinct names for identical fragments of a long query.
    if (width < hitWidth + 2 * mark)
      continue;
    const auto lead = qMax(mark, qMin(width / 3, width - hitWidth - mark));
    const auto before = metrics.elidedText(text.left(at), Qt::ElideLeft, lead);
    const auto excerpt =
        metrics.elidedText(before + text.mid(at), Qt::ElideRight, width);
    if (excerpt.contains(word, Qt::CaseInsensitive))
      return excerpt;
  }
  return shown;
}

} // namespace neverd::gui

#endif // NEVERD_GUI_APP_FILTEREXCERPT_H
