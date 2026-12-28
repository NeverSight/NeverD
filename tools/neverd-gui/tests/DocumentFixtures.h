//===- DocumentFixtures.h - Local samples for the desktop readers -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read shared recovery fixtures without invoking an external compiler.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_GUI_TESTS_DOCUMENTFIXTURES_H
#define NEVERD_TOOLS_GUI_TESTS_DOCUMENTFIXTURES_H

#include <QByteArray>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

namespace neverd::gui::test {
inline QByteArray fixture(const QString &manifest, const QString &key) {
  QFile file(QStringLiteral(TEST_MANIFESTS "/") + manifest + ".json");
  if (!file.open(QIODevice::ReadOnly))
    return {};
  const auto entries =
      QJsonDocument::fromJson(file.readAll()).object()["fixtures"].toArray();
  for (const auto &entry : entries) {
    const auto item = entry.toObject();
    if (item["id"] == key || item["name"] == key)
      return QByteArray::fromBase64(
          item[item.contains("bytes") ? "bytes" : "data"]
              .toString()
              .toLatin1());
  }
  return {};
}

inline QByteArray calculatorWasm() {
  return QByteArray::fromHex(
      "0061736d0100000001070160027f7f017f02090103656e76016600000303020000"
      "070d020361646400010373756200020a11020700200020016a0b0700200020016b0b");
}
} // namespace neverd::gui::test

#endif // NEVERD_TOOLS_GUI_TESTS_DOCUMENTFIXTURES_H
