//===- ComposerImages.h - Local image input --------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Decode only user-selected local images and capture the destination chat.
//===----------------------------------------------------------------------===//
#pragma once

#include <QImage>
#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QUrl>
#include <QVariant>

namespace neverd::harness {
class WorkspaceClient;
class ComposerImages final : public QObject {
  Q_OBJECT
public:
  explicit ComposerImages(WorkspaceClient &client);
  Q_INVOKABLE void watch(QQuickItem *surface, bool side);
  Q_INVOKABLE int dropTarget(QQuickItem *source, qreal x, qreal y,
                             const QList<QUrl> &urls) const;
  Q_INVOKABLE bool canPaste() const;
  Q_INVOKABLE bool paste(bool side);
  Q_INVOKABLE bool files(const QList<QUrl> &urls, bool side);
  Q_INVOKABLE QVariant preview(const QString &root, const QString &sha,
                               bool thumbnail) const;

private:
  WorkspaceClient &Client;
  QPointer<QQuickItem> Main, Side;
  QString sessionId(bool side) const;
};

// A preview accepts only the opaque request from ComposerImages, never a URL.
class AttachmentPreview : public QQuickItem {
  Q_OBJECT
  Q_PROPERTY(QVariant request MEMBER Request NOTIFY requestChanged)
  Q_PROPERTY(bool ready READ ready NOTIFY statusChanged)
  Q_PROPERTY(bool loading READ loading NOTIFY statusChanged)

public:
  explicit AttachmentPreview(QQuickItem *parent = nullptr);
  bool ready() const { return !Pixels.isNull(); }
  bool loading() const { return Loading; }

signals:
  void requestChanged();
  void statusChanged();

protected:
  QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;
  void geometryChange(const QRectF &geometry, const QRectF &old) override;

private:
  void load();
  QVariant Request;
  QImage Pixels;
  quint64 Revision = 0;
  bool Loading = false;
  bool NewTexture = false;
};
} // namespace neverd::harness
