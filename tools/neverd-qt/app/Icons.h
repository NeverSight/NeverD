#pragma once

#include <QIcon>
#include <QString>

class QAbstractFileIconProvider;

namespace neverd::gui {

/// Workbench icon \p name (resources/icons/<name>.svg), rendered from SVG at
/// every requested size and device pixel ratio without relying on an
/// icon-engine plugin.  A glyph that is drawn in `currentColor`, as most are,
/// takes the color of its group (IconSet.def) under the current theme.
/// Unknown names yield a null icon.
QIcon icon(const QString &name);

/// A repeated list glyph. It uses the same SVG as its command but a quieter
/// tone. Use icon() for exceptional rows such as a library function or thunk.
QIcon rowIcon(const QString &name);

/// Local PNG/ICO or SVG icon. SVG uses the same DPI-aware renderer as built-in
/// icons; unknown, oversized or malformed images yield a null icon.
QIcon iconFromFile(const QString &path);

/// The workbench's icons for the folders, files, drives and computer a file
/// dialog lists, in place of the platform icon theme's.
QAbstractFileIconProvider *fileIcons();

} // namespace neverd::gui
