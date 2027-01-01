#include "Icons.h"

#include "../ResourceLimits.h"
#include "ProjectDatabase.h"
#include "Theme.h"

#include <QColor>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QHash>
#include <QIconEngine>
#include <QImageReader>
#include <QPainter>
#include <QPixmapCache>
#include <QStandardPaths>
#include <QSvgRenderer>
#include <memory>
#include <utility>

namespace neverd::gui {
namespace {
constexpr char IconPrefix[] = ":/neverd/icons/";
// On an empty workbench most of the toolbar is unavailable. Keep the
// silhouette readable, at the same strength as a disabled startup action.
constexpr qreal DisabledOpacity = 0.45;

struct IconRoles {
  QString command;
  QString row;
};

/// Rows inherit the command's tone unless IconSet.def assigns a row tone.
IconRoles toneRoles(const QString &name) {
  static const QHash<QString, IconRoles> roles = [] {
    QHash<QString, IconRoles> map;
#define NEVERD_ICON(Name, Group, Source) NEVERD_ICON_TONE(Name, Group)
#define NEVERD_ICON_TONE(Name, Tone)                                           \
  map.insert(QStringLiteral(Name),                                             \
             IconRoles{QStringLiteral("Icon" #Tone),                           \
                       QStringLiteral("RowIcon" #Tone)});
#define NEVERD_ICON_ROW_TONE(Name, Tone)                                       \
  map[QStringLiteral(Name)].row = QStringLiteral("RowIcon" #Tone);
#include "IconSet.def"
    return map;
  }();
  return roles.value(name);
}

/// The color a bundled icon is drawn in under the current theme.
QColor iconColor(const QString &role, IconUse ink) {
  const Theme &theme = Theme::instance();
  if (ink == IconUse::Quiet)
    return theme.chrome(QStringLiteral("IconInline"));
  if (ink == IconUse::Mode)
    return theme.chrome(QStringLiteral("IconMode"));
  const auto tone = theme.chrome(
      ink == IconUse::Jump ? QStringLiteral("IconNavigation") : role);
  if (!tone.isValid())
    return theme.chrome(QStringLiteral("IconForeground"));
  if (ink != IconUse::Jump && ink != IconUse::Family)
    return tone;
  // Use the value of the quiet tools, not their blue cast. Pulling all
  // channels towards one gray keeps the destination's hue. Never fade
  // a thin stroke to quiet it: opacity is how we mark unavailable tools.
  const int gray = qGray(theme.chrome(QStringLiteral("IconInline")).rgb());
  const auto tint = [gray](int channel) {
    return gray + qRound((channel - gray) * 0.6);
  };
  return QColor(tint(tone.red()), tint(tone.green()), tint(tone.blue()));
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
  SvgIconEngine(QString name, QString resourcePath, QString role, IconUse use)
      : name_(std::move(name)), resourcePath_(std::move(resourcePath)),
        role_(std::move(role)), use_(use) {}

  void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode,
             QIcon::State state) override {
    // A row's icon keeps its group's color on selection. Read the theme at
    // paint time so existing icons follow a switch. Plugin art stays as is.
    std::shared_ptr<QSvgRenderer> renderer = renderer_;
    if (!renderer) {
      const auto ink = inkFor(state);
      auto &themed = themed_[{Theme::instance().mode(), ink}];
      if (!themed)
        themed = themedRenderer(resourcePath_, iconColor(role_, ink));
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
    // A closed file location combo requests a text-only (zero-size) icon.
    if (device.isEmpty())
      return {};
    const QString key = QStringLiteral("neverd-icon:%1:%2x%3:%4:%5:%6")
                            .arg(name_)
                            .arg(device.width())
                            .arg(device.height())
                            .arg(int(mode))
                            .arg(int(Theme::instance().mode()))
                            .arg(int(inkFor(state)));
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
  IconUse inkFor(QIcon::State state) const {
    if (use_ == IconUse::Mode)
      return state == QIcon::On ? IconUse::Command : IconUse::Mode;
    // Hover changes the face, not the symbol. Only a latched tool takes
    // back its command color, sharing the command's rendered pixmap.
    if (use_ != IconUse::Command && use_ != IconUse::Row &&
        (state == QIcon::On || Theme::instance().highContrast()))
      return IconUse::Command;
    return use_;
  }

  QString name_;
  QString resourcePath_;
  QString role_;
  IconUse use_ = IconUse::Command;
  std::shared_ptr<QSvgRenderer> renderer_;
  /// One renderer per theme and ink, made when first painted.
  QHash<std::pair<Theme::Mode, IconUse>, std::shared_ptr<QSvgRenderer>> themed_;
};
} // namespace

namespace {
class WorkbenchFileIcons final : public QFileIconProvider {
public:
  QIcon icon(IconType type) const override {
    switch (type) {
    case Computer:
      return gui::icon(QStringLiteral("computer"));
    case Desktop:
      return gui::rowIcon(QStringLiteral("computer"));
    case Drive:
      return gui::icon(QStringLiteral("drive"));
    case Folder:
    case Network:
      return gui::rowIcon(QStringLiteral("folder"));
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
    if (!info.isDir())
      return fileIconForName(info);

    // Use the system locations, not translated names or a project's own
    // "Documents" folder. Don't resolve links or probe paths as rows load.
    const auto path = info.absoluteFilePath();
    if (path == home_)
      return gui::rowIcon(QStringLiteral("place_home"));
    if (path == desktop_)
      return icon(Desktop);
    if (path == documents_)
      return gui::rowIcon(QStringLiteral("place_documents"));
    if (path == downloads_)
      return gui::rowIcon(QStringLiteral("place_downloads"));
    return icon(Folder);
  }

private:
  const QString home_ = QDir::homePath();
  const QString desktop_ =
      QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
  const QString documents_ =
      QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
  const QString downloads_ =
      QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
};
} // namespace

QAbstractFileIconProvider *fileIcons() {
  static WorkbenchFileIcons provider;
  return &provider;
}

QIcon icon(const QString &name, IconUse use) {
  // A toolbar, inline tool, menu and list can share an SVG, not a QIcon.
  static QHash<std::pair<QString, IconUse>, QIcon> cache;
  const auto key = std::pair{name, use};
  if (auto it = cache.constFind(key); it != cache.cend())
    return *it;
  QIcon result;
  const QString path = IconPrefix + name + QStringLiteral(".svg");
  // Bundled resources are validated with the UI assets. Parse a menu's SVG
  // only when it is painted, rather than decoding every hidden command while
  // constructing the workbench. Imported files still validate at their
  // boundary.
  if (QFile::exists(path)) {
    const auto roles = toneRoles(name);
    result = QIcon(new SvgIconEngine(
        name, path, use == IconUse::Row ? roles.row : roles.command, use));
    // Partial names typed in an icon field aren't reusable resources.
    cache.insert(key, result);
  }
  return result;
}

QIcon rowIcon(const QString &name) { return icon(name, IconUse::Row); }

QIcon toolIcon(const QString &name) { return icon(name, IconUse::Quiet); }

QIcon fileIconForName(const QFileInfo &file) {
  const QString suffix = file.suffix().toLower();
  if (suffix == QLatin1String(ProjectDatabase::Extension).sliced(1))
    return rowIcon(QStringLiteral("pack_database"));
  if (suffix == QLatin1String("map"))
    return icon(QStringLiteral("map_file"));
  if (suffix == QLatin1String("pdb"))
    return icon(QStringLiteral("symbol_file"));
  if (suffix == QLatin1String("dwarf"))
    return icon(QStringLiteral("dwarf_file"));
  if (suffix == QLatin1String("dll") || suffix == QLatin1String("dylib") ||
      suffix == QLatin1String("so") || suffix == QLatin1String("lib") ||
      suffix == QLatin1String("a"))
    return icon(QStringLiteral("type_libraries"));
  if (suffix == QLatin1String("exe") || suffix == QLatin1String("bin") ||
      suffix == QLatin1String("sys") || suffix == QLatin1String("elf") ||
      suffix == QLatin1String("o") || suffix == QLatin1String("obj") ||
      suffix == QLatin1String("dex") || suffix == QLatin1String("wasm"))
    return icon(QStringLiteral("bytes"));
  return icon(QStringLiteral("file"));
}

/// An SVG resource rendered at \p size logical pixels, crisp at \p ratio.
QPixmap renderArtwork(const QString &path, int size, qreal ratio) {
  QSvgRenderer renderer(path);
  QPixmap pixmap(QSize(size, size) * ratio);
  pixmap.fill(Qt::transparent);
  if (!renderer.isValid())
    return pixmap;
  QPainter painter(&pixmap);
  QSizeF shape = renderer.defaultSize();
  shape.scale(QSizeF(pixmap.size()), Qt::KeepAspectRatio);
  renderer.render(&painter,
                  QRectF(QPointF((pixmap.width() - shape.width()) / 2,
                                 (pixmap.height() - shape.height()) / 2),
                         shape));
  pixmap.setDevicePixelRatio(ratio);
  return pixmap;
}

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
