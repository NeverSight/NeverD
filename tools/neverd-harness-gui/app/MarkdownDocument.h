//===- MarkdownDocument.h - Native chat document ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Qt's Markdown parser and text selection, with themed code and tables.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_APP_MARKDOWNDOCUMENT_H
#define NEVERD_TOOLS_HARNESS_APP_MARKDOWNDOCUMENT_H

#include "SourceSyntax.h"

#include <QColor>
#include <QFont>
#include <QTextDocument>
#include <QVariantList>
#include <QVariantMap>

namespace neverd::harness {
class MarkdownDocument : public QObject {
  Q_OBJECT
public:
  explicit MarkdownDocument(QObject *parent = nullptr);
  QTextDocument &textDocument() { return Document; }
  void setCodeFont(const QFont &font) { CodeFamilies = font.families(); }
  Q_INVOKABLE void render(const QString &source, bool markdown, QColor text,
                          QColor codeText, QColor link, QColor emphasis,
                          const QFont &font = QFont(), qreal codePointSize = 0,
                          const QVariantMap &syntax = {},
                          const QString &sourceLanguage = {});
  Q_INVOKABLE QString fileLanguage(const QString &name,
                                   const QString &source) const;
  Q_INVOKABLE static QString documentLanguage(const QString &language,
                                              const QString &dialect,
                                              const QString &view,
                                              int function);
  Q_INVOKABLE QVariantList languages() const;
  Q_INVOKABLE bool needsCharacterWrap(const QString &source) const;
  Q_INVOKABLE int sourceLineCount() const { return Document.blockCount(); }
  Q_INVOKABLE int sourcePosition(int number, int column = 1) const;
  Q_INVOKABLE int sourceLineNumber(int position) const;
  Q_INVOKABLE QVariantList sourceLines(int first, int last) const;
  // Same theme and font, growing Markdown only. False asks the caller
  // for a normal Qt parse (including on every structural change).
  Q_INVOKABLE bool extendStream(const QString &source, QColor codeText,
                                const QVariantMap &syntax);
  Q_INVOKABLE QVariantMap selectPassage(const QString &messageId, int version,
                                        int start, const QString &text) const;
  Q_INVOKABLE QVariantMap locatePassage(const QVariantMap &anchor) const;
  Q_INVOKABLE void copySource() const;
  Q_INVOKABLE void copyText(const QString &text) const;
  Q_INVOKABLE QVariantList copyParts() const;
  Q_INVOKABLE QVariantList codePanels() const;
  Q_INVOKABLE QVariantList evidenceLinks() const;
  Q_INVOKABLE QVariantList outline() const;
  Q_INVOKABLE QVariantList quoteBars() const;
  Q_INVOKABLE QVariantList inlineCodeRects() const;
  Q_INVOKABLE QVariantList tableHeaders() const;
  Q_INVOKABLE QVariantList tableRules() const;
  Q_INVOKABLE bool hasCodeAt(int position) const;
  Q_INVOKABLE void copyCodeAt(int position) const;
  const QTextDocument &textDocument() const { return Document; }

private:
  // Model Markdown does not fetch resources or load local images implicitly.
  class TextDocument : public QTextDocument {
  public:
    using QTextDocument::QTextDocument;
    QVariant loadResource(int, const QUrl &) override { return {}; }
  };
  struct CodeBlock {
    int Begin, End;
    QString Text;
  };
  TextDocument Document;
  QStringList CodeFamilies;
  QString Source;
  syntax::State LastCodeLine;
  QList<CodeBlock> CodeBlocks;
  QList<int> QuotePositions;
  QList<QPair<int, int>> InlineCode;
  QList<int> TableStarts;
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_APP_MARKDOWNDOCUMENT_H
