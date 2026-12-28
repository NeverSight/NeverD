//===- TerminalDocument.h - Source and VM evidence ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Document IDs are local to the analysis object. A member, function and
/// line cursor are distinct from native addresses and saved byte offsets.

#ifndef NEVERD_TOOLS_HARNESS_TUI_TERMINALDOCUMENT_H
#define NEVERD_TOOLS_HARNESS_TUI_TERMINALDOCUMENT_H

#include <QList>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <optional>

namespace neverd::harness::terminal {

struct DocumentOrigin {
  QString Id;
  int Choice = -1;
};

struct DocumentTarget {
  QString Object, Language;
  int Component = -1;
  int Function = -1;
  DocumentOrigin Parent = {};
  bool supported() const;
  bool members() const;
  bool instructions() const;
};

struct DocumentRow {
  int Id;
  QString Name, View;
  QStringList Details;
  int Offset = -1;
  QString Excerpt = {};
  QString location() const;
};

struct DocumentPage {
  DocumentTarget Target;
  QString View, Title, Text, Syntax, Filter;
  QStringList Locations;
  QList<DocumentRow> Rows;
  int Next = -1;
  bool Matches = false;
  bool list() const {
    return Matches || View == "functions" || View == "components";
  }
};

QString documentFilterError(const QString &filter);
std::optional<DocumentPage> documentPage(const QVariantMap &record,
                                         const QVariantList &objects,
                                         const QString &header);

} // namespace neverd::harness::terminal
#endif
