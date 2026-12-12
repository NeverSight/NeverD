#include "Icons.h"

#include "../ResourceLimits.h"
#include "Theme.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QHash>
#include <QIconEngine>
#include <QImageReader>
#include <QPainter>
#include <QPixmapCache>
#include <QSvgRenderer>
#include <memory>

namespace neverd::gui {
namespace {
constexpr char IconPrefix[] = ":/neverd/icons/";
constexpr qreal DisabledOpacity = 0.35;

/// The name of the ChromeColors.def role that colors the bundled icon \p name:
/// the tone IconSet.def gives it, else its group's.  The Chrome, Glyph and
/// Brand groups have no role, as their icons keep their own colors.
QString toneRole(const QString &name) {
  static const QHash<QString, QString> roles = [] {
    QHash<QString, QString> map;
#define NEVERD_ICON_COLOR(Hex, Use)
#define NEVERD_ICON_SOFT_LINE(Name, Why)
#define NEVERD_ICON(Name, Group, Source)                                       \
  map.insert(QStringLiteral(Name), QStringLiteral("Icon" #Group));
#define NEVERD_ICON_TONE(Name, Tone)                                           \
  map.insert(QStringLiteral(Name), QStringLiteral("Icon" #Tone));
#include "IconSet.def"
    return map;
  }();
  return roles.value(name);
}

/// The color a bundled icon is drawn in under the current theme: its
/// role's, else the plain icon color, or the text color of selected rows when
/// \p onAccent, for a row that the theme fills with its accent, where a
/// group's color would all but vanish.
QColor iconColor(const QString &role, bool onAccent) {
  const Theme &theme = Theme::instance();
  if (onAccent)
    return theme.chrome(QStringLiteral("ListSelectionText"));
  const QColor tone = theme.chrome(role);
  return tone.isValid() ? tone : theme.chrome(QStringLiteral("IconForeground"));
}

/// The bundled icon at \p path with its `currentColor` painted in \p color.
std::shared_ptr<QSvgRenderer> themedRenderer(const QString &path,
                                             const QColor &color) {
  // A file that cannot be read gives an invalid renderer, which paints nothing.
  QFile file(path);
  QByteArray svg;
  if (file.open(QIODevice::ReadOnly))
    svg = file.readAll();
  svg.replace("currentColor", color.name().toLatin1());
  return std::make_shared<QSvgRenderer>(svg);
}

class SvgIconEngine final : public QIconEngine {
public:
  SvgIconEngine(QString name, std::shared_ptr<QSvgRenderer> renderer)
      : name_(std::move(name)), renderer_(std::move(renderer)) {}
  SvgIconEngine(QString name, QString resourcePath, QString role)
      : name_(std::move(name)), resourcePath_(std::move(resourcePath)),
        role_(std::move(role)) {}

  void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode,
             QIcon::State) override {
    // A bundled glyph is drawn in the color of its group under the current
    // theme.  The theme is read at every paint, so an icon kept across a change
    // of theme follows it.  The Light theme fills selected rows with its
    // accent, so a selected icon turns white there, as Visual Studio Code's
    // list.activeSelectionIconForeground does.  A plugin's own icon keeps the
    // colors it has.
    std::shared_ptr<QSvgRenderer> renderer = renderer_;
    if (!renderer) {
      const Theme::Mode theme = Theme::instance().mode();
      const bool onAccent =
          mode == QIcon::Selected && theme == Theme::Mode::Light;
      auto &themed = themed_[int(theme) * 2 + (onAccent ? 1 : 0)];
      if (!themed)
        themed = themedRenderer(resourcePath_, iconColor(role_, onAccent));
      renderer = themed;
    }
    painter->save();
    if (mode == QIcon::Disabled)
      painter->setOpacity(painter->opacity() * DisabledOpacity);
    renderer->render(painter, QRectF(rect));
    painter->restore();
  }

  QPixmap pixmap(const QSize &size, QIcon::Mode mode,
                 QIcon::State state) override {
    return scaledPixmap(size, mode, state, 1.0);
  }

  QPixmap scaledPixmap(const QSize &size, QIcon::Mode mode, QIcon::State state,
                       qreal scale) override {
    const QSize device = size * scale;
    const QString key = QStringLiteral("neverd-icon:%1:%2x%3:%4:%5")
                            .arg(name_)
                            .arg(device.width())
                            .arg(device.height())
                            .arg(int(mode))
                            .arg(int(Theme::instance().mode()));
    QPixmap result;
    if (!QPixmapCache::find(key, &result)) {
      result = QPixmap(device);
      result.fill(Qt::transparent);
      QPainter painter(&result);
      paint(&painter, QRect(QPoint(), device), mode, state);
      painter.end();
      QPixmapCache::insert(key, result);
    }
    result.setDevicePixelRatio(scale);
    return result;
  }

  QSize actualSize(const QSize &size, QIcon::Mode, QIcon::State) override {
    return size;
  }
  QIconEngine *clone() const override { return new SvgIconEngine(*this); }
  QString key() const override { return QStringLiteral("neverd-svg"); }

private:
  QString name_;
  QString resourcePath_;
  QString role_;
  std::shared_ptr<QSvgRenderer> renderer_;
  /// A bundled icon's renderer for each Theme::Mode, plain (2n) and selected
  /// on the accent (2n + 1), made when first painted.
  QHash<int, std::shared_ptr<QSvgRenderer>> themed_;
};
} // namespace

namespace {
class WorkbenchFileIcons final : public QFileIconProvider {
public:
  QIcon icon(IconType type) const override {
    switch (type) {
    case Computer:
    case Desktop:
      return gui::icon(QStringLiteral("computer"));
    case Drive:
      return gui::icon(QStringLiteral("drive"));
    case Folder:
    case Network:
      return gui::icon(QStringLiteral("folder"));
    case File:
      return gui::icon(QStringLiteral("file"));
    case Trashcan:
      return gui::icon(QStringLiteral("local_types_delete"));
    }
    return {};
  }
  QIcon icon(const QFileInfo &info) const override {
    if (info.isRoot())
      return icon(Drive);
    if (info.isDir())
      return icon(Folder);
    return icon(File);
  }
};
} // namespace

QAbstractFileIconProvider *fileIcons() {
  static WorkbenchFileIcons provider;
  return &provider;
}

namespace {
/// Keep both the QIcon and the pixmap cached by its engine distinct for a
/// command and a repeated row, even when they share an SVG.
QIcon bundledIcon(const QString &name, bool row) {
  static QHash<QString, QIcon> commands, rows;
  auto &cache = row ? rows : commands;
  if (auto it = cache.constFind(name); it != cache.cend())
    return *it;
  QIcon result;
  const QString path = IconPrefix + name + QStringLiteral(".svg");
  // Bundled resources are validated with the UI assets. Parse a menu's SVG
  // only when it is painted, rather than decoding every hidden command while
  // constructing the workbench. Imported files still validate at their
  // boundary.
  if (QFile::exists(path)) {
    const QString role = toneRole(name);
    result = QIcon(
        new SvgIconEngine(row ? QStringLiteral("row:") + name : name, path,
                          row ? QStringLiteral("Row") + role : role));
  }
  cache.insert(name, result);
  return result;
}
} // namespace

QIcon icon(const QString &name) { return bundledIcon(name, false); }

QIcon rowIcon(const QString &name) { return bundledIcon(name, true); }

QIcon iconFromFile(const QString &path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly) ||
      file.size() > ::neverd::limits::gui::plugin::kMaxIconBytes)
    return {};
  const auto bytes = file.readAll();
  if (path.endsWith(QLatin1String(".svg"), Qt::CaseInsensitive)) {
    auto renderer = std::make_shared<QSvgRenderer>(bytes);
    if (!renderer->isValid())
      return {};
    const auto key = QString::fromLatin1(
        QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    return QIcon(
        new SvgIconEngine(QStringLiteral("file:") + key, std::move(renderer)));
  }
  QImageReader reader(&file);
  if (!file.seek(0))
    return {};
  const auto size = reader.size();
  if (!size.isValid() ||
      size.width() > ::neverd::limits::gui::plugin::kMaxIconDimension ||
      size.height() > ::neverd::limits::gui::plugin::kMaxIconDimension)
    return {};
  return QIcon(QPixmap::fromImage(reader.read()));
}

} // namespace neverd::gui
