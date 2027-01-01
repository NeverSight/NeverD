//===- ImageInput.h - Local composer images --------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared by the terminal, Qt Quick and Widgets composers. Returns
/// metadata-free PNG.
//===----------------------------------------------------------------------===//
#pragma once

#include <QImage>
#include <QThreadPool>
#include <QUrl>
#include <QVariantMap>

namespace neverd::harness {
QThreadPool *imageDecodePool();
bool imageFiles(const QList<QUrl> &urls);
QByteArray imagePng(QImage image, QString &error);
QByteArray imageFilePng(const QUrl &url, QString &error);
/// Load the exact PNG referenced by a workspace row, or nothing if it changed.
QByteArray storedImagePng(const QString &root, const QVariantMap &reference);
} // namespace neverd::harness
