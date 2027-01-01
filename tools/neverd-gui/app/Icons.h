#pragma once

#include <QIcon>
#include <QString>

class QAbstractFileIconProvider;
class QFileInfo;

namespace neverd::gui {

/// Dense toolbars keep landmarks at command strength. Family tools use
/// their destination's hue; directed jumps share navigation blue. Quiet
/// utilities stay neutral. Checked tools and high contrast use command ink.
/// Mode switches share one muted tone, including in high contrast, until on.
enum class IconUse { Command, Row, Quiet, Jump, Family, Mode };

/// Workbench icon \p name (resources/icons/<name>.svg), rendered from SVG at
/// every requested size and device pixel ratio without relying on an
/// icon-engine plugin.  A glyph that is drawn in `currentColor`, as most are,
/// takes the color of its group (IconSet.def) under the current theme.
/// Unknown names yield a null icon.
QIcon icon(const QString &name, IconUse use = IconUse::Command);

/// A repeated list glyph. It shares the command's SVG but can have its own
/// tone. Use icon() for exceptional rows such as a library function or thunk.
QIcon rowIcon(const QString &name);

/// A supporting command in a dense strip. Use quiet ink at rest, keeping the
/// command's own color when checked and throughout high contrast themes.
QIcon toolIcon(const QString &name);

/// A hint from the suffix alone. Do not probe a recent path or read a file
/// merely to build a menu or fill a folder.
QIcon fileIconForName(const QFileInfo &file);

/// Fit a bundled SVG into a square, preserving its proportions and colors.
QPixmap renderArtwork(const QString &path, int size, qreal ratio);

/// Local PNG/ICO or SVG icon. SVG uses the same DPI-aware renderer as built-in
/// icons; unknown, oversized or malformed images yield a null icon.
QIcon iconFromFile(const QString &path);

/// The workbench's icons for the folders, files, drives and computer a file
/// dialog lists, in place of the platform icon theme's.
QAbstractFileIconProvider *fileIcons();

} // namespace neverd::gui
