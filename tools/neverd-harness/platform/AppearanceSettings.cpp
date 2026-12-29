//===- AppearanceSettings.cpp - Shared appearance settings ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AppearanceSettings.h"

#include "WorkbenchSettings.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLocale>

namespace neverd::harness::appearance {

QString filePath(const QString &directory) {
  return QDir(directory).filePath("appearance.json");
}

bool valid(const QJsonObject &values) {
  for (const auto *key : {"sidebarWidth", "detailsWidth"})
    if (values.contains(key) && values[key].toInt(-1) < 0)
      return false;
  const auto language = values["language"].toString();
  if (language != "workbench" && language != "system" &&
      !interfaceLanguages().contains(language))
    return false;
  const auto theme = values["theme"].toString();
  if (theme != "workbench" && theme != "system" && theme != "dark" &&
      theme != "light" && theme != "hc-dark" && theme != "hc-light")
    return false;
  const auto followUp = values["followUp"].toString();
  if (followUp != "queue" && followUp != "steer")
    return false;
  for (const auto *key : {"interfacePx", "conversationPx", "codePx"}) {
    const int size = values[key].toInt(-1);
    if (size != 0 && (size < FirstPixelSize || size > LastPixelSize))
      return false;
  }
  return true;
}

QVariantMap read(const QString &path) {
  // Zero keeps the desktop-derived reading size for that role.
  const QVariantMap defaults{{"language", "workbench"}, {"theme", "workbench"},
                             {"followUp", "queue"},     {"interfacePx", 0},
                             {"conversationPx", 0},     {"codePx", 0}};
  QFile file(path);
  if (!file.exists())
    return defaults;
  if (!file.open(QIODevice::ReadOnly)) {
    qWarning("Cannot read Harness appearance: %s",
             qPrintable(file.errorString()));
    return defaults;
  }
  const auto json = QJsonDocument::fromJson(file.readAll());
  auto values = defaults;
  values.insert(json.object().toVariantMap());
  if (json.isObject() && valid(QJsonObject::fromVariantMap(values)))
    return values;
  qWarning("Invalid Harness appearance settings in %s", qPrintable(path));
  return defaults;
}

QString systemLanguage(const QStringList &preferred) {
  for (const auto &tag : preferred) {
    const QLocale locale(tag);
    if (locale.language() == QLocale::Chinese)
      return locale.script() == QLocale::TraditionalHanScript ? "zh-TW"
                                                              : "zh-CN";
    const auto code = locale.name().section('_', 0, 0);
    if (interfaceLanguages().contains(code))
      return code;
  }
  return "en";
}

QString language(const QVariantMap &preferences) {
  const auto choice = preferences.value("language").toString();
  if (choice == "workbench")
    return workbenchLanguage();
  if (choice == "system")
    return systemLanguage(QLocale::system().uiLanguages());
  return choice;
}

} // namespace neverd::harness::appearance
