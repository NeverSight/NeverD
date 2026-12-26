//===- AppearanceSettings.h - Shared Harness appearance ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_PLATFORM_APPEARANCESETTINGS_H
#define NEVERD_TOOLS_HARNESS_PLATFORM_APPEARANCESETTINGS_H

#include <QJsonObject>
#include <QStringList>
#include <QVariantMap>

namespace neverd::harness::appearance {

inline constexpr int FirstPixelSize = 11;
inline constexpr int LastPixelSize = 28;

QString filePath(const QString &directory);
bool valid(const QJsonObject &values);
/// Load the desktop preferences without creating a file or requiring a GUI.
QVariantMap read(const QString &path);
QString systemLanguage(const QStringList &preferred);
/// Resolve inherited choices each time, without overwriting the preference.
QString language(const QVariantMap &preferences);

} // namespace neverd::harness::appearance

#endif // NEVERD_TOOLS_HARNESS_PLATFORM_APPEARANCESETTINGS_H
