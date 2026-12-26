#pragma once

class QAbstractItemView;
class QLineEdit;

namespace neverd::gui {

/// Let Return and Enter open \p view's current item on every system, as the
/// classic list windows do.  macOS item views start editing the item instead
/// and never report it activated, so Enter in a chooser did nothing there.
void activateOnReturn(QAbstractItemView &view);

/// Let plain arrow and page keys browse the view from its filter without
/// moving focus out of the query. Single steps wrap in the command list.
void navigateFromFilter(QLineEdit &filter, QAbstractItemView &view);

} // namespace neverd::gui
