//===- ProjectText.h - Local project text storage -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Share load, save and conflict checks between manual Harness editors.

#ifndef NEVERD_TOOLS_HARNESS_CLIENT_PROJECTTEXT_H
#define NEVERD_TOOLS_HARNESS_CLIENT_PROJECTTEXT_H

#include <QByteArray>
#include <QStringList>

namespace neverd::harness {
/// Exclude Git metadata, Harness state and the original investigation inputs.
/// Accept only literal paths below this project, not directory links.
/// Only Git can refer to a deletion whose parent no longer exists.
bool isProjectFile(const QString &root, const QString &relative,
                   const QStringList &objects, bool deletion = false);

class ProjectText {
public:
  bool open(const QString &root, const QString &path,
            const QStringList &objects, bool create, QString &content);
  bool save(const QStringList &objects, const QString &text);
  QString path() const;
  QString relativePath() const { return Relative; }
  QString root() const { return Root; }
  QString canonicalRoot() const { return CanonicalRoot; }
  QString encoding() const;
  bool newFile() const { return NewFile; }
  bool conflict() const { return Conflict; }
  QString problem() const { return Problem; }

private:
  bool fail(const QString &message, bool conflict = false);
  bool unchanged(const QStringList &objects) const;
  QString Root;
  QString CanonicalRoot;
  QString Relative;
  QByteArray Original;
  QString Problem;
  bool Conflict = false;
  bool NewFile = false;
  bool Bom = false;
  bool CrLf = false;
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_CLIENT_PROJECTTEXT_H
