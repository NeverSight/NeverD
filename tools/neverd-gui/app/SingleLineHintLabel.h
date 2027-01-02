//===- SingleLineHintLabel.h - Prefer an unbroken label --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Give a wrapping label its natural width when measuring a row of controls.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_GUI_APP_SINGLELINEHINTLABEL_H
#define NEVERD_TOOLS_NEVERD_GUI_APP_SINGLELINEHINTLABEL_H

#include <QFontMetrics>
#include <QLabel>

namespace neverd::gui {

/// A wrapping QLabel may suggest two short lines. Let the layout first try
/// the whole label on one line, keeping the usual height for narrower widths.
class SingleLineHintLabel final : public QLabel {
public:
  explicit SingleLineHintLabel(QWidget *parent) : QLabel(parent) {
    setTextFormat(Qt::PlainText);
    setWordWrap(true);
  }

  QSize sizeHint() const override {
    return fontMetrics().size(Qt::TextSingleLine, text());
  }
};

} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_SINGLELINEHINTLABEL_H
