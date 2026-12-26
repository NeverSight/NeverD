#include "SecondaryTextDelegate.h"

#include "../Config.h"
#include "FilterExcerpt.h"
#include "Theme.h"
#include "WorkbenchStyle.h"

#include <QAbstractItemView>
#include <QApplication>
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

/// Change the ink, not the font. Lay out a single line so ligatures,
/// right-to-left scripts and the baseline survive a change of query.
void paintFiltered(QPainter &painter, const QRect &rect, const QFont &font,
                   const QString &label, const QStringList &words,
                   const QColor &ink, Qt::LayoutDirection direction) {
  if (label.isEmpty() || rect.isEmpty())
    return;
  const auto &theme = Theme::instance();
  QTextCharFormat hit;
  hit.setForeground(theme.chrome(QStringLiteral("FilterMatch")));
  hit.setFontUnderline(theme.highContrast());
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
    // The command takes precedence over its key. Only a same-line
    // address can displace the name.
    int needed = QStyledItemDelegate::sizeHint(option, index).width();
    const auto address = index.data(SecondaryTextRole).toString();
    if (hint_ == Hint::Address && !address.isEmpty() &&
        !addressLine(option, address))
      needed +=
          QFontMetrics(font_.value_or(option.font)).horizontalAdvance(address) +
          ::neverd::limits::gui_config::kSecondaryTextDelegateSecondaryGap;
    if (needed > option.rect.width()) {
      QToolTip::showText(event->globalPos(),
                         Qt::convertFromPlainText(index.data().toString()),
                         view->viewport(), option.rect);
      return true;
    }
  }
  return QStyledItemDelegate::helpEvent(event, view, option, index);
}

void SecondaryTextDelegate::paint(QPainter *painter,
                                  const QStyleOptionViewItem &option,
                                  const QModelIndex &index) const {
  const QString secondary = index.data(SecondaryTextRole).toString();
  const QString alias = index.data(SearchAliasRole).toString();
  if (secondary.isEmpty() && alias.isEmpty() && words_.isEmpty()) {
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
  const bool showHint = !secondary.isEmpty() &&
                        (priority_ == Priority::Hint ||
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
    item.text = filterExcerpt(item.text, words_, QFontMetricsF(item.font),
                              slot.width(), item.textElideMode);
    paintFiltered(*painter, QStyle::visualRect(item.direction, item.rect, slot),
                  item.font, item.text, words_,
                  item.palette.color(selected ? QPalette::HighlightedText
                                              : QPalette::Text),
                  item.direction);
  }

  // Use only leftover space between the command and its keycap. Never
  // truncate a translated title just to show its English search alias.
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
    paintKeyHint(*painter, hint, secondary, color);
  } else {
    painter->setPen(color);
    painter->drawText(slot, Qt::AlignCenter, secondary);
  }
  painter->restore();
}

} // namespace neverd::gui
