#include "QuickStartDialog.h"

#include "../Config.h"
#include "BidiText.h"
#include "DevicePixels.h"
#include "HoverFade.h"
#include "IconLabel.h"
#include "Icons.h"
#include "InputFormat.h"
#include "ItemViewActivation.h"
#include "KeepTranslated.h"
#include "Language.h"
#include "ScreenRoom.h"
#include "SettingsKeys.h"
#include "Theme.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScreen>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTextBoundaryFinder>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

namespace neverd::gui {
namespace {

constexpr qreal DisabledOpacity = 0.45;
/// Pixel sizes of the dialog's type, from the largest down.
constexpr int BrandPixels = 24;
constexpr int SectionPixels = 16;
constexpr int EmptyPixels = 15;
constexpr int TitlePixels = 14;
constexpr int NamePixels = 14;
constexpr int BodyPixels = 12;
constexpr int KeyPixels = 11;
constexpr int BadgePixels = 10;
/// Keep the two lines of an action or file closer than neighboring rows.
constexpr int LineGap = 2;
/// The heading and the first file badge share a leading edge.
constexpr int RecentInset = 12;

enum RecentRole {
  PathRole = Qt::UserRole,
  LabelRole,
  BadgeRole,
  WhenRole,
  MissingRole,
  OpenedRole,
};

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

/// A line glyph of the quick start (resources/icons/<name>.svg) at \p size
/// logical pixels in \p color.
QPixmap glyph(const QString &name, int size, const QColor &color, qreal ratio) {
  QPixmap pixmap = renderArtwork(
      QStringLiteral(":/neverd/icons/%1.svg").arg(name), size, ratio);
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
             const QFont &font, bool highlighted) {
  {
    DevicePixels device(painter);
    painter.setPen(QPen(chrome("QuickStartKeyBorder"), device.width(1)));
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(device.outline(cap, 1), device.length(3),
                            device.length(3));
  }
  painter.setFont(font);
  painter.setPen(chrome(highlighted ? "QuickStartTitle" : "QuickStartKeyText"));
  painter.drawText(cap, Qt::AlignCenter, key);
}

/// Keep the format at full contrast. Tint the paper inside the outline,
/// not the surrounding row, and snap the fold with the page at fractional DPI.
void drawFileBadge(QPainter &painter, const QRect &bounds, const QString &label,
                   const QColor &color, const QFont &font) {
  const auto &theme = Theme::instance();
  const QRect sheet = bounds.adjusted(2, 1, -2, -1);
  constexpr int fold = 7;
  {
    DevicePixels device(painter);
    const QRectF page = device.outline(sheet, 1);
    const qreal crease = std::round(device.length(fold));
    const qreal corner = device.length(3);
    QPainterPath outline;
    outline.moveTo(page.left() + corner, page.top());
    outline.lineTo(page.right() - crease, page.top());
    outline.lineTo(page.right(), page.top() + crease);
    outline.lineTo(page.right(), page.bottom() - corner);
    outline.quadTo(page.bottomRight(),
                   QPointF(page.right() - corner, page.bottom()));
    outline.lineTo(page.left() + corner, page.bottom());
    outline.quadTo(page.bottomLeft(),
                   QPointF(page.left(), page.bottom() - corner));
    outline.lineTo(page.left(), page.top() + corner);
    outline.quadTo(page.topLeft(), QPointF(page.left() + corner, page.top()));
    outline.closeSubpath();

    QColor edge = color, paper = color, flap = color;
    if (theme.highContrast()) {
      paper = flap = Qt::transparent;
    } else {
      edge.setAlphaF(0.75);
      paper.setAlphaF(theme.dark() ? 0.08 : 0.04);
      flap.setAlphaF(0.28);
    }
    painter.setPen(
        QPen(edge, device.width(1), Qt::SolidLine, Qt::FlatCap, Qt::RoundJoin));
    painter.setBrush(paper);
    painter.drawPath(outline);
    QPainterPath turn;
    turn.moveTo(page.right() - crease, page.top());
    turn.lineTo(page.right() - crease, page.top() + crease);
    turn.lineTo(page.right(), page.top() + crease);
    painter.setBrush(flap);
    painter.drawPath(turn);
  }
  painter.setPen(color);
  QFont labelFont = sized(font, BadgePixels, QFont::DemiBold);
  if (QFontMetricsF(labelFont).horizontalAdvance(label) > sheet.width() - 5)
    labelFont.setPixelSize(BadgePixels - 1);
  painter.setFont(labelFont);
  painter.drawText(sheet.adjusted(0, fold, 0, -2), Qt::AlignCenter, label);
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
/// The way Enter takes keeps its mark even under the pointer.
class StartButton final : public QPushButton {
public:
  StartButton(QString glyphName, const char *glyphTone, QWidget *parent)
      : QPushButton(parent), glyph_(std::move(glyphName)),
        glyphTone_(glyphTone) {
    setObjectName(QStringLiteral("quickStartAction"));
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFixedHeight(::neverd::limits::gui_config::kQuickStartDialogActionHeight);
    connect(shortcut_, &QShortcut::activated, this, &QPushButton::click);
  }

  // The letter without Alt follows the translated mnemonic on the keycap.
  void setLabels(const QString &title, const QString &description,
                 QChar fallback) {
    setText(title);
    title_ = withoutMnemonic(title);
    description_ = description;
    key_ = accessKey(title, fallback);
    shortcut_->setKey(QKeySequence(key_));
    showDescription();
    updateGeometry();
  }

  // Previous may open a picker instead of a file. Keep its usual description
  // in the width calculation so changing the selection never moves the panes.
  void showDescription(const QString &alternative = {}) {
    setAccessibleDescription(alternative.isEmpty() ? description_
                                                   : alternative);
    update();
  }

  /// Wide enough to show the title, the description and the key cap whole.
  /// Painting elides by the text's fractional width, so the width rounds up
  /// and keeps a pixel more.
  QSize sizeHint() const override {
    // Reserve the Return target's weight even while another action has it.
    const QFontMetricsF title(sized(font(), TitlePixels, QFont::DemiBold));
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
    hover_.setActive(true);
    update();
  }
  void leaveEvent(QEvent *event) override {
    QPushButton::leaveEvent(event);
    hover_.setActive(false);
    update();
  }

  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    if (!isEnabled())
      painter.setOpacity(DisabledOpacity);
    const bool defaultAction = isDefault() && isEnabled();
    const bool hovered = isEnabled() && hover_.amount() > 0;
    const bool keyboardFocus =
        hasFocus() && window()->testAttribute(Qt::WA_KeyboardFocusChange);
    DeviceBox row;
    row.radius = ::neverd::limits::gui_config::kQuickStartDialogRowRadius;
    if (keyboardFocus)
      row.border = chrome("QuietFocus");
    else if (hovered)
      row.border = chrome("ButtonHoverBorder");
    // An invisible pen would still inset the face by half a pixel.
    if (!row.border.isValid() || !row.border.alpha())
      row.borderWidth = 0;
    if (isEnabled() && isDown())
      row.fill = chrome("QuickStartPressed");
    else if (hovered) {
      const QColor face = chrome("QuickStartActionHover");
      // The default row must remain visible while the pointer leaves it.
      const auto base =
          chrome(defaultAction ? "QuickStartDefaultAction" : "QuickStartSide");
      row.fill =
          hover_.amount() == 1 ? face : blend(base, face, hover_.amount());
    } else if (defaultAction)
      row.fill = chrome("QuickStartDefaultAction");
    paintDeviceBox(painter, rect(), row);

    const auto visual = [this](QRect area) {
      return QStyle::visualRect(layoutDirection(), rect(), area);
    };
    const int middle = height() / 2;
    // In high contrast the default and hover have identical fills. Keep
    // the Return cue inside the leading padding, clear of the focus frame.
    if (defaultAction) {
      constexpr int size =
          ::neverd::limits::gui_config::kQuickStartDialogGlyphSize;
      constexpr int inset =
          ::neverd::limits::gui_config::kQuickStartDialogActionPadding / 2;
      fillDeviceLine(painter,
                     visual(QRect(inset - 1, middle - size / 2, 2, size)),
                     Qt::Vertical, chrome("QuietFocus"));
    }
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
    drawKey(painter, visual(cap), key_, keyFont,
            isEnabled() && (underMouse() || keyboardFocus));

    const int left =
        glyphArea.right() + 1 +
        ::neverd::limits::gui_config::kQuickStartDialogActionPadding;
    const int width =
        cap.left() -
        ::neverd::limits::gui_config::kQuickStartDialogActionPadding - left;
    const QFont titleFont = sized(
        font(), TitlePixels, defaultAction ? QFont::DemiBold : QFont::Medium);
    const QFont bodyFont = sized(font(), BodyPixels);
    const QFontMetrics titleMetrics(titleFont), bodyMetrics(bodyFont);
    int top =
        middle - (titleMetrics.height() + LineGap + bodyMetrics.height()) / 2;
    painter.setFont(titleFont);
    painter.setPen(chrome("QuickStartTitle"));
    painter.drawText(visual(QRect(left, top, width, titleMetrics.height())),
                     Qt::AlignLeft | Qt::AlignVCenter,
                     titleMetrics.elidedText(title_, Qt::ElideRight, width));
    top += titleMetrics.height() + LineGap;
    painter.setFont(bodyFont);
    painter.setPen(chrome("QuickStartSecondaryText"));
    painter.drawText(
        visual(QRect(left, top, width, bodyMetrics.height())),
        Qt::AlignLeft | Qt::AlignVCenter,
        bodyMetrics.elidedText(accessibleDescription(), Qt::ElideRight, width));
  }

private:
  int capWidth() const {
    const QFont keyFont = sized(font(), KeyPixels, QFont::Medium);
    return std::max(20, QFontMetrics(keyFont).horizontalAdvance(key_) + 12);
  }

  HoverFade hover_{*this};
  QString glyph_;
  const char *glyphTone_;
  QShortcut *shortcut_ = new QShortcut(this);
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
    const auto &theme = Theme::instance();
    const bool selected = option.state & QStyle::State_Selected;
    const bool reversed = selected && theme.highContrast();
    const bool hovered = (option.state & QStyle::State_Enabled) &&
                         (option.state & QStyle::State_MouseOver);
    const bool missing = index.data(MissingRole).toBool();
    const bool keyboardFocus =
        (option.state & QStyle::State_HasFocus) && option.widget &&
        option.widget->window()->testAttribute(Qt::WA_KeyboardFocusChange);
    if (selected || hovered || keyboardFocus) {
      DevicePixels device(*painter);
      const QRect row = option.rect.adjusted(0, 2, 0, -2);
      const qreal radius = device.length(
          ::neverd::limits::gui_config::kQuickStartDialogRowRadius);
      if (selected || hovered) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(chrome(selected ? "QuickStartSelection" : "Hover"));
        painter->drawRoundedRect(device.rect(row), radius, radius);
      }
      // As in the workbench lists, a dashed hover edge is not the solid
      // keyboard cue, even when both use the same high-contrast ink.
      if (keyboardFocus || (hovered && !selected)) {
        // A reversed selection needs the same ink as its text. Keep the
        // line inside the fill so it cannot disappear against the list.
        const auto edge = chrome(!keyboardFocus ? "ListSelectionBorder"
                                 : reversed     ? "QuickStartSelectionText"
                                                : "QuietFocus");
        if (edge.alpha()) {
          painter->setPen(QPen(edge, device.width(1),
                               keyboardFocus ? Qt::SolidLine : Qt::DashLine));
          painter->setBrush(Qt::NoBrush);
          const int inset = reversed ? 2 : 0;
          const auto frame = row.adjusted(inset, inset, -inset, -inset);
          const qreal corner = radius - device.length(inset);
          painter->drawRoundedRect(device.outline(frame, 1), corner, corner);
        }
      }
    }
    const auto visual = [&option](QRect area) {
      return QStyle::visualRect(option.direction, option.rect, area);
    };
    const QRect content = option.rect.adjusted(RecentInset, 0, -RecentInset, 0);
    const int middle = content.center().y();

    const QRect badge(
        content.left(),
        middle - ::neverd::limits::gui_config::kQuickStartDialogBadgeSize / 2,
        ::neverd::limits::gui_config::kQuickStartDialogBadgeSize,
        ::neverd::limits::gui_config::kQuickStartDialogBadgeSize);
    const QColor badgeColor =
        reversed ? chrome("QuickStartSelectionText")
                 : theme.chrome(index.data(BadgeRole).toString());
    drawFileBadge(*painter, visual(badge), index.data(LabelRole).toString(),
                  badgeColor, option.font);

    // Missing files still have actions. Mark the status, not the whole row.
    const QColor name = selected  ? chrome("QuickStartSelectionText")
                        : missing ? chrome("QuickStartSecondaryText")
                                  : chrome("QuickStartTitle");
    const QColor secondary = selected ? chrome("QuickStartSelectionDetail")
                                      : chrome("QuickStartSecondaryText");
    const int left = badge.right() + 1 + 12;
    const int width = content.right() + 1 - left;
    const QFont nameFont = sized(option.font, NamePixels, QFont::Medium);
    const QFont smallFont = sized(option.font, BodyPixels);
    const QFontMetrics nameMetrics(nameFont), smallMetrics(smallFont);
    int top =
        middle - (nameMetrics.height() + LineGap + smallMetrics.height()) / 2;
    painter->setFont(nameFont);
    painter->setPen(name);
    painter->drawText(
        visual(QRect(left, top, width, nameMetrics.height())),
        Qt::AlignLeft | Qt::AlignVCenter,
        leftToRight(nameMetrics.elidedText(
            index.data(Qt::DisplayRole).toString(), Qt::ElideMiddle, width)));
    top += nameMetrics.height() + LineGap;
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

// Yield the picker caption before wrapping the heading. A nonempty list
// reserves the picker's slot so selecting a missing file never moves a row.
class RecentHeader final : public QWidget {
public:
  using QWidget::QWidget;
  QLabel *heading = new QLabel(this);
  QLabel *count = new QLabel(this);
  QToolButton *pick = new QToolButton(this);

  void setPickerCaption(const QString &text) {
    pick->setText(text);
    pick->setAccessibleName(text);
    pick->setToolTip(text);
    // Remeasure even when the previous language only showed an icon.
    pick->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    fitCaption();
  }

  void setFileCount(int files) {
    count->setText(files ? locale().toString(files) : QString());
    count->setVisible(files != 0);
    auto policy = pick->sizePolicy();
    policy.setRetainSizeWhenHidden(files != 0);
    pick->setSizePolicy(policy);
    fitCaption();
  }

protected:
  void resizeEvent(QResizeEvent *event) override {
    fitCaption();
    QWidget::resizeEvent(event);
  }

private:
  void fitCaption() {
    if (pick->toolButtonStyle() == Qt::ToolButtonTextBesideIcon)
      labelledWidth_ = pick->sizeHint().width();
    const int gap = layout()->spacing();
    const bool hasFiles = !count->text().isEmpty();
    int available = width() - RecentInset -
                    heading->fontMetrics().horizontalAdvance(heading->text());
    if (hasFiles)
      available -= count->sizeHint().width() + 2 * gap;
    pick->setToolButtonStyle(labelledWidth_ <= available
                                 ? Qt::ToolButtonTextBesideIcon
                                 : Qt::ToolButtonIconOnly);
  }

  int labelledWidth_ = 0;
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
    const int size =
        ::neverd::limits::gui_config::kQuickStartDialogEmptyGlyphSize;
    const int width =
        std::min(area.width(),
                 ::neverd::limits::gui_config::kQuickStartDialogEmptyTextWidth);
    const QFont heading = sized(font(), EmptyPixels, QFont::DemiBold);
    const QFont body = sized(font(), BodyPixels);
    const QString title = accessibleName();
    QString detail = accessibleDescription();
    // Center the whole stack, including every wrapped line of the translation.
    constexpr int flags = Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap;
    const QRect measure(0, 0, width, area.height());
    const int titleHeight =
        QFontMetrics(heading).boundingRect(measure, flags, title).height();
    const QFontMetrics bodyMetrics(body);
    // Centered prose keeps its own punctuation in a mirrored window.
    const int bodyFlags =
        flags | (detail.isRightToLeft() ? Qt::TextForceRightToLeft
                                        : Qt::TextForceLeftToRight);
    const auto hintHeight = [&](const QString &hint) {
      return bodyMetrics.boundingRect(measure, bodyFlags, hint).height();
    };
    const int bodyHeight = hintHeight(detail);
    // Keep the next step on a line of its own when the hint already wraps.
    // Never add a line to a narrow window or a longer translation.
    if (bodyHeight > bodyMetrics.height()) {
      const auto split =
          QTextBoundaryFinder(QTextBoundaryFinder::Sentence, detail)
              .toNextBoundary();
      if (split > 0 && split < detail.size()) {
        const auto lines = detail.first(split).trimmed() + u'\n' +
                           detail.sliced(split).trimmed();
        if (hintHeight(lines) == bodyHeight)
          detail = lines;
      }
    }
    const int height = size + 12 + titleHeight + 6 + bodyHeight;
    const int left = (area.width() - width) / 2;
    int top = std::max(0, (area.height() - height) / 2);
    painter.drawPixmap((area.width() - size) / 2, top,
                       glyph(QStringLiteral("start_previous"), size,
                             chrome("QuickStartHistory"), devicePixelRatioF()));
    top += size + 12;
    painter.setFont(heading);
    painter.setPen(chrome("QuickStartTitle"));
    painter.drawText(QRect(left, top, width, titleHeight), flags, title);
    top += titleHeight + 6;
    painter.setFont(body);
    painter.setPen(chrome("QuickStartSecondaryText"));
    painter.drawText(QRect(left, top, width, bodyHeight), bodyFlags, detail);
  }
};

/// Show the destination of the drag without opening or parsing any input.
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
    constexpr int inset =
        ::neverd::limits::gui_config::kQuickStartDialogDropInset;
    {
      DevicePixels device(painter);
      QPen frame(chrome("QuietFocus"), device.width(1));
      frame.setDashPattern({4, 3});
      painter.setPen(frame);
      painter.setBrush(Qt::NoBrush);
      painter.drawRoundedRect(
          device.outline(rect().adjusted(inset, inset, -inset, -inset), 1),
          device.length(12), device.length(12));
    }
    const QPoint center = rect().center();
    painter.drawPixmap(
        center.x() -
            ::neverd::limits::gui_config::kQuickStartDialogDropGlyphSize / 2,
        center.y() -
            ::neverd::limits::gui_config::kQuickStartDialogDropGlyphSize - 4,
        glyph(QStringLiteral("start_drop"),
              ::neverd::limits::gui_config::kQuickStartDialogDropGlyphSize,
              chrome("IconFile"), devicePixelRatioF()));
    const QFont font = sized(this->font(), EmptyPixels, QFont::DemiBold);
    painter.setFont(font);
    painter.setPen(chrome("QuickStartTitle"));
    painter.drawText(QRect(inset, center.y() + 12, width() - 2 * inset,
                           height() - center.y() - 12 - inset),
                     Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap,
                     accessibleName());
  }
};

} // namespace

QuickStartDialog::QuickStartDialog(FilePicker pickFile, QWidget *parent,
                                   QMenu *reviewTools)
    : QDialog(parent), pickFile_(std::move(pickFile)) {
  setObjectName(QStringLiteral("quickStartDialog"));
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
  // Share spare height between the brand and the footer. Even with a
  // version and Review tools visible, neither can touch the frame.
  constexpr int edge = 10;
  constexpr int gap = ::neverd::limits::gui_config::kQuickStartDialogSideTop;
  sideLayout->setContentsMargins(16, edge, 17, edge);
  sideLayout->setSpacing(0);
  const auto space = [sideLayout](int height) {
    sideLayout->addSpacerItem(new QSpacerItem(0, height, QSizePolicy::Minimum,
                                              QSizePolicy::Preferred));
  };
  space(gap - edge);
  auto *logo = new BrandLabel(
      ::neverd::limits::gui_config::kQuickStartDialogLogoSize, side);
  sideLayout->addWidget(logo, 0, Qt::AlignHCenter);
  sideLayout->addSpacing(12);
  auto *title = new QLabel(QStringLiteral("NeverD"), side);
  title->setObjectName(QStringLiteral("quickStartTitle"));
  title->setFont(sized(title->font(), BrandPixels, QFont::DemiBold));
  title->setAlignment(Qt::AlignCenter);
  sideLayout->addWidget(title);
  sideLayout->addSpacing(4);
  auto *subtitle = new QLabel(side);
  subtitle->setObjectName(QStringLiteral("quickStartSubtitle"));
  subtitle->setFont(sized(subtitle->font(), BodyPixels));
  subtitle->setAlignment(Qt::AlignCenter);
  subtitle->setWordWrap(true);
  sideLayout->addWidget(subtitle);
  if (!QApplication::applicationVersion().isEmpty()) {
    sideLayout->addSpacing(2);
    auto *version = new QLabel(side);
    version->setObjectName(QStringLiteral("quickStartVersion"));
    version->setFont(sized(version->font(), BodyPixels));
    version->setAlignment(Qt::AlignCenter);
    keepTranslated(*version, [version] {
      version->setText(
          tr("Version %1").arg(QApplication::applicationVersion()));
    });
    sideLayout->addWidget(version);
  }
  space(gap);
  auto *newButton =
      new StartButton(QStringLiteral("start_new"), "IconEdit", side);
  auto *goButton =
      new StartButton(QStringLiteral("start_go"), "IconNavigation", side);
  auto *previous = new StartButton(QStringLiteral("start_previous"),
                                   "QuickStartHistory", side);
  sideLayout->addWidget(newButton);
  sideLayout->addSpacing(4);
  sideLayout->addWidget(goButton);
  sideLayout->addSpacing(4);
  sideLayout->addWidget(previous);
  sideLayout->addSpacing(12);
  sideLayout->addStretch(1);
  constexpr int glyphSide =
      ::neverd::limits::gui_config::kWorkbenchStyleSmallIconSize;
  if (reviewTools) {
    // These tools start their own tasks, not actions on the selected file.
    // Keep them with the secondary controls, away from the recent list.
    auto *review = new QToolButton(side);
    review->setObjectName(QStringLiteral("quickStartReviews"));
    review->setIcon(reviewTools->icon());
    review->setIconSize(QSize(glyphSide, glyphSide));
    review->setFont(sized(review->font(), BodyPixels));
    review->setFocusPolicy(Qt::StrongFocus);
    review->setCursor(Qt::PointingHandCursor);
    review->setAutoRaise(true);
    review->setPopupMode(QToolButton::InstantPopup);
    review->setProperty("menuChevron", true);
    auto *menu = new QMenu(review);
    menu->addActions(reviewTools->actions());
    review->setMenu(menu);
    const auto caption = [review, reviewTools, sideLayout] {
      const auto title = reviewTools->title();
      review->setText(title);
      review->setAccessibleName(title);
      review->setToolTip(title);
      // A longer translation must not widen the rail or shrink the list.
      review->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
      const auto margins = sideLayout->contentsMargins();
      if (review->sizeHint().width() + margins.left() + margins.right() >
          ::neverd::limits::gui_config::kQuickStartDialogSideWidth)
        review->setToolButtonStyle(Qt::ToolButtonIconOnly);
    };
    connect(reviewTools->menuAction(), &QAction::changed, review, caption);
    caption();
    sideLayout->addWidget(review, 0, Qt::AlignLeading);
    sideLayout->addSpacing(8);
  }
  auto *atStartup = new QCheckBox(side);
  atStartup->setObjectName(QStringLiteral("quickStartAtStartup"));
  atStartup->setFont(sized(atStartup->font(), BodyPixels));
  atStartup->setChecked(QSettings().value(settings::QuickStart, true).toBool());
  connect(atStartup, &QCheckBox::toggled, this, [](bool shown) {
    QSettings().setValue(settings::QuickStart, shown);
  });
  auto *startupRow = new QHBoxLayout;
  // Align the checkbox with the centers of the three action glyphs.
  const int inset =
      ::neverd::limits::gui_config::kQuickStartDialogActionPadding +
      (::neverd::limits::gui_config::kQuickStartDialogActionGlyphSlot -
       atStartup->style()->pixelMetric(QStyle::PM_IndicatorWidth, nullptr,
                                       atStartup)) /
          2;
  startupRow->setContentsMargins(inset, 0, inset, 0);
  startupRow->addWidget(atStartup);
  sideLayout->addLayout(startupRow);
  space(edge);
  layout->addWidget(side);

  // The recent files.
  auto *files = new QWidget(this);
  auto *filesLayout = new QVBoxLayout(files);
  filesLayout->setContentsMargins(20, 28, 20, 20);
  filesLayout->setSpacing(8);
  auto *bar = new RecentHeader(files);
  auto *header = new QHBoxLayout(bar);
  header->setContentsMargins(0, 0, 0, 0);
  header->addSpacing(RecentInset);
  header->setSpacing(8);
  auto *heading = bar->heading;
  heading->setObjectName(QStringLiteral("quickStartSection"));
  heading->setFont(sized(heading->font(), SectionPixels, QFont::DemiBold));
  heading->setWordWrap(true);
  auto *count = bar->count;
  count->setObjectName(QStringLiteral("quickStartCount"));
  count->setProperty("statusLine", true);
  count->setFont(sized(count->font(), BodyPixels));
  auto *pick = bar->pick;
  pick->setObjectName(QStringLiteral("quickStartChooseFile"));
  pick->setIcon(rowIcon(QStringLiteral("open")));
  pick->setIconSize(QSize(glyphSide, glyphSide));
  pick->setAutoRaise(true);
  pick->setContextMenuPolicy(Qt::PreventContextMenu);
  pick->setFocusPolicy(Qt::StrongFocus);
  header->addWidget(heading);
  header->addWidget(count);
  header->addStretch();
  header->addWidget(pick);
  filesLayout->addWidget(bar);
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
  connect(&Theme::instance(), &Theme::changed, this,
          qOverload<>(&QWidget::update));

  connect(newButton, &QPushButton::clicked, this, &QuickStartDialog::chooseNew);
  connect(goButton, &QPushButton::clicked, this, [this] { choose(Start::Go); });
  connect(previous, &QPushButton::clicked, this,
          &QuickStartDialog::loadSelected);
  connect(recent_, &QListWidget::itemActivated, this,
          &QuickStartDialog::loadSelected);
  connect(pick, &QToolButton::clicked, this, &QuickStartDialog::chooseNew);
  const auto refreshSelection = [this, pick, previous] {
    const auto *item = recent_->currentItem();
    const bool missing = item && item->data(MissingRole).toBool();
    previous->setEnabled(item != nullptr);
    previous->showDescription(missing ? pick->text() : QString());
    pick->setVisible(missing);
  };
  const auto focusNew = [newButton] {
    newButton->setDefault(true);
    newButton->setFocus();
  };
  const auto refreshHistory = [this, bar, refreshSelection] {
    const bool empty = recent_->count() == 0;
    bar->setFileCount(recent_->count());
    refreshSelection();
    // An empty viewport has neither a selection nor a focus indicator.
    recent_->setFocusPolicy(empty ? Qt::NoFocus : Qt::StrongFocus);
    recent_->setAccessibleName(empty ? tr("No recent files")
                                     : bar->heading->text());
    recent_->setAccessibleDescription(
        empty ? tr("The files you open appear here. Choose New, or drop a file "
                   "on this window.")
              : QString());
    recent_->viewport()->update();
  };
  connect(recent_, &QListWidget::currentItemChanged, this, refreshSelection);
  connect(recent_->model(), &QAbstractItemModel::rowsRemoved, this,
          [this, refreshHistory, focusNew] {
            refreshHistory();
            if (!recent_->count())
              focusNew();
          });
  connect(recent_, &QWidget::customContextMenuRequested, this,
          [this](const QPoint &point) {
            showRecentMenu(recent_->viewport()->mapToGlobal(point),
                           recent_->itemAt(point));
          });
  // The heading, margins and Previous refer to the list, not a particular file.
  for (QWidget *area : {files, static_cast<QWidget *>(previous)}) {
    area->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(area, &QWidget::customContextMenuRequested, this,
            [this, area](const QPoint &point) {
              showRecentMenu(area->mapToGlobal(point), nullptr);
            });
  }
  fillRecent();
  keepTranslated(*this, [this, subtitle, atStartup, newButton, goButton,
                         previous, bar, refreshHistory] {
    setWindowTitle(tr("Quick start"));
    subtitle->setText(tr("Interactive disassembler and decompiler"));
    atStartup->setText(tr("&Display at startup"));
    newButton->setLabels(tr("&New"), tr("Analyze a new file"), u'N');
    goButton->setLabels(tr("&Go"), tr("Work on your own"), u'G');
    previous->setLabels(tr("&Previous"), tr("Load the selected recent file"),
                        u'P');
    bar->heading->setText(tr("Recent files"));
    bar->setPickerCaption(tr("Choose file…"));
    refreshHistory();
    translateRecent();
    if (isVisible())
      fitActions();
  });
  if (recent_->count()) {
    previous->setDefault(true);
    recent_->setFocus();
  } else
    focusNew();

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

void QuickStartDialog::showDropTarget(bool shown, const QString &hint) {
  if (shown) {
    const auto text = hint.isEmpty() ? tr("Drop a file here to open it") : hint;
    if (text != dropTarget_->accessibleName()) {
      dropTarget_->setAccessibleName(text);
      dropTarget_->update();
    }
  }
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
  fitActions();
  QDialog::showEvent(event);
}

void QuickStartDialog::fitActions() {
  // The actions measure their text in the fonts the style sheet gave them as
  // the dialog polished.  The side takes the width they need, which a
  // translation may make wider than English, up to MaximumSideWidth; the
  // recent files give way.
  side_->layout()->invalidate();
  side_->setFixedWidth(std::clamp(
      side_->sizeHint().width(),
      ::neverd::limits::gui_config::kQuickStartDialogSideWidth,
      ::neverd::limits::gui_config::kQuickStartDialogMaximumSideWidth));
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
  if (!QFileInfo(path).isFile()) {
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

void QuickStartDialog::clearHistory() {
  const auto title = tr("Clear history");
  auto *box = new QMessageBox(
      QMessageBox::NoIcon, title,
      tr("Clear the Recent files list? No files will be deleted."),
      QMessageBox::Cancel, this,
      Qt::Dialog | Qt::CustomizeWindowHint | Qt::WindowTitleHint |
          Qt::WindowCloseButtonHint);
  box->setAttribute(Qt::WA_DeleteOnClose);
  // The workbench draws its own title even on macOS, where QMessageBox
  // ignores the title of a native alert.
  box->QWidget::setWindowTitle(title);
  box->setWindowIcon(rowIcon(QStringLiteral("output_clear")));
  // Keep the standard secondary answer's face, but name the action.
  auto *clear = box->addButton(QMessageBox::Yes);
  clear->setText(title);
  box->setDefaultButton(QMessageBox::Cancel);
  box->setEscapeButton(QMessageBox::Cancel);
  connect(box, &QMessageBox::buttonClicked, this,
          [this, clear](QAbstractButton *button) {
            if (button != clear)
              return;
            QSettings store;
            store.remove(settings::RecentFiles);
            store.remove(settings::RecentOpened);
            // Share the single-entry rowsRemoved path. modelReset also fires
            // when the list is destroyed, after the sidebar is gone.
            recent_->model()->removeRows(0, recent_->count());
          });
  box->setWindowModality(Qt::WindowModal);
  box->show();
}

void QuickStartDialog::showRecentMenu(const QPoint &globalPosition,
                                      QListWidgetItem *item) {
  if (!recent_->count())
    return;
  QMenu menu(this);
  if (item) {
    recent_->setCurrentItem(item);
    if (item->data(MissingRole).toBool())
      menu.addAction(rowIcon(QStringLiteral("open")), tr("Choose file…"), this,
                     &QuickStartDialog::chooseNew);
    else
      menu.addAction(rowIcon(QStringLiteral("open")), tr("&Load"), this,
                     &QuickStartDialog::loadSelected);
    menu.addAction(
        icon(QStringLiteral("copy")), tr("&Copy path"), this, [item] {
          QApplication::clipboard()->setText(
              QDir::toNativeSeparators(item->data(PathRole).toString()));
        });
    menu.addSeparator();
    auto *remove = menu.addAction(icon(QStringLiteral("list_remove")),
                                  tr("&Remove from list"), this,
                                  &QuickStartDialog::removeSelected);
    remove->setShortcut(QKeySequence::Delete);
    remove->setShortcutVisibleInContextMenu(true);
  }
  menu.addAction(rowIcon(QStringLiteral("output_clear")), tr("Clear history"),
                 this, &QuickStartDialog::clearHistory);
  menu.exec(globalPosition);
}

void QuickStartDialog::fillRecent() {
  const QSettings store;
  const QVariantMap opened = store.value(settings::RecentOpened).toMap();
  for (const QString &path :
       store.value(settings::RecentFiles).toStringList()) {
    const InputFormat format = inputFormat(path);
    const QFileInfo file(path);
    const bool missing = !file.isFile();
    auto *item = new QListWidgetItem(file.fileName(), recent_);
    item->setData(PathRole, path);
    item->setData(LabelRole, format.Label);
    item->setData(BadgeRole, format.Badge);
    item->setData(MissingRole, missing);
    item->setData(OpenedRole, opened.value(path));
  }
  if (recent_->count())
    recent_->setCurrentRow(0);
}

void QuickStartDialog::translateRecent() {
  // Keep the selected item and scroll position. Changing language need not
  // re-open the files or re-read their history from settings.
  for (int row = 0; row < recent_->count(); ++row) {
    auto *item = recent_->item(row);
    const bool missing = item->data(MissingRole).toBool();
    const QString path = item->data(PathRole).toString();
    const QString when = missing
                             ? tr("Missing")
                             : whenOpened(item->data(OpenedRole).toDateTime());
    item->setData(WhenRole, when);
    QString details = leftToRight(QDir::toNativeSeparators(path));
    if (!when.isEmpty())
      details += u'\n' + (missing ? when : tr("Last opened: %1").arg(when));
    item->setToolTip(details);
    item->setData(Qt::AccessibleDescriptionRole, details);
  }
}

} // namespace neverd::gui
