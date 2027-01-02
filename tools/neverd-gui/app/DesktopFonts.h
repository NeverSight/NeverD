//===- DesktopFonts.h - Desktop font policy ---------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Qt Gui font policy for both desktop applications. Each executable owns
/// its own resources, language choice and font-size preferences.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_GUI_APP_DESKTOPFONTS_H
#define NEVERD_TOOLS_NEVERD_GUI_APP_DESKTOPFONTS_H

#include <QFont>
#include <QString>
#include <QStringList>

namespace neverd::gui::fonts {

void loadBundled(const QString &resourcePrefix);
QFont readingFont();
/// Emphasize a heading or active tab without reducing an accessibility weight.
QFont emphasized(QFont font);
QFont withDesktopMetrics(QFont font, const QString &language);
QStringList configureFallbacks(const QString &language);

} // namespace neverd::gui::fonts

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_DESKTOPFONTS_H
