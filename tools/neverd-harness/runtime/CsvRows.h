//===- CsvRows.h - Exact CSV cell decoding ---------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared record parser for declared replies and ordered file evidence.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_CSVROWS_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_CSVROWS_H

#include <QJsonArray>
#include <QString>
#include <QStringView>

namespace neverd::harness {
// RFC-style headerless records. Keep cell contents verbatim, including
// doubled quotes and embedded line breaks. Never pad or discard a column.
// With no declared width use the first record, including the header.
inline bool parseCsvRows(QStringView text, QJsonArray &rows,
                         qsizetype width = 0) {
  QJsonArray row;
  QString cell;
  bool quoted = false, closed = false;
  for (qsizetype i = 0; i < text.size(); ++i) {
    const auto c = text[i];
    if (quoted) {
      if (c != u'"')
        cell += c;
      else if (i + 1 < text.size() && text[i + 1] == u'"') {
        cell += c;
        ++i;
      } else {
        quoted = false;
        closed = true;
      }
    } else if (c == u',' || c == u'\n' || c == u'\r') {
      row.append(cell);
      cell.clear();
      closed = false;
      if (c == u',')
        continue;
      if (c == u'\r' && (++i == text.size() || text[i] != u'\n'))
        return false;
      if (!width)
        width = row.size();
      if (row.size() != width)
        return false;
      rows.append(row);
      row = {};
    } else if (closed || (c == u'"' && !cell.isEmpty()))
      return false;
    else if (c == u'"')
      quoted = true;
    else
      cell += c;
  }
  if (quoted)
    return false;
  if (!text.endsWith(u'\n')) {
    row.append(cell);
    if (width && row.size() != width)
      return false;
    rows.append(row);
  }
  return !rows.isEmpty();
}
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_CSVROWS_H
