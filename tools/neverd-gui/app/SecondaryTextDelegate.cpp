#include "SecondaryTextDelegate.h"

#include "../Config.h"
#include "Theme.h"
#include "WorkbenchStyle.h"

#include <QApplication>
#include <QPainter>
#include <algorithm>
#include <utility>

namespace neverd::gui {
SecondaryTextDelegate::SecondaryTextDelegate(std::optional<QFont> font,
                                             QObject *parent, Hint hint,
                                             Priority priority)
    : QStyledItemDelegate(parent), font_(std::move(font)), hint_(hint),
      priority_(priority) {}

void SecondaryTextDelegate::paint(QPainter *painter,
                                  const QStyleOptionViewItem &option,
                                  const QModelIndex &index) const {
  const QString secondary = index.data(SecondaryTextRole).toString();
  const QString alias = index.data(SearchAliasRole).toString();
  if (secondary.isEmpty() && alias.isEmpty()) {
    QStyledItemDelegate::paint(painter, option, index);
    return;
  }
  QStyleOptionViewItem item = option;
  initStyleOption(&item, index);
  const QWidget *widget = item.widget;
  const QStyle *style = widget ? widget->style() : QApplication::style();
  const QFont font = font_.value_or(item.font);
  const QFontMetrics metrics(font);
  const bool key = hint_ == Hint::Shortcut;
  const QSize size =
      key ? keyHintSize(metrics, secondary)
          : QSize(metrics.horizontalAdvance(secondary), item.rect.height());
  const int width = size.width();
  const int right =
      item.rect.right() -
      ::neverd::limits::gui_config::kSecondaryTextDelegateSecondaryMargin;
  // Measure from the leading edge, including the icon slot, in either
  // direction.
  const QRect text = QStyle::visualRect(
      item.direction, item.rect,
      style->subElementRect(QStyle::SE_ItemViewItemText, &item, widget));
  const int room = std::max(
      0, right - width -
             ::neverd::limits::gui_config::kSecondaryTextDelegateSecondaryGap -
             text.left());
  // A command name comes before its shortcut or source. Address lists
  // keep the address visible even when the symbol name has to elide.
  if (priority_ == Priority::Title &&
      room < item.fontMetrics.horizontalAdvance(item.text)) {
    style->drawControl(QStyle::CE_ItemViewItem, &item, painter, widget);
    return;
  }
  if (!secondary.isEmpty())
    item.text =
        item.fontMetrics.elidedText(item.text, item.textElideMode, room);
  style->drawControl(QStyle::CE_ItemViewItem, &item, painter, widget);

  // Use only leftover space between the command and its keycap. Never
  // truncate a translated title just to show its English search alias.
  if (!alias.isEmpty()) {
    const int start =
        text.left() + item.fontMetrics.horizontalAdvance(item.text) +
        ::neverd::limits::gui_config::kSecondaryTextDelegateSecondaryGap;
    const int end = secondary.isEmpty() ? right : text.left() + room;
    const int aliasWidth = item.fontMetrics.horizontalAdvance(alias);
    if (aliasWidth <= end - start) {
      const QRect slot(start, item.rect.top(), aliasWidth, item.rect.height());
      painter->save();
      painter->setFont(item.font);
      painter->setPen(
          item.state & QStyle::State_Selected
              ? item.palette.color(QPalette::HighlightedText)
              : Theme::instance().chrome(QStringLiteral("SecondaryText")));
      painter->drawText(QStyle::visualRect(item.direction, item.rect, slot),
                        Qt::AlignCenter, alias);
      painter->restore();
    }
  }
  if (secondary.isEmpty())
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
  const QRect slot(right - width + 1, item.rect.top(), width,
                   item.rect.height());
  const auto hint =
      QStyle::alignedRect(Qt::LeftToRight, Qt::AlignCenter, size,
                          QStyle::visualRect(item.direction, item.rect, slot));
  if (key) {
    paintKeyHint(*painter, hint, secondary, color);
  } else {
    painter->setPen(color);
    painter->drawText(hint, Qt::AlignCenter, secondary);
  }
  painter->restore();
}

} // namespace neverd::gui
