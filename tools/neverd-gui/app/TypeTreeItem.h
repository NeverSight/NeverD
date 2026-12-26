//===- TypeTreeItem.h - Live colors in type trees -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep the semantic role when populating a tree. Resolve the brush when
/// Qt asks for it, so switching themes neither reloads type information nor
/// loses the current member, expansion state or evidence scroll position.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_GUI_APP_TYPETREEITEM_H
#define NEVERD_TOOLS_NEVERD_GUI_APP_TYPETREEITEM_H

#include "Theme.h"

#include <QBrush>
#include <QMetaType>
#include <QTreeWidgetItem>
#include <QVariant>

namespace neverd::gui {

class TypeTreeItem final : public QTreeWidgetItem {
public:
  using QTreeWidgetItem::QTreeWidgetItem;

  void setInk(int column, ColorRole ink) {
    setData(column, Qt::ForegroundRole, QVariant::fromValue(ink));
  }

  QVariant data(int column, int role) const override {
    const auto value = QTreeWidgetItem::data(column, role);
    if (role == Qt::ForegroundRole &&
        value.metaType() == QMetaType::fromType<ColorRole>())
      return QBrush(Theme::instance().color(value.value<ColorRole>()));
    return value;
  }
};

} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_TYPETREEITEM_H
