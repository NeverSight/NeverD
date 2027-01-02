#pragma once

#include <QFont>
#include <QList>
#include <QPair>
#include <QStringList>
#include <QStyledItemDelegate>
#include <optional>

namespace neverd::gui {

/// Use the chosen code typeface at list size, independent of editor zoom.
QFont codeColumnFont();

/// Text inset after the item's icon and the style's focus margins.
QRect cellTextRect(const QStyleOptionViewItem &item, const QWidget &view);

/// Mark one source range (UTF-16), even when the name occurs twice.
void paintOccurrence(QPainter &painter, QStyleOptionViewItem item, int start,
                     int length);

/// Highlight specific UTF-16 ranges without changing the identifier's width.
/// Selection and high contrast also distinguish matches by an underline.
void paintMatchRanges(QPainter &painter, const QRect &rect, const QFont &font,
                      const QString &label, const QList<QPair<int, int>> &runs,
                      const QColor &ink, Qt::LayoutDirection direction,
                      bool selected);

/// Change the ink, not the font. Lay out a single line so ligatures,
/// right-to-left scripts and the baseline survive a change of query.
void paintFiltered(QPainter &painter, const QRect &rect, const QFont &font,
                   const QString &label, const QStringList &words,
                   const QColor &ink, Qt::LayoutDirection direction);

/// Draws an item's text with a dimmed secondary text, such as an address or
/// a shortcut, at the item's trailing edge, as quick-pick lists describe their
/// entries.  The secondary text is the item's SecondaryTextRole data.
/// Shortcut entries carry a list of distinct native labels instead of
/// punctuation-delimited text.
class SecondaryTextDelegate final : public QStyledItemDelegate {
public:
  static constexpr int SecondaryTextRole = Qt::UserRole + 100;
  static constexpr int SearchAliasRole = Qt::UserRole + 101;
  enum class Hint { Dimmed, FullContrast, Shortcut, Address, MatchedSource };
  enum class Priority { Hint, Title };

  /// \p font, when given, is the font the secondary text prints in.
  explicit SecondaryTextDelegate(std::optional<QFont> font = std::nullopt,
                                 QObject *parent = nullptr,
                                 Hint hint = Hint::Dimmed,
                                 Priority priority = Priority::Hint);

  void setSearchWords(const QStringList &words) { words_ = words; }

  QSize sizeHint(const QStyleOptionViewItem &option,
                 const QModelIndex &index) const override;
  bool helpEvent(QHelpEvent *event, QAbstractItemView *view,
                 const QStyleOptionViewItem &option,
                 const QModelIndex &index) override;
  void paint(QPainter *painter, const QStyleOptionViewItem &option,
             const QModelIndex &index) const override;

private:
  int addressLine(const QStyleOptionViewItem &item,
                  const QString &address) const;

  std::optional<QFont> font_;
  Hint hint_;
  Priority priority_;
  QStringList words_;
};

} // namespace neverd::gui
