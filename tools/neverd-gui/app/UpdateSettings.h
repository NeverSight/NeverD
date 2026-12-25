#pragma once

#include "SettingsKeys.h"

#include "neverd/ReleaseIdentity.h"
#include "neverd/update/Update.h"

#include <QSettings>
#include <QString>

namespace neverd::gui {

inline bool defaultAutoCheckUpdates() {
  return QLatin1String(neverd::ReleaseChannel) != QLatin1String("dev");
}

inline bool autoCheckUpdates() {
  const QSettings settings;
  if (!settings.contains(QLatin1String(settings::AutoCheckUpdates)))
    return defaultAutoCheckUpdates();
  return settings.value(QLatin1String(settings::AutoCheckUpdates)).toBool();
}

inline neverd::update::Channel updateChannel() {
  const QSettings settings;
  const auto stored =
      settings.value(QLatin1String(settings::UpdateChannel)).toString();
  if (stored == QLatin1String("nightly") || stored == QLatin1String("stable"))
    return neverd::update::parseChannel(stored.toStdString());
  return neverd::update::defaultChannel(neverd::ReleaseChannel);
}

inline QString skippedUpdateTag() {
  return QSettings()
      .value(QLatin1String(settings::SkippedUpdateTag))
      .toString();
}

} // namespace neverd::gui
