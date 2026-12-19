#include "QuickStartDialog.h"

#include "../Config.h"
#include "BidiText.h"
#include "DevicePixels.h"
#include "Icons.h"
#include "ItemViewActivation.h"
#include "Language.h"
#include "ProjectDatabase.h"
#include "ScreenRoom.h"
#include "SettingsKeys.h"
#include "Theme.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScreen>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QSvgRenderer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>
#include <vector>

namespace neverd::gui {
namespace {

constexpr char DarkLogo[] = ":/neverd/icons/app.svg";
constexpr char LightLogo[] = ":/neverd/brand/logo-light.svg";
constexpr qreal DisabledOpacity = 0.45;
/// Pixel sizes of the dialog's type, from the largest down.
constexpr int BrandPixels = 24;
constexpr int EmptyPixels = 15;
constexpr int TitlePixels = 14;
constexpr int NamePixels = 14;
constexpr int BodyPixels = 12;
constexpr int KeyPixels = 11;
constexpr int BadgePixels = 10;
/// How many bytes of a recent file its format is read from.
constexpr qint64 MagicBytes = 8;

enum RecentRole {
  PathRole = Qt::UserRole,
  LabelRole,
  BadgeRole,
  WhenRole,
  MissingRole,
};

struct RecentFormat {
  QByteArray Magic;
  QString Label;
  QString Badge;
};

const std::vector<RecentFormat> &recentFormats() {
  static const std::vector<RecentFormat> Formats = {
#define NEVERD_RECENT_FORMAT(Magic, Label, Badge)                              \
  {QByteArray(Magic, sizeof(Magic) - 1), QStringLiteral(Label),                \
   QStringLiteral(#Badge)},
#include "RecentFormats.def"
  };
  return Formats;
}

RecentFormat specialFormat(int which) {
  enum { Database, Binary, Missing };
  switch (which) {
#define NEVERD_RECENT_DATABASE(Label, Badge)                                   \
  case Database:                                                               \
    return {{}, QStringLiteral(Label), QStringLiteral(#Badge)};
#define NEVERD_RECENT_BINARY(Label, Badge)                                     \
  case Binary:                                                                 \
    return {{}, QStringLiteral(Label), QStringLiteral(#Badge)};
#define NEVERD_RECENT_MISSING(Label, Badge)                                    \
  case Missing:                                                                \
    return {{}, QStringLiteral(Label), QStringLiteral(#Badge)};
#include "RecentFormats.def"
  }
  return {};
}

/// How the dialog labels \p path: a database, a format its first bytes
/// name, a plain binary file, or a file that is gone.
RecentFormat formatOf(const QString &path) {
  enum { Database, Binary, Missing };
  if (!QFileInfo::exists(path))
    return specialFormat(Missing);
  if (ProjectDatabase::isDatabase(path))
    return specialFormat(Database);
  QFile file(path);
  if (file.open(QIODevice::ReadOnly)) {
    const QByteArray head = file.read(MagicBytes);
    for (const RecentFormat &format : recentFormats())
      if (head.startsWith(format.Magic))
        return format;
  }
  return specialFormat(Binary);
}

QColor chrome(const char *name) {
  return Theme::instance().chrome(QLatin1String(name));
}

/// \p over laid on \p under with \p amount of its strength.
QColor blend(const QColor &under, const QColor &over, qreal amount) {
  return QColor::fromRgbF(
      under.redF() + (over.redF() - under.redF()) * amount,
      under.greenF() + (over.greenF() - under.greenF()) * amount,
      under.blueF() + (over.blueF() - under.blueF()) * amount);
}

QFont sized(QFont font, int pixels, QFont::Weight weight = QFont::Normal) {
  font.setPixelSize(pixels);
  font.setWeight(weight);
  return font;
}

/// The letter \p title marks as its access key, which its key cap shows and
/// which presses it without Alt as IDA's quick start keys do; \p fallback
/// when the title marks none.
QString accessKey(const QString &title, QChar fallback) {
  for (qsizetype At = 0; At + 1 < title.size(); ++At) {
    if (title.at(At) != u'&')
      continue;
    if (title.at(At + 1) == u'&') {
      ++At;
      continue;
    }
    return title.at(At + 1).toUpper();
  }
  return QString(fallback);
}

/// An SVG resource rendered at \p size logical pixels, crisp at \p ratio.
QPixmap renderSvg(const QString &path, int size, qreal ratio) {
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

/// A line glyph of the quick start (resources/icons/<name>.svg) at \p size
/// logical pixels in \p color.
QPixmap glyph(const QString &name, int size, const QColor &color, qreal ratio) {
  QPixmap pixmap =
      renderSvg(QStringLiteral(":/neverd/icons/%1.svg").arg(name), size, ratio);
  QPainter painter(&pixmap);
  painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
  painter.fillRect(QRectF(QPointF(), pixmap.deviceIndependentSize()), color);
  return pixmap;
}

/// When a file was last opened, as people say it.
QString whenOpened(const QDateTime &opened) {
  if (!opened.isValid())
    return {};
  const QLocale locale;
  const QString time = locale.toString(opened.time(), QLocale::ShortFormat);
  const QDate today = QDate::currentDate();
  if (opened.date() == today)
    return QCoreApplication::translate("neverd::gui::QuickStartDialog",
                                       "Today, %1")
        .arg(time);
  if (opened.date() == today.addDays(-1))
    return QCoreApplication::translate("neverd::gui::QuickStartDialog",
                                       "Yesterday, %1")
        .arg(time);
  return locale.toString(opened.date(), QLocale::ShortFormat);
}

/// A folder as it reads best: the home folder as ~.
QString folderOf(const QString &path) {
  QString folder = QFileInfo(path).absolutePath();
  const QString home = QDir::homePath();
  if (folder == home || folder.startsWith(home + u'/'))
    folder.replace(0, home.size(), QStringLiteral("~"));
  return QDir::toNativeSeparators(folder);
}

/// A compact, flat keycap.
void drawKey(QPainter &painter, const QRect &cap, const QString &key,
             const QFont &font) {
  {
    DevicePixels device(painter);
    painter.setPen(QPen(chrome("QuickStartKeyBorder"), device.width(1)));
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(device.outline(cap, 1), device.length(3),
                            device.length(3));
  }
  painter.setFont(font);
  painter.setPen(chrome("QuickStartKeyText"));
  painter.drawText(cap, Qt::AlignCenter, key);
}

/// A file outline with a folded corner and a readable format label.
void drawFileBadge(QPainter &painter, const QRect &bounds, const QString &label,
                   const QColor &color, const QFont &font) {
  const QRectF page = QRectF(bounds).adjusted(3.5, 1.5, -3.5, -1.5);
  constexpr qreal fold = 7;
  constexpr qreal corner = 2;
  QPainterPath outline;
  outline.moveTo(page.left() + corner, page.top());
  outline.lineTo(page.right() - fold, page.top());
  outline.lineTo(page.right(), page.top() + fold);
  outline.lineTo(page.right(), page.bottom() - corner);
  outline.quadTo(page.bottomRight(),
                 QPointF(page.right() - corner, page.bottom()));
  outline.lineTo(page.left() + corner, page.bottom());
  outline.quadTo(page.bottomLeft(),
                 QPointF(page.left(), page.bottom() - corner));
  outline.lineTo(page.left(), page.top() + corner);
  outline.quadTo(page.topLeft(), QPointF(page.left() + corner, page.top()));
  outline.closeSubpath();
  painter.setPen(QPen(color, 1));
  painter.setBrush(Qt::NoBrush);
  painter.drawPath(outline);
  QPainterPath crease;
  crease.moveTo(page.right() - fold, page.top());
  crease.lineTo(page.right() - fold, page.top() + fold);
  crease.lineTo(page.right(), page.top() + fold);
  painter.drawPath(crease);
  painter.setPen(color);
  QFont labelFont = sized(font, BadgePixels, QFont::Medium);
  if (QFontMetricsF(labelFont).horizontalAdvance(label) > page.width() - 4)
    labelFont.setPixelSize(BadgePixels - 1);
  painter.setFont(labelFont);
  painter.drawText(page.adjusted(0, fold + 1, 0, -3), Qt::AlignCenter, label);
}

/// The side pane's solid color and the hairline beside the recent files.
class SidePane final : public QWidget {
public:
  using QWidget::QWidget;

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.fillRect(rect(), chrome("QuickStartSide"));
    paintDeviceBox(
        painter, rect(),
        DeviceBox{QColor(),
                  blend(chrome("QuickStartSide"), chrome("Border"), 0.6), 1,
                  isRightToLeft() ? Qt::LeftEdge : Qt::RightEdge});
  }
};

/// A way to start: a line glyph, a title over what it does, and its key.
/// The way Enter takes has a subtle background across the row.
class StartButton final : public QPushButton {
public:
  StartButton(QString glyphName, const char *glyphTone, const QString &title,
              const QString &description, QString key, QWidget *parent)
      : QPushButton(title, parent), glyph_(std::move(glyphName)),
        glyphTone_(glyphTone), key_(std::move(key)),
        title_(withoutMnemonic(title)), description_(description) {
    setObjectName(QStringLiteral("quickStartAction"));
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFixedHeight(::neverd::limits::gui_config::kQuickStartDialogActionHeight);
    setAccessibleDescription(description);
  }

  /// Wide enough to show the title, the description and the key cap whole.
  /// Painting elides by the text's fractional width, so the width rounds up
  /// and keeps a pixel more.
  QSize sizeHint() const override {
    const QFontMetricsF title(sized(font(), TitlePixels, QFont::Medium));
    const QFontMetricsF body(sized(font(), BodyPixels));
    const int text = static_cast<int>(
        std::ceil(std::max(title.horizontalAdvance(title_),
                           body.horizontalAdvance(description_))));
    return {4 * ::neverd::limits::gui_config::kQuickStartDialogActionPadding +
                ::neverd::limits::gui_config::kQuickStartDialogActionGlyphSlot +
                text + capWidth() + 1,
            ::neverd::limits::gui_config::kQuickStartDialogActionHeight};
  }
  QSize minimumSizeHint() const override {
    return {0, ::neverd::limits::gui_config::kQuickStartDialogActionHeight};
  }

protected:
  void enterEvent(QEnterEvent *event) override {
    QPushButton::enterEvent(event);
    update();
  }
  void leaveEvent(QEvent *event) override {
    QPushButton::leaveEvent(event);
    update();
  }

  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    if (!isEnabled())
      painter.setOpacity(DisabledOpacity);
    const bool defaultAction = isDefault() && isEnabled();
    const QRectF row = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    painter.setPen(Qt::NoPen);
    if (isEnabled() && isDown())
      painter.setBrush(chrome("QuickStartPressed"));
    else if (isEnabled() && underMouse())
      painter.setBrush(chrome("QuickStartActionHover"));
    else if (defaultAction)
      painter.setBrush(chrome("QuickStartDefaultAction"));
    else
      painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(
        row, ::neverd::limits::gui_config::kQuickStartDialogRowRadius,
        ::neverd::limits::gui_config::kQuickStartDialogRowRadius);
    if (hasFocus() && window()->testAttribute(Qt::WA_KeyboardFocusChange)) {
      DevicePixels device(painter);
      painter.setPen(QPen(chrome("QuickStartFocus"), device.width(1)));
      painter.setBrush(Qt::NoBrush);
      const qreal radius = device.length(
          ::neverd::limits::gui_config::kQuickStartDialogRowRadius);
      painter.drawRoundedRect(device.outline(rect(), 1), radius, radius);
    }

    const auto visual = [this](QRect area) {
      return QStyle::visualRect(layoutDirection(), rect(), area);
    };
    const int middle = height() / 2;
    const QRect glyphArea(
        ::neverd::limits::gui_config::kQuickStartDialogActionPadding,
        middle -
            ::neverd::limits::gui_config::kQuickStartDialogActionGlyphSlot / 2,
        ::neverd::limits::gui_config::kQuickStartDialogActionGlyphSlot,
        ::neverd::limits::gui_config::kQuickStartDialogActionGlyphSlot);
    painter.drawPixmap(
        visual(glyphArea).left() +
            (::neverd::limits::gui_config::kQuickStartDialogActionGlyphSlot -
             ::neverd::limits::gui_config::kQuickStartDialogGlyphSize) /
                2,
        glyphArea.top() +
            (::neverd::limits::gui_config::kQuickStartDialogActionGlyphSlot -
             ::neverd::limits::gui_config::kQuickStartDialogGlyphSize) /
                2,
        glyph(glyph_, ::neverd::limits::gui_config::kQuickStartDialogGlyphSize,
              chrome(glyphTone_), devicePixelRatioF()));

    const QFont keyFont = sized(font(), KeyPixels, QFont::Medium);
    const QRect cap(
        width() - ::neverd::limits::gui_config::kQuickStartDialogActionPadding -
            capWidth(),
        middle - 10, capWidth(), 20);
    drawKey(painter, visual(cap), key_, keyFont);

    const int left =
        glyphArea.right() + 1 +
        ::neverd::limits::gui_config::kQuickStartDialogActionPadding;
    const int width =
        cap.left() -
        ::neverd::limits::gui_config::kQuickStartDialogActionPadding - left;
    const QFont titleFont = sized(font(), TitlePixels, QFont::Medium);
    const QFont bodyFont = sized(font(), BodyPixels);
    const QFontMetrics titleMetrics(titleFont), bodyMetrics(bodyFont);
    int top = middle - (titleMetrics.height() + 4 + bodyMetrics.height()) / 2;
    painter.setFont(titleFont);
    painter.setPen(chrome("QuickStartTitle"));
    painter.drawText(visual(QRect(left, top, width, titleMetrics.height())),
                     Qt::AlignLeft | Qt::AlignVCenter,
                     titleMetrics.elidedText(title_, Qt::ElideRight, width));
    top += titleMetrics.height() + 4;
    painter.setFont(bodyFont);
    painter.setPen(chrome("QuickStartSecondaryText"));
    painter.drawText(
        visual(QRect(left, top, width, bodyMetrics.height())),
        Qt::AlignLeft | Qt::AlignVCenter,
        bodyMetrics.elidedText(description_, Qt::ElideRight, width));
  }

private:
  int capWidth() const {
    const QFont keyFont = sized(font(), KeyPixels, QFont::Medium);
    return std::max(20, QFontMetrics(keyFont).horizontalAdvance(key_) + 12);
  }

  QString glyph_;
  const char *glyphTone_;
  QString key_, title_, description_;
};

/// A recent file: its format badge, its name over its folder, and when it
/// was last opened.
class RecentDelegate final : public QStyledItemDelegate {
public:
  using QStyledItemDelegate::QStyledItemDelegate;

  QSize sizeHint(const QStyleOptionViewItem &,
                 const QModelIndex &) const override {
    return {0, ::neverd::limits::gui_config::kQuickStartDialogRecentRowHeight};
  }

  void paint(QPainter *painter, const QStyleOptionViewItem &option,
             const QModelIndex &index) const override {
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    const bool selected = option.state & QStyle::State_Selected;
    const bool hovered = option.state & QStyle::State_MouseOver;
    const bool missing = index.data(MissingRole).toBool();
    if (selected || hovered) {
      painter->setPen(Qt::NoPen);
      painter->setBrush(selected ? chrome("QuickStartSelection")
                                 : chrome("Hover"));
      painter->drawRoundedRect(
          QRectF(option.rect).adjusted(0, 2, 0, -2),
          ::neverd::limits::gui_config::kQuickStartDialogRowRadius,
          ::neverd::limits::gui_config::kQuickStartDialogRowRadius);
    }
    if ((option.state & QStyle::State_HasFocus) && option.widget &&
        option.widget->window()->testAttribute(Qt::WA_KeyboardFocusChange)) {
      DevicePixels device(*painter);
      painter->setPen(QPen(chrome("QuickStartFocus"), device.width(1)));
      painter->setBrush(Qt::NoBrush);
      const qreal radius = device.length(
          ::neverd::limits::gui_config::kQuickStartDialogRowRadius);
      painter->drawRoundedRect(
          device.outline(option.rect.adjusted(0, 2, 0, -2), 1), radius, radius);
    }
    const auto visual = [&option](QRect area) {
      return QStyle::visualRect(option.direction, option.rect, area);
    };
    const QRect content = option.rect.adjusted(12, 0, -12, 0);
    const int middle = content.center().y();

    const QRect badge(
        content.left(),
        middle - ::neverd::limits::gui_config::kQuickStartDialogBadgeSize / 2,
        ::neverd::limits::gui_config::kQuickStartDialogBadgeSize,
        ::neverd::limits::gui_config::kQuickStartDialogBadgeSize);
    // Only the solid high-contrast selection needs reversed badge text.
    const auto &theme = Theme::instance();
    const QColor badgeColor =
        selected && theme.highContrast()
            ? chrome("QuickStartSelectionText")
            : theme.chrome(index.data(BadgeRole).toString());
    drawFileBadge(*painter, visual(badge), index.data(LabelRole).toString(),
                  badgeColor, option.font);

    // Missing files still have actions. Mark the status, not the whole row.
    const QColor name = selected  ? chrome("QuickStartSelectionText")
                        : missing ? chrome("QuickStartSecondaryText")
                                  : chrome("QuickStartTitle");
    const QColor secondary = selected
                                 ? blend(chrome("QuickStartSelection"),
                                         chrome("QuickStartSelectionText"), 0.7)
                                 : chrome("QuickStartSecondaryText");
    const int left = badge.right() + 1 + 12;
    const int width = content.right() + 1 - left;
    const QFont nameFont = sized(option.font, NamePixels, QFont::Medium);
    const QFont smallFont = sized(option.font, BodyPixels);
    const QFontMetrics nameMetrics(nameFont), smallMetrics(smallFont);
    int top = middle - (nameMetrics.height() + 4 + smallMetrics.height()) / 2;
    painter->setFont(nameFont);
    painter->setPen(name);
    painter->drawText(
        visual(QRect(left, top, width, nameMetrics.height())),
        Qt::AlignLeft | Qt::AlignVCenter,
        leftToRight(nameMetrics.elidedText(
            index.data(Qt::DisplayRole).toString(), Qt::ElideMiddle, width)));
    top += nameMetrics.height() + 4;
    painter->setFont(smallFont);
    // Metadata shares the second line so the filename keeps the full width.
    const QString when = index.data(WhenRole).toString();
    const int whenWidth =
        when.isEmpty()
            ? 0
            : std::min(smallMetrics.horizontalAdvance(when) + 2, width / 2);
    if (whenWidth) {
      painter->setPen(missing    ? badgeColor
                      : selected ? secondary
                                 : chrome("QuickStartMetadataText"));
      painter->drawText(
          visual(QRect(left + width - whenWidth, top, whenWidth,
                       smallMetrics.height())),
          Qt::AlignRight | Qt::AlignVCenter,
          smallMetrics.elidedText(when, Qt::ElideRight, whenWidth));
    }
    const int folderWidth = width - (whenWidth ? whenWidth + 16 : 0);
    painter->setPen(secondary);
    painter->drawText(
        visual(QRect(left, top, folderWidth, smallMetrics.height())),
        Qt::AlignLeft | Qt::AlignVCenter,
        leftToRight(
            smallMetrics.elidedText(folderOf(index.data(PathRole).toString()),
                                    Qt::ElideMiddle, folderWidth)));
    painter->restore();
  }
};

/// The recent files, with a word of what belongs there while it is empty.
/// Delete forgets the selected file.
class RecentList final : public QListWidget {
public:
  using QListWidget::QListWidget;
  std::function<void()> forget;

protected:
  void keyPressEvent(QKeyEvent *event) override {
    if (event->matches(QKeySequence::Delete) && forget) {
      forget();
      event->accept();
      return;
    }
    QListWidget::keyPressEvent(event);
  }

  void paintEvent(QPaintEvent *event) override {
    QListWidget::paintEvent(event);
    if (count())
      return;
    QPainter painter(viewport());
    painter.setRenderHint(QPainter::Antialiasing);
    const QRect area = viewport()->rect();
    int top = area.center().y() - 64;
    painter.drawPixmap(
        area.center().x() -
            ::neverd::limits::gui_config::kQuickStartDialogEmptyGlyphSize / 2,
        top,
        glyph(QStringLiteral("start_previous"),
              ::neverd::limits::gui_config::kQuickStartDialogEmptyGlyphSize,
              chrome("DisabledText"), devicePixelRatioF()));
    top += ::neverd::limits::gui_config::kQuickStartDialogEmptyGlyphSize + 16;
    const QFont heading = sized(font(), EmptyPixels, QFont::DemiBold);
    painter.setFont(heading);
    painter.setPen(chrome("QuickStartTitle"));
    painter.drawText(
        QRect(area.left(), top, area.width(), QFontMetrics(heading).height()),
        Qt::AlignCenter,
        QCoreApplication::translate("neverd::gui::QuickStartDialog",
                                    "No recent files"));
    top += QFontMetrics(heading).height() + 6;
    painter.setFont(sized(font(), BodyPixels));
    painter.setPen(chrome("PlaceholderText"));
    const int width =
        std::min(area.width(),
                 ::neverd::limits::gui_config::kQuickStartDialogEmptyTextWidth);
    painter.drawText(
        QRect(area.center().x() - width / 2, top, width, area.height() - top),
        Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap,
        QCoreApplication::translate("neverd::gui::QuickStartDialog",
                                    "The files you open appear here. Choose "
                                    "New, or drop a file on this window."));
  }
};

/// What dropping the file dragged over the dialog does: open it.
class DropVeil final : public QWidget {
public:
  explicit DropVeil(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("quickStartDropTarget"));
    setAttribute(Qt::WA_TransparentForMouseEvents);
    hide();
  }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.fillRect(rect(), chrome("Base"));
    QPen frame(chrome("Focus"), 1.5);
    frame.setDashPattern({4, 3});
    painter.setPen(frame);
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(
        QRectF(rect()).adjusted(
            ::neverd::limits::gui_config::kQuickStartDialogDropInset,
            ::neverd::limits::gui_config::kQuickStartDialogDropInset,
            -::neverd::limits::gui_config::kQuickStartDialogDropInset,
            -::neverd::limits::gui_config::kQuickStartDialogDropInset),
        12, 12);
    const QPoint center = rect().center();
    painter.drawPixmap(
        center.x() -
            ::neverd::limits::gui_config::kQuickStartDialogDropGlyphSize / 2,
        center.y() -
            ::neverd::limits::gui_config::kQuickStartDialogDropGlyphSize - 4,
        glyph(QStringLiteral("start_drop"),
              ::neverd::limits::gui_config::kQuickStartDialogDropGlyphSize,
              chrome("Focus"), devicePixelRatioF()));
    const QFont font = sized(this->font(), EmptyPixels, QFont::DemiBold);
    painter.setFont(font);
    painter.setPen(chrome("QuickStartTitle"));
    painter.drawText(
        QRect(0, center.y() + 12, width(), QFontMetrics(font).height()),
        Qt::AlignCenter,
        QCoreApplication::translate("neverd::gui::QuickStartDialog",
                                    "Drop a file here to open it"));
  }
};

} // namespace

QuickStartDialog::QuickStartDialog(FilePicker pickFile, QWidget *parent)
    : QDialog(parent), pickFile_(std::move(pickFile)) {
  setObjectName(QStringLiteral("quickStartDialog"));
  setWindowTitle(tr("Quick start"));
  setWindowIcon(icon(QStringLiteral("app")));
  setWindowFlags(Qt::Window | Qt::CustomizeWindowHint | Qt::WindowTitleHint |
                 Qt::WindowCloseButtonHint | Qt::WindowMinMaxButtonsHint);
  setAcceptDrops(true);
  setMinimumSize(::neverd::limits::gui_config::kQuickStartMinimumDialogSize);
  auto *layout = new QHBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);

  // The product, its ways to start, and whether it greets the next start.
  auto *side = new SidePane(this);
  side_ = side;
  side->setFixedWidth(::neverd::limits::gui_config::kQuickStartDialogSideWidth);
  auto *sideLayout = new QVBoxLayout(side);
  sideLayout->setContentsMargins(16, 0, 17, 20);
  sideLayout->setSpacing(0);
  // In a short window give up whitespace before the actions touch each
  // other or overlap the startup checkbox.
  const auto space = [sideLayout] {
    sideLayout->addSpacerItem(new QSpacerItem(
        0, ::neverd::limits::gui_config::kQuickStartDialogSideTop,
        QSizePolicy::Minimum, QSizePolicy::Preferred));
  };
  space();
  auto *logo = new QLabel(side);
  logo->setFixedSize(::neverd::limits::gui_config::kQuickStartDialogLogoSize,
                     ::neverd::limits::gui_config::kQuickStartDialogLogoSize);
  const auto paintLogo = [logo] {
    logo->setPixmap(renderSvg(
        QString::fromLatin1(Theme::instance().dark() ? DarkLogo : LightLogo),
        ::neverd::limits::gui_config::kQuickStartDialogLogoSize,
        qApp->devicePixelRatio()));
  };
  paintLogo();
  sideLayout->addWidget(logo, 0, Qt::AlignHCenter);
  sideLayout->addSpacing(12);
  auto *title = new QLabel(QStringLiteral("NeverD"), side);
  title->setObjectName(QStringLiteral("quickStartTitle"));
  title->setFont(sized(title->font(), BrandPixels, QFont::DemiBold));
  title->setAlignment(Qt::AlignCenter);
  sideLayout->addWidget(title);
  sideLayout->addSpacing(4);
  auto *subtitle =
      new QLabel(tr("Interactive disassembler and decompiler"), side);
  subtitle->setObjectName(QStringLiteral("quickStartSubtitle"));
  subtitle->setFont(sized(subtitle->font(), BodyPixels));
  subtitle->setAlignment(Qt::AlignCenter);
  subtitle->setWordWrap(true);
  sideLayout->addWidget(subtitle);
  sideLayout->addSpacing(2);
  auto *version = new QLabel(
      tr("Version %1").arg(QApplication::applicationVersion()), side);
  version->setObjectName(QStringLiteral("quickStartVersion"));
  version->setFont(sized(version->font(), BodyPixels));
  version->setAlignment(Qt::AlignCenter);
  sideLayout->addWidget(version);
  space();
  const QString newTitle = tr("&New"), goTitle = tr("&Go"),
                previousTitle = tr("&Previous");
  const QString newKey = accessKey(newTitle, u'N'),
                goKey = accessKey(goTitle, u'G'),
                previousKey = accessKey(previousTitle, u'P');
  auto *newButton =
      new StartButton(QStringLiteral("start_new"), "IconEdit", newTitle,
                      tr("Disassemble a new file"), newKey, side);
  auto *goButton =
      new StartButton(QStringLiteral("start_go"), "IconNavigation", goTitle,
                      tr("Work on your own"), goKey, side);
  previous_ = new StartButton(
      QStringLiteral("start_previous"), "IconFile", previousTitle,
      tr("Load the selected recent file"), previousKey, side);
  sideLayout->addWidget(newButton);
  sideLayout->addSpacing(4);
  sideLayout->addWidget(goButton);
  sideLayout->addSpacing(4);
  sideLayout->addWidget(previous_);
  sideLayout->addSpacing(12);
  sideLayout->addStretch(1);
  auto *atStartup = new QCheckBox(tr("&Display at startup"), side);
  atStartup->setObjectName(QStringLiteral("quickStartAtStartup"));
  atStartup->setFont(sized(atStartup->font(), BodyPixels));
  atStartup->setChecked(QSettings().value(settings::QuickStart, true).toBool());
  connect(atStartup, &QCheckBox::toggled, this, [](bool shown) {
    QSettings().setValue(settings::QuickStart, shown);
  });
  auto *startupRow = new QHBoxLayout;
  startupRow->setContentsMargins(12, 0, 12, 0);
  startupRow->addWidget(atStartup);
  sideLayout->addLayout(startupRow);
  layout->addWidget(side);

  // The recent files.
  auto *files = new QWidget(this);
  auto *filesLayout = new QVBoxLayout(files);
  filesLayout->setContentsMargins(20, 28, 20, 20);
  filesLayout->setSpacing(8);
  auto *header = new QHBoxLayout;
  header->setContentsMargins(isRightToLeft() ? 0 : 12, 0,
                             isRightToLeft() ? 12 : 0, 0);
  header->setSpacing(6);
  auto *heading = new QLabel(tr("Recent files"), files);
  heading->setObjectName(QStringLiteral("quickStartSection"));
  heading->setFont(sized(heading->font(), TitlePixels, QFont::DemiBold));
  heading->setWordWrap(true);
  auto *count = new QLabel(files);
  count->setObjectName(QStringLiteral("quickStartCount"));
  count->setProperty("statusLine", true);
  count->setFont(sized(count->font(), BodyPixels));
  auto *pick = new QToolButton(files);
  pick->setObjectName(QStringLiteral("quickStartChooseFile"));
  pick->setText(tr("Choose file…"));
  pick->setAccessibleName(pick->text());
  pick->setToolTip(pick->text());
  pick->setIcon(icon(QStringLiteral("open")));
  pick->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  pick->setAutoRaise(true);
  pick->setFocusPolicy(Qt::StrongFocus);
  // Keep the list still when the selection crosses a missing file.
  auto policy = pick->sizePolicy();
  policy.setRetainSizeWhenHidden(true);
  pick->setSizePolicy(policy);
  header->addWidget(heading);
  header->addWidget(count);
  header->addStretch();
  header->addWidget(pick);
  filesLayout->addLayout(header);
  auto *recentList = new RecentList(files);
  recentList->forget = [this] { removeSelected(); };
  recent_ = recentList;
  activateOnReturn(*recent_);
  recent_->setObjectName(QStringLiteral("quickStartRecent"));
  recent_->setItemDelegate(new RecentDelegate(recent_));
  recent_->setFrameShape(QFrame::NoFrame);
  recent_->viewport()->setAutoFillBackground(false);
  recent_->viewport()->setAttribute(Qt::WA_Hover);
  recent_->setUniformItemSizes(true);
  recent_->setMouseTracking(true);
  recent_->setAcceptDrops(true);
  recent_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  recent_->setContextMenuPolicy(Qt::CustomContextMenu);
  recent_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  auto *scrollbar = recent_->verticalScrollBar();
  scrollbar->setObjectName(QStringLiteral("quickStartScrollBar"));
  // QAbstractScrollArea polishes its scrollbar before we can name it.
  scrollbar->style()->unpolish(scrollbar);
  scrollbar->style()->polish(scrollbar);
  filesLayout->addWidget(recent_, 1);
  layout->addWidget(files, 1);

  dropTarget_ = new DropVeil(this);
  connect(&Theme::instance(), &Theme::changed, this, [this, paintLogo] {
    paintLogo();
    update();
  });

  connect(newButton, &QPushButton::clicked, this, &QuickStartDialog::chooseNew);
  connect(goButton, &QPushButton::clicked, this, [this] { choose(Start::Go); });
  connect(previous_, &QPushButton::clicked, this,
          &QuickStartDialog::loadSelected);
  connect(recent_, &QListWidget::itemActivated, this,
          &QuickStartDialog::loadSelected);
  connect(pick, &QToolButton::clicked, this, &QuickStartDialog::chooseNew);
  const auto refresh = [this, pick, count, newButton] {
    const auto *item = recent_->currentItem();
    previous_->setEnabled(item != nullptr);
    pick->setVisible(item && item->data(MissingRole).toBool());
    count->setText(recent_->count() ? locale().toString(recent_->count())
                                    : QString());
    if (!recent_->count()) {
      newButton->setDefault(true);
      newButton->setFocus();
    }
  };
  connect(recent_, &QListWidget::currentItemChanged, this, refresh);
  connect(recent_->model(), &QAbstractItemModel::rowsRemoved, this, refresh);
  connect(recent_, &QWidget::customContextMenuRequested, this,
          &QuickStartDialog::showRecentMenu);
  // IDA's keys for its buttons, also without Alt: each button's access key
  // in the current language, as its key cap shows.
  for (const auto &[key, button] :
       {std::pair<QString, QPushButton *>{newKey, newButton},
        {goKey, goButton},
        {previousKey, previous_}})
    connect(new QShortcut(QKeySequence(key), this), &QShortcut::activated,
            button, &QPushButton::click);

  fillRecent();
  refresh();
  if (recent_->count()) {
    previous_->setDefault(true);
    recent_->setFocus();
  }

  // Take the workbench frame before the native window is created.
  // If the minimum fills the screen, centering need not move the window
  // again to discard the original frame's margins.
  ensurePolished();
  QSize preferred =
      QSettings()
          .value(settings::QuickStartSize,
                 ::neverd::limits::gui_config::kQuickStartDialogSize)
          .toSize();
  if (!preferred.isValid())
    preferred = ::neverd::limits::gui_config::kQuickStartDialogSize;
  if (const QScreen *display = screen())
    preferred = fitToScreen(preferred, display->availableGeometry().size());
  resize(preferred.expandedTo(minimumSize()));
  connect(this, &QDialog::finished, this, [this] {
    QSettings().setValue(settings::QuickStartSize,
                         isMaximized() ? normalGeometry().size() : size());
  });
}

void QuickStartDialog::showDropTarget(bool shown) {
  dropTarget_->setGeometry(rect());
  dropTarget_->setVisible(shown);
  if (shown)
    dropTarget_->raise();
}

void QuickStartDialog::startNew(const QString &path) {
  file_ = path;
  choose(Start::New);
}

void QuickStartDialog::keyPressEvent(QKeyEvent *event) {
  // As in IDA, Escape works on one's own; only closing the window leaves
  // the start unchosen.
  if (event->matches(QKeySequence::Cancel)) {
    choose(Start::Go);
    return;
  }
  QDialog::keyPressEvent(event);
}

void QuickStartDialog::resizeEvent(QResizeEvent *event) {
  QDialog::resizeEvent(event);
  dropTarget_->setGeometry(rect());
}

void QuickStartDialog::showEvent(QShowEvent *event) {
  // The actions measure their text in the fonts the style sheet gave them as
  // the dialog polished.  The side takes the width they need, which a
  // translation may make wider than English, up to MaximumSideWidth; the
  // recent files give way.
  side_->layout()->invalidate();
  side_->setFixedWidth(std::clamp(
      side_->sizeHint().width(),
      ::neverd::limits::gui_config::kQuickStartDialogSideWidth,
      ::neverd::limits::gui_config::kQuickStartDialogMaximumSideWidth));
  QDialog::showEvent(event);
}

void QuickStartDialog::choose(Start start) {
  start_ = start;
  accept();
}

void QuickStartDialog::chooseNew() {
  if (const QString path = pickFile_(this); !path.isEmpty())
    startNew(path);
}

void QuickStartDialog::loadSelected() {
  const QListWidgetItem *item = recent_->currentItem();
  if (!item)
    return;
  // A removable volume can appear or disappear while Quick start is open.
  const QString path = item->data(PathRole).toString();
  if (!QFileInfo::exists(path)) {
    chooseNew();
    return;
  }
  file_ = path;
  choose(Start::Previous);
}

void QuickStartDialog::removeSelected() {
  QListWidgetItem *item = recent_->currentItem();
  if (!item)
    return;
  const QString path = item->data(PathRole).toString();
  QSettings store;
  QStringList files = store.value(settings::RecentFiles).toStringList();
  files.removeAll(path);
  store.setValue(settings::RecentFiles, files);
  QVariantMap opened = store.value(settings::RecentOpened).toMap();
  opened.remove(path);
  store.setValue(settings::RecentOpened, opened);
  delete recent_->takeItem(recent_->row(item));
}

void QuickStartDialog::showRecentMenu(const QPoint &position) {
  QListWidgetItem *item = recent_->itemAt(position);
  if (!item)
    return;
  recent_->setCurrentItem(item);
  QMenu menu(this);
  if (item->data(MissingRole).toBool())
    menu.addAction(icon(QStringLiteral("open")), tr("Choose file…"), this,
                   &QuickStartDialog::chooseNew);
  else
    menu.addAction(icon(QStringLiteral("open")), tr("&Load"), this,
                   &QuickStartDialog::loadSelected);
  menu.addAction(icon(QStringLiteral("copy")), tr("&Copy path"), this, [item] {
    QApplication::clipboard()->setText(
        QDir::toNativeSeparators(item->data(PathRole).toString()));
  });
  menu.addSeparator();
  menu.addAction(icon(QStringLiteral("function_delete")),
                 tr("&Remove from list"), this,
                 &QuickStartDialog::removeSelected);
  menu.exec(recent_->viewport()->mapToGlobal(position));
}

void QuickStartDialog::fillRecent() {
  const QSettings store;
  const QVariantMap opened = store.value(settings::RecentOpened).toMap();
  for (const QString &path :
       store.value(settings::RecentFiles).toStringList()) {
    const RecentFormat format = formatOf(path);
    const bool missing = !QFileInfo::exists(path);
    auto *item = new QListWidgetItem(QFileInfo(path).fileName(), recent_);
    item->setData(PathRole, path);
    item->setData(LabelRole, format.Label);
    item->setData(BadgeRole, format.Badge);
    item->setData(MissingRole, missing);
    item->setData(WhenRole, missing
                                ? tr("Missing")
                                : whenOpened(opened.value(path).toDateTime()));
    QString details = leftToRight(QDir::toNativeSeparators(path));
    if (const QString when = item->data(WhenRole).toString(); !when.isEmpty())
      details += u'\n' + (missing ? when : tr("Last opened: %1").arg(when));
    item->setToolTip(details);
    item->setData(Qt::AccessibleDescriptionRole, details);
  }
  if (recent_->count())
    recent_->setCurrentRow(0);
}

} // namespace neverd::gui
