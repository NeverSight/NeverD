//===- LoadHeading.h - File and load question headings ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Align supporting lines with the title, not the icon, in either direction.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_GUI_APP_LOADHEADING_H
#define NEVERD_TOOLS_NEVERD_GUI_APP_LOADHEADING_H

#include "../Config.h"
#include "IconLabel.h"
#include "Icons.h"

#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QString>
#include <QStyle>
#include <QVBoxLayout>

namespace neverd::gui {

inline QVBoxLayout *addLoadHeading(QVBoxLayout &layout, QLabel &title,
                                   const QString &glyph) {
  auto *row = new QHBoxLayout;
  row->setSpacing(::neverd::limits::gui_config::kWorkbenchStyleDialogSpacing);
  auto *mark = new IconLabel(icon(glyph), title.parentWidget());
  mark->setMinimumHeight(title.fontMetrics().height());
  row->addWidget(mark, 0, Qt::AlignTop);

  auto *lines = new QVBoxLayout;
  lines->setSpacing(
      ::neverd::limits::gui_config::kLoadQuestionDialogLineSpacing);
  auto font = title.font();
  font.setWeight(QFont::DemiBold);
  title.setFont(font);
  // A Latin file name still starts next to its glyph in an RTL window.
  title.setAlignment(QStyle::visualAlignment(
      title.layoutDirection(), Qt::AlignLeading | Qt::AlignVCenter));
  lines->addWidget(&title);
  row->addLayout(lines, 1);
  layout.addLayout(row);
  return lines;
}

} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_LOADHEADING_H
