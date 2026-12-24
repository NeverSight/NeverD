//===- RecordDetails.h - Plain text with supporting details -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A single selectable document for a selected record and its metadata.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_RECORDDETAILS_H
#define NEVERD_GUI_APP_RECORDDETAILS_H

#include <QList>
#include <QPlainTextEdit>
#include <QString>
#include <QTextEdit>

namespace neverd::gui {

class RecordDetails final : public QPlainTextEdit {
public:
  explicit RecordDetails(QWidget *Parent);
  void clearRecord();

  // Callers supply separators along with the literal text. Never infer
  // the boundaries from newlines or markup in a note or manifest.
  void setRecord(const QString &Title, const QString &Lead, const QString &Body,
                 const QString &Footer);

private:
  void styleMetadata(QList<QTextEdit::ExtraSelection> Spans);
};

} // namespace neverd::gui

#endif // NEVERD_GUI_APP_RECORDDETAILS_H
