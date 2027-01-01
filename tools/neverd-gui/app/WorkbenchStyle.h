#pragma once

#include <QList>
#include <QProxyStyle>
#include <QStringList>
#include <initializer_list>

class QDialogButtonBox;
class QHeaderView;
class QLayoutItem;
class QLabel;
class QLineEdit;
class QPushButton;
class QToolButton;

namespace neverd::gui {

/// Share spare viewport width among the text columns until a reader
/// drags one of them. Unlike QHeaderView::Stretch, all stay interactive.
class TableTextWidths {
public:
  TableTextWidths(std::initializer_list<int> columns);
  void fit(QHeaderView &header, int viewportWidth);

private:
  struct Column {
    int index;
    int fitted;
  };
  QList<Column> columns_;
};

/// Inset the paint and focus outline without shrinking the button.
QRect iconButtonFaceRect(const QRect &target, int side);

/// Non-interactive native shortcuts in the command palette and shortcut list.
QSize keyHintSize(const QFontMetrics &metrics, const QString &keys);
void paintKeyHint(QPainter &painter, const QRect &bounds, const QString &keys,
                  const QColor &ink);
QSize keyHintsSize(const QFontMetrics &metrics, const QStringList &labels);
void paintKeyHints(QPainter &painter, const QRect &bounds,
                   const QStringList &labels, Qt::LayoutDirection direction,
                   const QColor &ink);

/// Align a wrapping message and its leading glyph on the first line.
void setStatusMessage(QLabel &label, QLabel &glyph, const QString &text);

/// Change a status line's ink only when its role changes. The theme sheet
/// supplies the match, miss and error colors; an empty tone restores the hint.
void setStatusTone(QLabel &label, const QString &tone);

/// The same magnifier leads the command center and list filters.
void paintSearchLens(QPainter &painter, qreal left, qreal middle,
                     const QColor &ink);

/// A list filter, with a passive leading magnifier and Qt's trailing clear
/// button. Ordinary form fields, even clearable ones, stay plain.
QLineEdit *makeFilterEdit(QWidget *parent);

/// Share a compact glyph and a full keyboard/pointer target. The caller
/// chooses the command icon for an action or the quieter ink of a list row.
QToolButton *makeRowTool(QWidget *parent, const QIcon &symbol);

/// An icon and a verb identify a secondary command in a strip. Keep the
/// existing button, including its text, menu, shortcuts and Return behavior.
void styleCommandButton(QPushButton &button, const QString &iconName);
void styleCommandButton(QPushButton &button, const QIcon &symbol);

/// Insert a flat footer action on its own. Align the ink to the content;
/// keep the full pointer target by letting it reach into the margin.
QLayoutItem *leadingCommandItem(QPushButton &button);

/// Place a leading flat reset command on the content edge. Insert the
/// returned item into the dialog layout instead of adding the box again.
QLayoutItem *resetCommandRow(QDialogButtonBox &box, QPushButton &reset);

/// The workbench's widget style: Fusion, which renders the palette faithfully
/// on every platform, with keyboard cues as on Windows and GNOME.  Menus,
/// buttons and labels underline their mnemonic letters only while Alt is held,
/// and a menu that Alt and a letter opened keeps them until it closes.  The
/// mnemonics work either way; always drawn, they make every menu title and
/// item look misprinted.  A combo box's list is drawn like a menu, which the
/// theme style sheet reaches through a styled item delegate, and message
/// boxes show the workbench's own icons.
class WorkbenchStyle final : public QProxyStyle {
  Q_OBJECT
public:
  WorkbenchStyle();

  int styleHint(StyleHint hint, const QStyleOption *option = nullptr,
                const QWidget *widget = nullptr,
                QStyleHintReturn *returnData = nullptr) const override;
  int pixelMetric(PixelMetric metric, const QStyleOption *option = nullptr,
                  const QWidget *widget = nullptr) const override;
  void drawPrimitive(PrimitiveElement element, const QStyleOption *option,
                     QPainter *painter,
                     const QWidget *widget = nullptr) const override;
  void drawControl(ControlElement element, const QStyleOption *option,
                   QPainter *painter,
                   const QWidget *widget = nullptr) const override;
  QSize sizeFromContents(ContentsType type, const QStyleOption *option,
                         const QSize &contents,
                         const QWidget *widget = nullptr) const override;
  QRect subElementRect(SubElement element, const QStyleOption *option,
                       const QWidget *widget = nullptr) const override;
  QIcon standardIcon(StandardPixmap pixmap,
                     const QStyleOption *option = nullptr,
                     const QWidget *widget = nullptr) const override;
  QPixmap standardPixmap(StandardPixmap pixmap,
                         const QStyleOption *option = nullptr,
                         const QWidget *widget = nullptr) const override;
  using QProxyStyle::polish;
  using QProxyStyle::unpolish;
  void polish(QApplication *application) override;
  void polish(QWidget *widget) override;
  void unpolish(QApplication *application) override;

  /// Whether mnemonic letters are underlined now.
  bool keyboardCues() const { return cues_; }

protected:
  bool eventFilter(QObject *watched, QEvent *event) override;

private:
  void setKeyboardCues(bool on);
  void releaseAfterMenu();

  bool cues_ = false;
  // Alt was released while the menu it opened still showed.
  bool heldByMenu_ = false;
};

} // namespace neverd::gui
