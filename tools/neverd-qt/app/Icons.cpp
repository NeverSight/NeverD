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
/// The dark slate that most bundled icons outline themselves in: 1.5:1 on the
/// Dark theme's windows and 2:1 on the high contrast one's black, which
/// swallow it, so that an icon drawn only in it, and the edge of any other,
/// all but vanished.
constexpr char IconOutline[] = "#3B4250";
/// What the dark themes draw that outline in: 3:1 or more on their windows,
/// menus, tabs and bars, and still dark enough to outline the light tints the
/// icons are filled with. A plugin's own icons keep the colors they have.
constexpr char IconOutlineOnDark[] = "#6F7891";

/// A bundled icon's source with its outline as the dark themes draw it.
QByteArray outlinedForDark(const QString &path) {
  QFile file(path);
  file.open(QIODevice::ReadOnly);
  QString svg = QString::fromUtf8(file.readAll());
  svg.replace(QLatin1String(IconOutline), QLatin1String(IconOutlineOnDark),
              Qt::CaseInsensitive);
  return svg.toUtf8();
}

class SvgIconEngine final : public QIconEngine {
public:
  SvgIconEngine(QString name, std::shared_ptr<QSvgRenderer> renderer)
      : name_(std::move(name)), renderer_(std::move(renderer)) {}
  SvgIconEngine(QString name, QString resourcePath)
      : name_(std::move(name)), resourcePath_(std::move(resourcePath)) {}

  void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode,
             QIcon::State) override {
    // The theme is read at every paint, so an icon kept across a change of
    // theme follows it.
    std::shared_ptr<QSvgRenderer> &renderer =
        onDark() ? darkRenderer_ : renderer_;
    if (!renderer)
      renderer =
          onDark()
              ? std::make_shared<QSvgRenderer>(outlinedForDark(resourcePath_))
              : std::make_shared<QSvgRenderer>(resourcePath_);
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
                            .arg(onDark() ? 'd' : 'l');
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
  /// Whether this bundled icon is drawn for a dark theme: the icons that come
  /// from a plugin's file are not recolored.
  bool onDark() const {
    return !resourcePath_.isEmpty() && Theme::instance().dark();
  }
  QString name_;
  QString resourcePath_;
  std::shared_ptr<QSvgRenderer> renderer_;
  std::shared_ptr<QSvgRenderer> darkRenderer_;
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

QIcon icon(const QString &name) {
  static QHash<QString, QIcon> cache;
  if (auto it = cache.constFind(name); it != cache.cend())
    return *it;
  QIcon result;
  const QString path = IconPrefix + name + QStringLiteral(".svg");
  // Bundled resources are validated with the UI assets. Parse a menu's SVG
  // only when it is painted, rather than decoding every hidden command while
  // constructing the workbench. Imported files still validate at their
  // boundary.
  if (QFile::exists(path))
    result = QIcon(new SvgIconEngine(name, path));
  cache.insert(name, result);
  return result;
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
