//===- ProjectDocument.h - Local text editor buffers -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A user-operated text buffer. Not a Harness tool, proposal, or binary edit.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_APP_PROJECTDOCUMENT_H
#define NEVERD_TOOLS_HARNESS_APP_PROJECTDOCUMENT_H

#include "SourceSyntax.h"

#include <QPoint>
#include <QPointer>
#include <QQuickTextDocument>
#include <QTextCursor>
#include <QTextDocument>

namespace neverd::harness {

/// Exclude Git metadata, Harness state and the original investigation inputs.
/// Accept only literal paths below this project, not directory links.
/// Only Git can refer to a deletion whose parent no longer exists.
bool isProjectFile(const QString &root, const QString &relative,
                   const QStringList &objects, bool deletion = false);

class ProjectDocument : public QObject {
  Q_OBJECT
  Q_PROPERTY(QString path READ path NOTIFY opened)
  Q_PROPERTY(QString relativePath READ relativePath NOTIFY opened)
  Q_PROPERTY(QString language READ language NOTIFY opened)
  Q_PROPERTY(QString encoding READ encoding NOTIFY opened)
  Q_PROPERTY(QString indentation READ indentation NOTIFY opened)
  Q_PROPERTY(bool newFile READ newFile NOTIFY modifiedChanged)
  Q_PROPERTY(bool modified READ modified NOTIFY modifiedChanged)
  Q_PROPERTY(bool conflict READ conflict NOTIFY problemChanged)
  Q_PROPERTY(QString problem READ problem NOTIFY problemChanged)
  Q_PROPERTY(int navigationLimit READ navigationLimit CONSTANT)

public:
  using QObject::QObject;
  QString path() const;
  QString relativePath() const;
  QString language() const;
  QString encoding() const;
  QString indentation() const;
  bool newFile() const;
  bool modified() const;
  bool conflict() const;
  QString problem() const;

  Q_INVOKABLE void attach(QQuickTextDocument *document);
  void attachText(QTextDocument *document);
  Q_INVOKABLE bool open(const QString &root, const QString &path,
                        const QStringList &objects, bool create);
  Q_INVOKABLE bool save(const QStringList &objects);
  Q_INVOKABLE bool reload(const QStringList &objects);
  Q_INVOKABLE void style(const QString &language, const QVariantMap &palette);
  /// Add space below shorter lines in the two read-only diff projections.
  Q_INVOKABLE void alignReviewRows(ProjectDocument *other);
  Q_INVOKABLE int lineStart(int number) const;
  Q_INVOKABLE int sourcePosition(int number, int column) const;
  Q_INVOKABLE int lineAt(int position) const;
  /// A reopened file may now have fewer lines or a different grapheme here.
  Q_INVOKABLE int restorePosition(int line, int column) const;

  /// Live navigation marks follow edits. Unlike reopen locations they must
  /// never outlive a tab or be resolved against replacement file contents.
  int navigationLimit() const;
  Q_INVOKABLE QTextCursor mark(int anchor, int position) const;
  Q_INVOKABLE QPoint resolveMark(const QTextCursor &mark) const;
  Q_INVOKABLE QVariantList visibleLines(int first, int last) const;
  /// Follow the original selection through replacement and undo, independently
  /// of the moving cursor used to display each match.
  Q_INVOKABLE bool limitFind(int first, int last);
  Q_INVOKABLE void clearFind();
  /// (one-based current match or zero, total matches).
  Q_INVOKABLE QPoint matchCount(const QString &term, int position,
                                bool matchCase, bool wholeWord);
  Q_INVOKABLE int findText(const QString &term, int start, bool backward,
                           bool matchCase, bool wholeWord = false);
  Q_INVOKABLE int replaceAll(const QString &term, const QString &replacement,
                             bool matchCase, bool wholeWord = false);
  Q_INVOKABLE int replace(int start, int end, const QString &replacement);

signals:
  void opened();
  void modifiedChanged();
  void problemChanged();

private:
  bool fail(const QString &message, bool conflict = false);
  bool unchanged(const QStringList &objects) const;
  const QList<int> &matches(const QString &term, bool matchCase,
                            bool wholeWord);
  QTextCursor FindStart;
  QTextCursor FindEnd;
  struct {
    QString Term;
    bool MatchCase = false;
    bool WholeWord = false;
    QList<int> Positions;
  } Search;
  QPointer<QTextDocument> Document;
  QPointer<syntax::EditorHighlighter> Highlighter;
  QString Root;
  QString CanonicalRoot;
  QString Relative;
  QString Language;
  QString Indent = "    ";
  QByteArray Original;
  QString Problem;
  bool Conflict = false;
  bool NewFile = false;
  bool Bom = false;
  bool CrLf = false;
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_APP_PROJECTDOCUMENT_H
