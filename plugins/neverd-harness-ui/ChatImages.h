//===- ChatImages.h - Workbench chat images --------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#pragma once

#include <QScrollArea>
#include <functional>

class QMimeData;
class QUrl;

namespace neverd::gui::pluginui {
struct ChatImage {
  QString Title;
  QByteArray Png;
  QString Key;
};
using ChatPictures = QList<ChatImage>;
using ReceiveImage = std::function<void(const QByteArray &)>;
using ReadImage = std::function<void(const QString &, ReceiveImage)>;

// Drafts own bounded PNGs. Transcript tiles keep only a small thumbnail and
// an opaque read handle for the lifetime of the displayed row.
class ChatImages final : public QScrollArea {
public:
  explicit ChatImages(QWidget *parent);
  static bool accepts(const QMimeData *mime);
  bool insert(const QMimeData *mime, QString &error);
  bool add(const ChatImage &image, QString &error);
  void setPictures(ChatPictures pictures);
  const ChatPictures &pictures() const { return Pictures; }
  bool empty() const { return Pictures.isEmpty(); }
  std::function<void()> Changed;
  ReadImage Read;
  std::function<void(const ChatImage &)> Attach;

private:
  ChatPictures Pictures;
};
} // namespace neverd::gui::pluginui
