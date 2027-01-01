#include "SecondaryTextDelegate.h"

#include "../Config.h"
#include "BidiText.h"
#include "DevicePixels.h"
#include "FilterExcerpt.h"
#include "Theme.h"
#include "WorkbenchStyle.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QHelpEvent>
#include <QPainter>
#include <QTextCharFormat>
#include <QTextDocument>
#include <QTextLayout>
#include <QToolTip>
#include <algorithm>
#include <utility>

namespace neverd::gui {

namespace {
struct HintSpace {
  QRect text;
  int right;
  int room;
};

// Measure from the leading edge, including the icon slot. Hover help
// must agree with painting about whether a native keycap fits.
HintSpace hintSpace(const QStyleOptionViewItem &item, int width) {
  namespace config = ::neverd::limits::gui_config;
  const auto *widget = item.widget;
  const auto *style = widget ? widget->style() : QApplication::style();
  const auto text = QStyle::visualRect(
      item.direction, item.rect,
      style->subElementRect(QStyle::SE_ItemViewItemText, &item, widget));
  const int right =
      item.rect.right() - config::kSecondaryTextDelegateSecondaryMargin;
  const int room =
      right - width - config::kSecondaryTextDelegateSecondaryGap - text.left();
  return {text, right, std::max(0, room)};
}

QTextCharFormat matchFormat() {
  const auto &theme = Theme::instance();
  QTextCharFormat hit;
  hit.setForeground(theme.chrome(QStringLiteral("FilterMatch")));
  hit.setFontUnderline(theme.highContrast());
  return hit;
}

void paintMarked(QPainter &painter, const QRect &rect, const QFont &font,
                 const QString &label,
                 const QList<QTextLayout::FormatRange> &marks,
                 const QColor &ink, Qt::LayoutDirection direction) {
  QTextLayout layout(label, font);
  layout.beginLayout();
  const auto line = layout.createLine();
  layout.endLayout();
  const auto origin = QStyle::alignedRect(
      direction, Qt::AlignLeading | Qt::AlignVCenter,
      QSize(qCeil(line.naturalTextWidth()), qCeil(line.height())), rect);
  painter.save();
  painter.setClipRect(rect, Qt::IntersectClip);
  painter.setPen(ink);
  layout.draw(&painter, origin.topLeft(), marks);
  painter.restore();
}
} // namespace

QFont codeColumnFont() {
  QFont font = Theme::instance().codeFont();
  font.setPointSizeF(QFontInfo(QApplication::font()).pointSizeF());
  return font;
}

QRect cellTextRect(const QStyleOptionViewItem &item, const QWidget &view) {
  const auto *style = view.style();
  const int inset =
      style->pixelMetric(QStyle::PM_FocusFrameHMargin, &item, &view) + 1;
  return style->subElementRect(QStyle::SE_ItemViewItemText, &item, &view)
      .adjusted(inset, 0, -inset, 0);
}

void paintOccurrence(QPainter &painter, QStyleOptionViewItem item, int start,
                     int length) {
  const auto *view = item.widget;
  const auto rect = cellTextRect(item, *view);
  const auto text = item.text;
  item.text.clear();
  view->style()->drawControl(QStyle::CE_ItemViewItem, &item, &painter, view);
  if (rect.isEmpty())
    return;

  // Preserve the normal cut unless it would hide this particular name.
  // Never search the shortened text: two uses can be on the same line.
  const QFontMetricsF metrics(item.font);
  auto label = metrics.elidedText(text, Qt::ElideRight, rect.width());
  if (label != text && label.size() <= start + length) {
    const auto name = text.mid(start, length);
    const auto room = rect.width() - metrics.horizontalAdvance(name);
    if (room <= 0) {
      label = metrics.elidedText(name, Qt::ElideRight, rect.width());
      start = 0;
      length = int(label.size());
    } else {
      const auto tail = text.mid(start + length);
      const auto head = metrics.elidedText(
          text.left(start), Qt::ElideLeft,
          room - qMin(room / 2, metrics.horizontalAdvance(tail)));
      label = head + name +
              metrics.elidedText(tail, Qt::ElideRight,
                                 room - metrics.horizontalAdvance(head));
      start = int(head.size());
    }
  }
  if (label.isEmpty())
    return;
  // The LTR isolate is display-only and precedes the source column.
  const auto code = leftToRight(label);
  if (code != label)
    ++start;
  auto hit = matchFormat();
  const bool selected = item.state & QStyle::State_Selected;
  if (selected)
    hit.setFontUnderline(true);
  const auto ink = selected ? Theme::instance().chrome("ListSelectionText")
                            : item.palette.color(QPalette::Text);
  paintMarked(painter, rect, item.font, code, {{start, length, hit}}, ink,
              item.direction);
}

void paintFiltered(QPainter &painter, const QRect &rect, const QFont &font,
                   const QString &label, const QStringList &words,
                   const QColor &ink, Qt::LayoutDirection direction) {
  if (label.isEmpty() || rect.isEmpty())
    return;
  const auto hit = matchFormat();
  QList<QTextLayout::FormatRange> marks;
  for (const auto &word : words) {
    if (word.isEmpty())
      continue;
    qsizetype from = 0;
    while ((from = label.indexOf(word, from, Qt::CaseInsensitive)) >= 0) {
      marks.append({int(from), int(word.size()), hit});
      from += word.size();
    }
  }
  paintMarked(painter, rect, font, label, marks, ink, direction);
}

SecondaryTextDelegate::SecondaryTextDelegate(std::optional<QFont> font,
                                             QObject *parent, Hint hint,
                                             Priority priority)
    : QStyledItemDelegate(parent), font_(std::move(font)), hint_(hint),
      priority_(priority) {}

int SecondaryTextDelegate::addressLine(const QStyleOptionViewItem &item,
                                       const QString &address) const {
  if (hint_ != Hint::Address || address.isEmpty() || !item.widget)
    return 0;
  // Give the name at least the width of one address. Use the list width
  // so that a scrollbar appearing doesn't change the row height again.
  namespace config = ::neverd::limits::gui_config;
  const QFontMetrics metrics(font_.value_or(item.font));
  const int room = item.widget->width() - item.decorationSize.width() -
                   config::kSecondaryTextDelegateSecondaryGap -
                   2 * config::kSecondaryTextDelegateSecondaryMargin;
  return room < 2 * metrics.horizontalAdvance(address)
             ? qMax(item.fontMetrics.height(), metrics.height())
             : 0;
}

QSize SecondaryTextDelegate::sizeHint(const QStyleOptionViewItem &option,
                                      const QModelIndex &index) const {
  auto size = QStyledItemDelegate::sizeHint(option, index);
  // These pickers elide to the viewport. A long last name must not
  // set the width of every row and scroll the addresses out of view.
  if (hint_ == Hint::Address || hint_ == Hint::Shortcut)
    size.setWidth(0);
  if (hint_ == Hint::Address)
    size.rheight() +=
        addressLine(option, index.data(SecondaryTextRole).toString());
  return size;
}

bool SecondaryTextDelegate::helpEvent(QHelpEvent *event,
                                      QAbstractItemView *view,
                                      const QStyleOptionViewItem &option,
                                      const QModelIndex &index) {
  if (event->type() == QEvent::ToolTip &&
      (hint_ == Hint::Address || hint_ == Hint::Shortcut)) {
    const auto value = index.data(SecondaryTextRole);
    auto label = index.data().toString();
    bool clipped;
    const auto labels =
        hint_ == Hint::Shortcut ? value.toStringList() : QStringList();
    if (priority_ == Priority::Title && !labels.isEmpty()) {
      QStyleOptionViewItem item = option;
      initStyleOption(&item, index);
      const auto key =
          keyHintsSize(QFontMetrics(font_.value_or(item.font)), labels);
      clipped = hintSpace(item, key.width()).room <
                item.fontMetrics.horizontalAdvance(item.text);
      if (clipped)
        label +=
            QLatin1Char('\n') + leftToRight(labels.join(QStringLiteral(", ")));
    } else {
      const auto hint = value.toString();
      int needed = QStyledItemDelegate::sizeHint(option, index).width();
      if (hint_ == Hint::Address && !hint.isEmpty() &&
          !addressLine(option, hint))
        needed +=
            QFontMetrics(font_.value_or(option.font)).horizontalAdvance(hint) +
            ::neverd::limits::gui_config::kSecondaryTextDelegateSecondaryGap;
      clipped = needed > option.rect.width();
    }
    if (clipped) {
      QToolTip::showText(event->globalPos(), Qt::convertFromPlainText(label),
                         view->viewport(), option.rect);
      return true;
    }
  }
  return QStyledItemDelegate::helpEvent(event, view, option, index);
}

void SecondaryTextDelegate::paint(QPainter *painter,
                                  const QStyleOptionViewItem &option,
                                  const QModelIndex &index) const {
  const bool key = hint_ == Hint::Shortcut;
  const auto value = index.data(SecondaryTextRole);
  const auto labels = key ? value.toStringList() : QStringList();
  const auto secondary = key ? QString() : value.toString();
  const bool hasHint = key ? !labels.isEmpty() : !secondary.isEmpty();
  QString alias = index.data(SearchAliasRole).toString();
  // Return follows the selection, not the pointer, in both the command
  // palette and Jump. High contrast already outlines the selected row.
  const bool markSelection = (key || hint_ == Hint::Address) &&
                             (option.state & QStyle::State_Selected) &&
                             !Theme::instance().highContrast();
  if (!markSelection && !hasHint && alias.isEmpty() && words_.isEmpty()) {
    QStyledItemDelegate::paint(painter, option, index);
    return;
  }
  QStyleOptionViewItem item = option;
  initStyleOption(&item, index);
  const QWidget *widget = item.widget;
  const QStyle *style = widget ? widget->style() : QApplication::style();
  const QFont font = font_.value_or(item.font);
  const QFontMetrics metrics(font);
  const QSize size =
      key ? keyHintsSize(metrics, labels)
          : QSize(metrics.horizontalAdvance(secondary), item.rect.height());
  const int width = size.width();
  const auto [text, right, room] = hintSpace(item, width);
  // A command name comes before its shortcut or source. Address lists
  // keep the address visible even when the symbol name has to elide.
  const bool showHint =
      hasHint && (priority_ == Priority::Hint ||
                  room >= item.fontMetrics.horizontalAdvance(item.text));
  const bool selected = item.state & QStyle::State_Selected;
  const int line = addressLine(item, secondary);
  QRect hintSlot(right - width + 1, item.rect.top(), width, item.rect.height());
  if (words_.isEmpty() && !line) {
    if (showHint)
      item.text =
          item.fontMetrics.elidedText(item.text, item.textElideMode, room);
    style->drawControl(QStyle::CE_ItemViewItem, &item, painter, widget);
  } else {
    // Leave the icon, hover, selection and focus ring to the view style.
    auto background = item;
    background.text.clear();
    style->drawControl(QStyle::CE_ItemViewItem, &background, painter, widget);
    const int inset =
        style->pixelMetric(QStyle::PM_FocusFrameHMargin, &item, widget) + 1;
    auto slot = text.adjusted(inset, 0, -inset, -line);
    if (line)
      hintSlot = QRect(slot.left(), slot.top() + line, width, slot.height());
    else if (showHint)
      slot.setWidth(qMin(slot.width(), room));
    if (hint_ == Hint::MatchedSource && !alias.isEmpty()) {
      // A plugin's path or ID can be the only visible reason for a hit.
      // Split a crowded cell, letting a short name donate its spare room.
      const int available = qMax(
          0,
          right - slot.left() -
              ::neverd::limits::gui_config::kSecondaryTextDelegateSecondaryGap);
      const int share =
          qMax(available / 2,
               available - item.fontMetrics.horizontalAdvance(item.text));
      alias = filterExcerpt(alias, words_, QFontMetricsF(item.font), share,
                            Qt::ElideRight);
      if (alias.contains(words_.first(), Qt::CaseInsensitive)) {
        slot.setWidth(available - item.fontMetrics.horizontalAdvance(alias));
        alias = leftToRight(alias);
      } else {
        alias.clear();
      }
    }
    item.text = filterExcerpt(item.text, words_, QFontMetricsF(item.font),
                              slot.width(), item.textElideMode);
    paintFiltered(*painter, QStyle::visualRect(item.direction, item.rect, slot),
                  item.font, item.text, words_,
                  item.palette.color(selected ? QPalette::HighlightedText
                                              : QPalette::Text),
                  item.direction);
  }

  // Commands use only leftover space between the title and its keycap.
  // Never truncate a translation just to show its English search alias.
  if (!alias.isEmpty()) {
    const int start =
        text.left() + item.fontMetrics.horizontalAdvance(item.text) +
        ::neverd::limits::gui_config::kSecondaryTextDelegateSecondaryGap;
    const int end = showHint ? text.left() + room : right;
    const int aliasWidth = item.fontMetrics.horizontalAdvance(alias);
    if (aliasWidth <= end - start) {
      const QRect slot(start, item.rect.top(), aliasWidth, item.rect.height());
      paintFiltered(
          *painter, QStyle::visualRect(item.direction, item.rect, slot),
          item.font, alias, words_,
          selected ? item.palette.color(QPalette::HighlightedText)
                   : Theme::instance().chrome(QStringLiteral("SecondaryText")),
          item.direction);
    }
  }
  if (markSelection) {
    // Stay inside the six-pixel leading padding, even on a command
    // with no icon or key. Don't shift text as the selection moves.
    const int height = item.fontMetrics.height();
    const QRect mark(item.rect.left() + 2,
                     item.rect.y() + (item.rect.height() - height) / 2, 2,
                     height);
    fillDeviceLine(*painter,
                   QStyle::visualRect(item.direction, item.rect, mark),
                   Qt::Vertical, Theme::instance().chrome("RowIconNavigation"));
  }
  if (!showHint)
    return;

  // A fixed opacity on Text makes descriptions look disabled on light
  // surfaces, particularly in high contrast.
  // A shortcut has its own tinted surface. Use the same ink as the
  // shortcut editor; the secondary color loses contrast on a light key.
  QColor color =
      key ? item.palette.color(QPalette::Text)
          : Theme::instance().chrome(QStringLiteral("SecondaryText"));
  if (!(item.state & QStyle::State_Enabled))
    color = item.palette.color(QPalette::Disabled, QPalette::Text);
  else if ((item.state & QStyle::State_Selected) && hint_ != Hint::Dimmed)
    color = item.palette.color(QPalette::HighlightedText);
  painter->save();
  painter->setFont(font);
  const auto slot = QStyle::visualRect(item.direction, item.rect, hintSlot);
  if (key) {
    const auto hint =
        QStyle::alignedRect(Qt::LeftToRight, Qt::AlignCenter, size, slot);
    paintKeyHints(*painter, hint, labels, item.direction, color);
  } else {
    painter->setPen(color);
    painter->drawText(slot, Qt::AlignCenter, secondary);
  }
  painter->restore();
}

} // namespace neverd::gui
