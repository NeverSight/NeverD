//===- SingleLineText.h - Single-line display copies ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Normalize explicit line breaks before width elision. Original metadata,
/// copied evidence and accessible text retain their complete values.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_SINGLELINETEXT_H
#define NEVERD_GUI_APP_SINGLELINETEXT_H

#include <QChar>
#include <QFontMetricsF>
#include <QString>
#include <QTextBoundaryFinder>
#include <algorithm>
#include <initializer_list>

namespace neverd::gui {
inline QString singleLineDisplayText(QString Text) {
  for (const auto Break :
       {QChar('\r'), QChar('\n'), QChar(QChar::LineSeparator),
        QChar(QChar::ParagraphSeparator)})
    Text.replace(Break, QLatin1Char(' '));
  return Text;
}

// Qt shapes the complete text before eliding it, including while a table
// measures offscreen rows. Keep Qt in charge of the final cut and of bidi
// layout. Use a smaller source only if both displayed ends fit inside it.
inline QString middleElisionSource(const QString &Text,
                                   const QFontMetricsF &Metrics, qreal Width,
                                   qsizetype Edge) {
  if (Text.size() <= 2 * Edge)
    return Text;
  QTextBoundaryFinder Breaks(QTextBoundaryFinder::Grapheme, Text);
  Breaks.setPosition(Edge + 1);
  const auto Prefix = Breaks.toPreviousBoundary();
  Breaks.setPosition(Text.size() - Edge - 1);
  const auto Suffix = Breaks.toNextBoundary();
  const auto Sample = Text.left(Prefix) + Text.mid(Suffix);
  if (Metrics.elidedText(Sample, Qt::ElideMiddle, Width).size() <
      std::min(Prefix, Text.size() - Suffix))
    return Sample;
  return Text;
}
} // namespace neverd::gui

#endif // NEVERD_GUI_APP_SINGLELINETEXT_H
