//===- QuickMarkdownDocument.h - Qt Quick message view ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Attach the shared, resource-free chat document to a Quick text item.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_APP_QUICKMARKDOWNDOCUMENT_H
#define NEVERD_TOOLS_HARNESS_APP_QUICKMARKDOWNDOCUMENT_H

#include "MarkdownDocument.h"

#include <QPointer>
#include <QQuickTextDocument>

namespace neverd::harness {
class QuickMarkdownDocument : public MarkdownDocument {
  Q_OBJECT
  Q_PROPERTY(QQuickTextDocument *document READ document WRITE setDocument NOTIFY
                 documentChanged)

public:
  using MarkdownDocument::MarkdownDocument;
  QQuickTextDocument *document() const { return Target; }
  void setDocument(QQuickTextDocument *document) {
    if (Target == document)
      return;
    Target = document;
    if (Target) {
      textDocument().setDefaultFont(Target->textDocument()->defaultFont());
      Target->setTextDocument(&textDocument());
    }
    emit documentChanged();
  }

signals:
  void documentChanged();

private:
  QPointer<QQuickTextDocument> Target;
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_APP_QUICKMARKDOWNDOCUMENT_H
