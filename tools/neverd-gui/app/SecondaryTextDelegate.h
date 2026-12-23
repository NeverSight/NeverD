#pragma once

#include <QFont>
#include <QStyledItemDelegate>
#include <optional>

namespace neverd::gui {

/// Draws an item's text with a dimmed secondary text, such as an address or
/// a shortcut, at the item's trailing edge, as quick-pick lists describe their
/// entries.  The secondary text is the item's SecondaryTextRole data.
class SecondaryTextDelegate final : public QStyledItemDelegate {
public:
  static constexpr int SecondaryTextRole = Qt::UserRole + 100;
  static constexpr int SearchAliasRole = Qt::UserRole + 101;
  enum class Hint { Dimmed, FullContrast, Shortcut };
  enum class Priority { Hint, Title };

  /// \p font, when given, is the font the secondary text prints in.
  explicit SecondaryTextDelegate(std::optional<QFont> font = std::nullopt,
                                 QObject *parent = nullptr,
                                 Hint hint = Hint::Dimmed,
                                 Priority priority = Priority::Hint);

  void paint(QPainter *painter, const QStyleOptionViewItem &option,
             const QModelIndex &index) const override;

private:
  std::optional<QFont> font_;
  Hint hint_;
  Priority priority_;
};

} // namespace neverd::gui
