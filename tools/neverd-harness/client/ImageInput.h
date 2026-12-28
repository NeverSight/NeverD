//===- ImageInput.h - Local composer images --------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared by the Qt Quick and Widgets composers. Returns metadata-free PNG.
//===----------------------------------------------------------------------===//
#pragma once

#include <QImage>
#include <QUrl>

namespace neverd::harness {
bool imageFiles(const QList<QUrl> &urls);
QByteArray imagePng(QImage image, QString &error);
QByteArray imageFilePng(const QUrl &url, QString &error);
} // namespace neverd::harness
