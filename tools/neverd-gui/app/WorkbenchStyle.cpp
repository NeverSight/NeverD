#include "WorkbenchStyle.h"

#include "../Config.h"
#include "DevicePixels.h"
#include "Icons.h"
#include "Language.h"
#include "Theme.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFileDialog>
#include <QFileSystemModel>
#include <QFocusEvent>
#include <QFontDialog>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIconEngine>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLayoutItem>
#include <QLineEdit>
#include <QMargins>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QScreen>
#include <QShortcut>
#include <QSplitter>
#include <QSplitterHandle>
#include <QStatusBar>
#include <QStyleFactory>
#include <QStyleOption>
#include <QStyledItemDelegate>
#include <QTabBar>
#include <QTextEdit>
#include <QTimer>
#include <QToolButton>
#include <QTreeView>
#include <QtMath>
#include <algorithm>
#include <optional>

namespace neverd::gui {
namespace {
/// The location combo and its navigation and view tools in Qt's file dialog.
constexpr char FileDialogTools[] = "hboxLayout";
constexpr char FileDialogLocation[] = "lookInCombo";
constexpr char FileDialogName[] = "fileNameEdit";
/// The object name of Qt's file dialog places pane.
constexpr char FileDialogPlaces[] = "sidebar";
/// The object name of Qt's file dialog detail view.
constexpr char FileDialogDetails[] = "treeView";
/// A user can resize the places pane after its first fit.
constexpr char FittedPlaces[] = "neverdFittedPlaces";
/// Marks a detail view whose columns already follow its folders.
constexpr char FittedColumns[] = "neverdFittedColumns";
/// Marks a header whose columns keep their headings whole.
constexpr char FittedHeadings[] = "neverdFittedHeadings";
/// A filter has its own focus cue, the lens.
constexpr char SearchField[] = "neverdSearchField";
/// Remember keyboard entry while a popup temporarily takes focus.
constexpr char KeyboardEntry[] = "neverdKeyboardEntry";
/// The object names of the widgets whose boxes the theme style sheet names:
/// the Quick Start dialog's actions, which paint themselves, the patch
/// editor, the card a file's loading shows on, and the command palette.
constexpr char QuickStartAction[] = "quickStartAction";
constexpr char PatchEditor[] = "patchEditor";
constexpr char LoadProgressCard[] = "loadProgressCard";
constexpr char CommandPalette[] = "commandPalette";

/// Keep the six tools together and leave the extra width to the path.
void fitFileTools(QFileDialog &dialog) {
  auto *row = dialog.findChild<QHBoxLayout *>(QLatin1String(FileDialogTools));
  if (!row)
    return;
  namespace config = ::neverd::limits::gui_config;
  constexpr int side = config::kRowToolGlyph;
  constexpr int target = config::kRowToolTarget;
  row->setSpacing(0);
  for (int i = 0; i < row->count(); ++i) {
    if (auto *tool = qobject_cast<QToolButton *>(row->itemAt(i)->widget())) {
      tool->setIconSize(QSize(side, side));
      tool->setFixedSize(target, target);
    }
  }
}

/// Give common folder names room without letting a long favorite take
/// over the file list. Change the initial split, not the pane's minimum.
void fitFilePlaces(QFileDialog &dialog) {
  auto *places =
      dialog.findChild<QAbstractItemView *>(QLatin1String(FileDialogPlaces));
  if (!places || places->property(FittedPlaces).toBool())
    return;
  auto *split = qobject_cast<QSplitter *>(places->parentWidget());
  if (!split || split->count() != 2 || split->widget(0) != places)
    return;
  places->setProperty(FittedPlaces, true);
  const auto sizes = split->sizes();
  const int room = sizes.front() + sizes.back();
  const int frame = places->width() - places->viewport()->width();
  const int wanted = places->sizeHintForColumn(0) + frame +
                     ::neverd::limits::gui_config::kWorkbenchStyleDialogSpacing;
  const int width = std::min(
      {wanted, room / 2,
       ::neverd::limits::gui_config::kWorkbenchStyleFileColumnMaximumWidth});
  if (sizes.front() > 0 && sizes.front() < width)
    split->setSizes({width, room - width});
}

/// Qt's file type descriptions can be longer than the file names. Measure
/// metadata once when a directory fills, not on every splitter movement.
class FileColumns final : public QObject {
public:
  FileColumns(QTreeView &details, QFileSystemModel &files)
      : QObject(&details), details_(details) {
    auto *header = details.header();
    header->setStretchLastSection(false);
    header->setSectionResizeMode(0, QHeaderView::Interactive);
    connect(header, &QHeaderView::geometriesChanged, this, [this] {
      if (details_.viewport()->width() != width_)
        fitName();
    });
    auto *fit = new QTimer(this);
    fit->setSingleShot(true);
    connect(fit, &QTimer::timeout, this, [this] {
      for (int column = 1; column < details_.header()->count(); ++column) {
        if (details_.isColumnHidden(column))
          continue;
        details_.resizeColumnToContents(column);
        details_.setColumnWidth(
            column, std::min(details_.columnWidth(column),
                             ::neverd::limits::gui_config::
                                 kWorkbenchStyleFileColumnMaximumWidth));
      }
      typeWidth_ = details_.columnWidth(Type);
      fitName();
    });
    const auto refit = [fit] { fit->start(0); };
    connect(&files, &QFileSystemModel::rootPathChanged, fit, refit);
    connect(&files, &QFileSystemModel::directoryLoaded, fit, refit);
    connect(&files, &QAbstractItemModel::rowsInserted, fit, refit);
    refit();
  }

private:
  void fitName() {
    namespace config = ::neverd::limits::gui_config;
    auto *header = details_.header();
    // Late model notifications must not undo a drag in the same viewport.
    if (width_ == details_.viewport()->width() &&
        details_.columnWidth(0) != fittedName_)
      return;
    width_ = details_.viewport()->width();
    const int name = std::max(
        header->sectionSizeHint(0),
        config::kWorkbenchStyleFileNameDigits *
                details_.fontMetrics().horizontalAdvance(QLatin1Char('0')) +
            config::kWorkbenchStyleSmallIconSize +
            config::kWorkbenchStyleDialogSpacing);
    int room = width_ - (header->length() - details_.columnWidth(0));
    // Keep the size and date intact. Let the type yield to the name first,
    // then scroll. Neither the name nor the places divider is locked.
    if (typeWidth_ && !details_.isColumnHidden(Type)) {
      room += details_.columnWidth(Type);
      const int type = std::max(header->sectionSizeHint(Type),
                                std::min(typeWidth_, room - name));
      details_.setColumnWidth(Type, type);
      room -= type;
    }
    details_.setColumnWidth(0, std::max(name, room));
    fittedName_ = details_.columnWidth(0);
  }

  static constexpr int Type = 2; // QFileSystemModel: name, size, type, date.
  QTreeView &details_;
  int typeWidth_ = 0;
  int fittedName_ = 0;
  int width_ = -1;
};

/// Opens Qt's file and font dialogs with room for their lists; their
/// layouts' least sizes show only a few rows.
void openWithRoom(QDialog &dialog) {
  const QSize room =
      qobject_cast<QFileDialog *>(&dialog)
          ? ::neverd::limits::gui_config::kWorkbenchStyleFileDialogSize
          : ::neverd::limits::gui_config::kWorkbenchStyleFontDialogSize;
  QSize size = dialog.size().expandedTo(room.grownBy(dialog.contentsMargins()));
  if (const QScreen *screen = dialog.screen())
    size = size.boundedTo(screen->availableSize());
  dialog.resize(size);
}

/// Where keyboard focus frames a control: a button's whole face, a check
/// box's or radio button's box with its label, a tab; the rectangle Qt gives
/// hugs only the label.  The frame's line runs just inside it.
QRect focusFrame(const QStyleOption &option, const QWidget *widget) {
  QRect frame = option.rect;
  if (qobject_cast<const QPushButton *>(widget) ||
      qobject_cast<const QToolButton *>(widget)) {
    frame = widget->rect();
  } else if (qobject_cast<const QCheckBox *>(widget) ||
             qobject_cast<const QRadioButton *>(widget)) {
    const auto *box = static_cast<const QAbstractButton *>(widget);
    QStyleOptionButton button;
    button.initFrom(box);
    button.text = box->text();
    button.icon = box->icon();
    button.iconSize = box->iconSize();
    const QRect indicator =
        widget->style()->subElementRect(qobject_cast<const QRadioButton *>(box)
                                            ? QStyle::SE_RadioButtonIndicator
                                            : QStyle::SE_CheckBoxIndicator,
                                        &button, widget);
    const int margin =
        ::neverd::limits::gui_config::kWorkbenchStyleFocusFrameMargin;
    frame = frame.united(indicator).adjusted(-margin, -margin, margin, margin) &
            widget->rect();
  } else if (const auto *tabs = qobject_cast<const QTabBar *>(widget)) {
    if (const int tab = tabs->tabAt(option.rect.center()); tab >= 0)
      frame = tabs->tabRect(tab);
  }
  return frame;
}

/// Keeps each column a person can resize at least as wide as its heading:
/// when the header first shows, when its columns or headings change and when
/// the language changes.  A person can still narrow a column afterwards.
class HeadingFitter final : public QObject {
public:
  explicit HeadingFitter(QHeaderView *header)
      : QObject(header), header_(header) {
    header->installEventFilter(this);
    connect(header, &QHeaderView::sectionCountChanged, this,
            &HeadingFitter::schedule);
    schedule();
  }

  bool eventFilter(QObject *, QEvent *event) override {
    switch (event->type()) {
    case QEvent::Show:
      if (!shown_) {
        shown_ = true;
        schedule();
      }
      break;
    case QEvent::LanguageChange:
    case QEvent::FontChange:
    case QEvent::StyleChange:
      schedule();
      break;
    default:
      break;
    }
    return false;
  }

private:
  void schedule() {
    if (pending_)
      return;
    pending_ = true;
    // After the models answer in the new language and the style sheet sets
    // the headings' font and padding.
    QTimer::singleShot(0, this, [this] {
      pending_ = false;
      fit();
    });
  }

  void fit() {
    if (model_ != header_->model()) {
      if (model_)
        disconnect(model_, nullptr, this, nullptr);
      model_ = header_->model();
      if (model_) {
        connect(model_, &QAbstractItemModel::headerDataChanged, this,
                &HeadingFitter::schedule);
        connect(model_, &QAbstractItemModel::modelReset, this,
                &HeadingFitter::schedule);
      }
    }
    if (!model_)
      return;
    for (int logical = 0; logical < header_->count(); ++logical) {
      if (header_->isSectionHidden(logical) ||
          header_->sectionResizeMode(logical) != QHeaderView::Interactive)
        continue;
      // A last column that stretches takes the size it is given as the least
      // it shrinks to, so it keeps its heading too, and a table narrower than
      // its headings scrolls sideways.
      if (const int heading = header_->sectionSizeHint(logical);
          header_->sectionSize(logical) < heading)
        header_->resizeSection(logical, heading);
    }
  }

  QHeaderView *header_;
  QPointer<QAbstractItemModel> model_;
  bool shown_ = false;
  bool pending_ = false;
};

/// The color of the surface \p widget stands on: its nearest ancestor that
/// paints an opaque background.  A style sheet's background reaches the
/// palette of the widget it styles.
QColor surfaceBehind(const QWidget *widget) {
  for (const QWidget *ancestor = widget ? widget->parentWidget() : nullptr;
       ancestor; ancestor = ancestor->parentWidget()) {
    const QColor color = ancestor->palette().color(ancestor->backgroundRole());
    if (color.alpha() == 255 &&
        (ancestor->autoFillBackground() ||
         ancestor->testAttribute(Qt::WA_StyledBackground) ||
         ancestor->isWindow()))
      return color;
  }
  return Theme::instance().chrome(QStringLiteral("Window"));
}

/// A theme glyph of the chrome, in the current theme's variant.
QIcon chromeGlyph(const char *name) {
  return icon(QLatin1String(name) + QLatin1Char('-') +
              Theme::modeName(Theme::instance().mode()));
}

/// A check and a submenu chevron share the trailing padding unless the
/// same command can show both. Reserve that space even while unchecked.
int menuTrailingPadding(const QStyleOptionMenuItem &item) {
  namespace config = ::neverd::limits::gui_config;
  const bool both = item.menuItemType == QStyleOptionMenuItem::SubMenu &&
                    item.checkType != QStyleOptionMenuItem::NotCheckable;
  return config::kWorkbenchStyleMenuItemPaddingRight +
         (both ? config::kWorkbenchStyleMenuArrowSize : 0);
}

/// A square of \p size at the leading edge of \p rect, \p inset in from it.
QRect leadingSquare(Qt::LayoutDirection direction, const QRect &rect, int size,
                    int inset) {
  return QStyle::alignedRect(direction, Qt::AlignLeft | Qt::AlignVCenter,
                             QSize(size, size), rect)
      .translated(direction == Qt::LeftToRight ? inset : -inset, 0);
}

bool drawsMnemonics(const QWidget *widget) {
  return qobject_cast<const QMenuBar *>(widget) ||
         qobject_cast<const QMenu *>(widget) ||
         qobject_cast<const QAbstractButton *>(widget) ||
         qobject_cast<const QLabel *>(widget) ||
         qobject_cast<const QGroupBox *>(widget) ||
         qobject_cast<const QTabBar *>(widget);
}

/// A color of the theme's chrome (ChromeColors.def).
QColor chrome(const char *name) {
  return Theme::instance().chrome(QLatin1String(name));
}

/// The chrome color \p name where the theme draws it, as a high contrast
/// theme outlines what the others fill, or else \p otherwise.
QColor chromeOr(const char *name, const QColor &otherwise) {
  const QColor color = chrome(name);
  return color.alpha() > 0 ? color : otherwise;
}

/// The style option \p widget hands the style as it paints itself, with the
/// state the style sheet's pseudo-states read: a tool button counts as
/// pressed while its menu shows, a push button as a dialog's default while it
/// has focus.
template <typename Widget, typename Option>
Option paintedOption(const Widget &widget) {
  // Qt lets only the widget's subclasses fill one in.
  struct Access : Widget {
    using Widget::initStyleOption;
  };
  Option option;
  (widget.*(&Access::initStyleOption))(&option);
  return option;
}

/// Whether \p widget stands inside an \p Ancestor, as a style sheet's
/// descendant selector matches it.
template <typename Ancestor> bool inside(const QWidget &widget) {
  for (const QWidget *parent = widget.parentWidget(); parent;
       parent = parent->parentWidget())
    if (qobject_cast<const Ancestor *>(parent))
      return true;
  return false;
}

/// Whether \p widget is a field: a line edit other than a combo box's or spin
/// box's own editor, a combo box, a spin box, a text edit that takes
/// typing or a dialog panel marked for keyboard inspection.
bool isField(const QWidget &widget) {
  if (qobject_cast<const QComboBox *>(&widget) ||
      qobject_cast<const QAbstractSpinBox *>(&widget))
    return true;
  if (qobject_cast<const QLineEdit *>(&widget))
    return !inside<QComboBox>(widget) &&
           !qobject_cast<const QAbstractSpinBox *>(widget.parentWidget());
  if (!qobject_cast<const QAbstractScrollArea *>(&widget))
    return false;
  if (widget.property("readPanel").toBool())
    return true;
  if (const auto *plain = qobject_cast<const QPlainTextEdit *>(&widget))
    return !plain->isReadOnly();
  if (const auto *rich = qobject_cast<const QTextEdit *>(&widget))
    return !rich->isReadOnly();
  return false;
}

// The viewport and a combo's editor get the clicks, but the enclosing
// field owns the focus cue. Changing input there sends no new FocusIn.
void fieldInput(QObject *target, bool keyboard) {
  auto *field = QApplication::focusWidget();
  if (!field || !target->isWidgetType() ||
      (field != target &&
       !field->isAncestorOf(static_cast<QWidget *>(target))) ||
      field->property(KeyboardEntry).toBool() == keyboard || !isField(*field))
    return;
  field->setProperty(KeyboardEntry, keyboard);
  field->update();
}

/// The face of a button or field that cannot act: the control receded to a
/// faint plate, inside a faint edge where the theme's plate alone would be
/// lost, neither standing out from the surface by more than a quarter.
/// Visual Studio Code fades a disabled button whole, and Windows 11 keeps a
/// plate under its disabled button, text box and combo box
/// (ControlFillColorDisabled).  An outline alone, as strong as an enabled
/// button's fill, read as an empty frame, and a row of them as a wall of
/// wire.
DeviceBox disabledFace() {
  DeviceBox face;
  face.radius = ::neverd::limits::gui_config::kWorkbenchStyleControlRadius;
  face.fill = chrome("ControlDisabled");
  face.border = chrome("ControlDisabledBorder");
  // Without an edge the plate takes the whole box, to the pixel.
  if (face.border.alpha() == 0)
    face.borderWidth = 0;
  return face;
}

/// Distinguish writing areas from short fields and selectors. A disabled
/// editor shows no frame; other disabled fields keep a faint plate.
DeviceBox fieldFace(const QWidget &field) {
  DeviceBox face;
  face.radius = ::neverd::limits::gui_config::kWorkbenchStyleCardRadius;
  const auto &theme = Theme::instance();
  // Frameless read-only facts share the form surface. Focus still shows
  // where copying will act, and high contrast retains the field outline.
  if (const auto *line = qobject_cast<const QLineEdit *>(&field);
      line && line->isReadOnly() && !line->hasFrame() && !line->hasFocus() &&
      !theme.highContrast()) {
    face.borderWidth = 0;
    return face;
  }
  const bool editor = qobject_cast<const QAbstractScrollArea *>(&field);
  if (!field.isEnabled()) {
    if (!editor) {
      auto disabled = disabledFace();
      disabled.radius = face.radius;
      return disabled;
    }
    face.borderWidth = 0;
    return face;
  }
  const bool focus = field.hasFocus();
  // Use the existing bottom pixel row instead of outlining a whole page.
  // Keep the full perimeter for high contrast, regardless of input device.
  const auto markFocus = [&] {
    if (!focus)
      return;
    if (!theme.highContrast()) {
      if (!field.property(KeyboardEntry).toBool())
        return;
      face.edges = Qt::BottomEdge;
    }
    face.border = chrome("FieldFocus");
  };
  // A frameless selector belongs to a toolbar. Keep the chevron, but only
  // paint a face on interaction. High contrast keeps the field outline.
  const auto *combo = qobject_cast<const QComboBox *>(&field);
  if (combo && !combo->hasFrame() && !theme.highContrast()) {
    const auto option = paintedOption<QComboBox, QStyleOptionComboBox>(*combo);
    if (option.state & (QStyle::State_On | QStyle::State_Sunken))
      face.fill = chrome("ToolButtonChecked");
    else if (option.state & QStyle::State_MouseOver)
      face.fill = chrome("ToolBarHover");
    markFocus();
    return face;
  }
  if (editor) {
    // Read-only panels keep the same paper when copying. A click needn't
    // draw a bright box around the whole result; Tab must be easy to see.
    if (field.property("readPanel").toBool()) {
      face.fill = chrome("ReadPanel");
      face.border = chrome(focus ? "InputBorder" : "Border");
      markFocus();
      return face;
    }
    // A form's keyboard ring overwhelms a whole page of text. Lift the
    // paper instead and keep the white page's hairline still. In high
    // contrast the outline identifies the editor even before entry.
    face.fill = chrome(focus ? "TextField" : "EditorRest");
    if (theme.highContrast())
      face.border = chrome(focus ? "FieldFocus" : "InputBorder");
    else if (theme.dark())
      face.borderWidth = 0;
    else
      face.border = chrome("Border");
    return face;
  }
  // Direct single-line prompts only, not a combo's internal editor.
  // Match the prompt padding in theme.qss.
  const bool command =
      field.objectName() == QLatin1String("outputCommand") ||
      field.objectName() == QLatin1String("bookmarkDescription") ||
      (field.objectName() == QLatin1String(FileDialogName) &&
       qobject_cast<const QFileDialog *>(field.window())) ||
      field.objectName() == QLatin1String("findInViewText") ||
      (qobject_cast<const QLineEdit *>(&field) &&
       qobject_cast<QInputDialog *>(field.parentWidget()));
  if (!theme.highContrast() &&
      (command || field.property(SearchField).toBool())) {
    // Command inputs sit above the panel. A shared lift and the search
    // lens show focus without a bright frame or a recessed editor.
    face.fill = chrome(focus ? "CommandInputActive" : "Input");
    face.border = chrome(focus ? "InputBorder" : "Border");
    if (command && !focus)
      face.borderWidth = 0;
    return face;
  }
  // Paint the outer box once, including for spin boxes and editable combos.
  const bool choice = combo && !combo->isEditable();
  face.fill = chrome(choice ? "ChoiceField" : "TextField");
  face.border =
      chrome(focus || field.underMouse() ? "FieldHover" : "InputBorder");
  markFocus();
  return face;
}

/// A standalone action keeps an edge. Flat commands need one only in high
/// contrast. A secondary answer, Cancel, Close or copy command has a
/// quiet face. The actual default, including a cautious No, takes priority
/// without changing keyboard focus or what Return does.
DeviceBox pushButtonFace(const QPushButton &button) {
  const auto option = paintedOption<QPushButton, QStyleOptionButton>(button);
  const bool enabled = option.state & QStyle::State_Enabled;
  const bool hover = enabled && (option.state & QStyle::State_MouseOver);
  DeviceBox face;
  face.radius = ::neverd::limits::gui_config::kWorkbenchStyleControlRadius;
  if ((option.features & QStyleOptionButton::DefaultButton) ||
      button.property("mainAction").toBool()) {
    if (!enabled) {
      face.fill = chrome("ButtonPrimaryDisabled");
      face.border = chrome("ButtonPrimaryDisabledBorder");
      return face;
    }
    face.fill =
        chrome(option.state & QStyle::State_Sunken ? "ButtonPrimaryPressed"
               : hover                             ? "ButtonPrimaryHover"
                                                   : "ButtonPrimary");
    face.border =
        hover ? chromeOr("ButtonHoverBorder", chrome("ButtonPrimaryBorder"))
              : chrome("ButtonPrimaryBorder");
    return face;
  }
  const bool flat = button.isFlat() && !Theme::instance().highContrast();
  if (!enabled)
    return flat ? face : disabledFace();

  const bool pressed = option.state & (QStyle::State_Sunken | QStyle::State_On);
  const auto *box =
      qobject_cast<const QDialogButtonBox *>(button.parentWidget());
  if (box && !Theme::instance().highContrast() &&
      (box->button(QDialogButtonBox::Cancel) == &button ||
       box->button(QDialogButtonBox::Close) == &button ||
       box->button(QDialogButtonBox::Yes) == &button ||
       box->button(QDialogButtonBox::No) == &button ||
       (flat && button.property("copyCommand").toBool()))) {
    // Use the default answer's corners and full height. Even a transparent
    // border insets the painted fill by half its width.
    face.fill = chrome("ChoiceField");
    face.borderWidth = 0;
  } else if (!flat) {
    face.border = chrome("ButtonBorder");
  }
  if (hover || pressed) {
    face.fill = chrome(pressed ? "ButtonPressed" : "ButtonHover");
    face.border = chromeOr("ButtonHoverBorder", face.border);
  }
  return face;
}

/// An icon can use the small centered face when it fits with space to
/// spare. Leave labels, split menus and large artwork their full width.
bool compactIconTool(const QToolButton &button) {
  constexpr int side = ::neverd::limits::gui_config::kIconButtonFaceSize;
  const QSize icon = button.iconSize();
  return button.toolButtonStyle() == Qt::ToolButtonIconOnly &&
         button.popupMode() != QToolButton::MenuButtonPopup &&
         !button.property("menuChevron").toBool() && !button.icon().isNull() &&
         icon.width() < side && icon.height() < side;
}

/// Hover and selection use fills. A pointer click can also give a button
/// focus, but only keyboard navigation needs a frame. A disclosure shows
/// its state in its chevron instead of a fill. A disabled checked tool keeps
/// the faint plate of a disabled control. Tab scroll arrows stay square.
DeviceBox toolButtonFace(const QToolButton &button, QRect &bounds) {
  namespace config = ::neverd::limits::gui_config;
  const auto option =
      paintedOption<QToolButton, QStyleOptionToolButton>(button);
  const bool enabled = option.state & QStyle::State_Enabled;
  const bool hover = enabled && (option.state & QStyle::State_MouseOver);
  const bool pressed = option.state & QStyle::State_Sunken;
  const bool on = option.state & QStyle::State_On;
  DeviceBox face;
  if (inside<QTabBar>(button)) {
    // A high-contrast hover is an outline. Keep the opaque bar behind
    // the arrow, including where a tab label scrolls underneath it.
    face.fill = chrome("TabBar");
    if (enabled && (pressed || on))
      face.fill = chrome("ToolButtonChecked");
    else if (hover && !Theme::instance().highContrast())
      face.fill = chrome("ToolBarHover");
    if (hover)
      face.border = chrome("ToolBarHoverBorder");
    return face;
  }
  const bool compact = compactIconTool(button);
  if (compact) {
    bounds = iconButtonFaceRect(bounds, config::kIconButtonFaceSize);
    face.radius = config::kIconButtonFaceRadius;
  } else {
    face.radius = config::kWorkbenchStyleToolButtonRadius;
  }
  const bool glyph = button.property("glyphToggle").toBool();
  if (glyph && hover)
    face.fill = chrome("ToolBarHover");
  else if (!glyph && (pressed || on) && enabled)
    face.fill = chrome("ToolButtonChecked");
  else if (!glyph && hover)
    face.fill = chrome("ToolBarHover");
  if (on && !enabled) {
    if (!glyph) {
      const DeviceBox plate = disabledFace();
      face.fill = plate.fill;
      face.border = plate.border;
      face.borderWidth = plate.borderWidth;
    }
  } else if ((option.state & QStyle::State_HasFocus) &&
             (option.state & QStyle::State_KeyboardFocusChange)) {
    face.border = chrome("QuietFocus");
  } else if (hover) {
    face.border = chrome("ToolBarHoverBorder");
  }
  if (compact && (!face.border.isValid() || face.border.alpha() == 0))
    face.borderWidth = 0;
  return face;
}

/// The box the workbench paints under \p widget's own painting, in place of
/// the one its style sheet rule describes: a field's, a button's and a tool
/// button's face, and the frames of a combo box's list, the patch editor, the
/// load card and the command palette.  Their rules keep the box model, with a
/// transparent border of the same width, and the colors are the rules' that
/// came before.  Qt would draw the box across device pixels at a fractional
/// scale (DevicePixels).  None: the widget's own rule paints it, if any.
std::optional<DeviceBox> faceOf(const QWidget &widget, QRect &bounds) {
  namespace config = ::neverd::limits::gui_config;
  if (isField(widget))
    return fieldFace(widget);
  if (const auto *button = qobject_cast<const QPushButton *>(&widget)) {
    // A local sheet can own both the fill and the outline. A workbench
    // plate underneath it shows through the corners of a larger arc.
    if (button->objectName() == QLatin1String(QuickStartAction) ||
        button->property("customButtonFace").toBool())
      return std::nullopt;
    return pushButtonFace(*button);
  }
  if (const auto *button = qobject_cast<const QToolButton *>(&widget)) {
    // A line edit's clear button paints only its glyph. Dock captions
    // paint their own window-control face, not an extra toolbar highlight.
    if (button->inherits("QLineEditIconButton") ||
        button->property("windowControl").toBool())
      return std::nullopt;
    return toolButtonFace(*button, bounds);
  }
  if (qobject_cast<const QAbstractItemView *>(&widget) &&
      inside<QComboBox>(widget))
    return DeviceBox{chrome("Menu"), chrome("MenuSeparator")};
  const QString name = widget.objectName();
  if (name == QLatin1String(PatchEditor))
    return DeviceBox{chrome("Window"), chrome("Border")};
  if (name == QLatin1String(LoadProgressCard))
    return DeviceBox{chrome("Menu"), chrome("Border"), 1, DeviceBox().edges,
                     config::kWorkbenchStyleCardRadius};
  if (name == QLatin1String(CommandPalette))
    return DeviceBox{chrome("Window"), chrome("Border"), 1, DeviceBox().edges,
                     config::kWorkbenchStyleCardRadius};
  return std::nullopt;
}

/// A check box's, radio button's or list item's box and its mark, as the
/// theme drew them through the style sheet: a quiet fill and white mark while
/// on, a quiet edge under the pointer, and only an outline while it cannot
/// act. A list's boxes neither answer the pointer nor dim.
void paintIndicator(QStyle::PrimitiveElement element,
                    const QStyleOption &option, QPainter &painter) {
  namespace config = ::neverd::limits::gui_config;
  const bool radio = element == QStyle::PE_IndicatorRadioButton;
  const bool item = element == QStyle::PE_IndicatorItemViewItemCheck;
  const bool enabled = item || (option.state & QStyle::State_Enabled);
  const bool partial = !radio && (option.state & QStyle::State_NoChange);
  const bool marked = partial || (option.state & QStyle::State_On);
  const bool hover =
      !item && enabled && (option.state & QStyle::State_MouseOver);
  DeviceBox box;
  box.radius =
      radio ? option.rect.width() / 2.0 : config::kWorkbenchStyleCheckBoxRadius;
  if (!enabled) {
    box.fill = marked ? chrome("DisabledText") : QColor();
    box.border = chrome(marked ? "DisabledText" : "DisabledBorder");
  } else if (marked) {
    box.fill = chrome("CheckboxChecked");
    box.border = chrome(hover ? "QuietFocus" : "CheckboxCheckedBorder");
  } else {
    box.fill = chrome("CheckboxBackground");
    box.border = chrome(hover ? "QuietFocus" : "CheckboxBorder");
    if (hover && !Theme::instance().highContrast())
      box.fill = chrome(option.state & QStyle::State_Sunken ? "ButtonPressed"
                                                            : "ButtonHover");
  }
  paintDeviceBox(painter, option.rect, box);
  if (!marked)
    return;
  // The style sheet drew the mark from its image inside the box's border.
  const QIcon mark(QStringLiteral(":/neverd/icons/%1.svg")
                       .arg(QLatin1String(radio     ? "radio_dot"
                                          : partial ? "check_partial"
                                                    : "check")));
  DevicePixels device(painter);
  const QRect area = device.rect(option.rect);
  const int width = device.width(box.borderWidth);
  const QRect inner = area.adjusted(width, width, -width, -width);
  if (!device.snaps()) {
    mark.paint(&painter, inner, Qt::AlignCenter);
    return;
  }
  // On device pixels the mark is drawn at their size, one to one.
  painter.drawPixmap(inner.topLeft(), mark.pixmap(inner.size(), 1.0));
}

/// Reserve the high contrast line and the end separator in every theme so
/// neither the label nor its close button moves on a theme change.
QRect tabContents(const QRect &tab) {
  namespace config = ::neverd::limits::gui_config;
  return tab.adjusted(config::kWorkbenchStyleTabPadding.left(),
                      1 + config::kWorkbenchStyleTabPadding.top(),
                      -1 - config::kWorkbenchStyleTabPadding.right(),
                      -config::kWorkbenchStyleTabPadding.bottom());
}

/// Distinguish the focused pane even when high contrast uses the same
/// ink on every selected page. Keep the platform's reading size and any
/// heavier weight already chosen for accessibility.
QFont activeTabFont(QFont font) {
  if (font.weight() < QFont::Bold) {
    font.setStyleName({});
    font.setWeight(font.weight() < QFont::DemiBold ? QFont::DemiBold
                                                   : QFont::Bold);
  }
  return font;
}

/// A hovered tab gains contrast without reading as the current page.
QColor tabText(const QStyleOptionTab &tab) {
  if (!(tab.state & QStyle::State_Enabled))
    return chrome("DisabledText");
  if (tab.state & QStyle::State_Selected)
    return chrome(tab.state & QStyle::State_Active ? "TabActiveText"
                                                   : "TabUnfocusedText");
  return chrome(tab.state & QStyle::State_MouseOver ? "TabHoverText"
                                                    : "TabInactiveText");
}

bool verticalTab(const QStyleOptionTab &tab) {
  return tab.shape == QTabBar::RoundedEast ||
         tab.shape == QTabBar::RoundedWest ||
         tab.shape == QTabBar::TriangularEast ||
         tab.shape == QTabBar::TriangularWest;
}

/// Where the widget on a tab's leading or trailing side stands, its close
/// button for one: centered across the tab and kWorkbenchStyleTabButtonInset
/// in from the tab's end.  A west tab reads upwards and an east tab
/// downwards, so the leading side is the bottom of the one and the top of the
/// other.
QRect tabButton(const QStyleOptionTab &tab, bool leading) {
  const int inset = ::neverd::limits::gui_config::kWorkbenchStyleTabButtonInset;
  const QSize size = leading ? tab.leftButtonSize : tab.rightButtonSize;
  const QRect &rect = tab.rect;
  if (verticalTab(tab)) {
    const bool west = tab.shape == QTabBar::RoundedWest ||
                      tab.shape == QTabBar::TriangularWest;
    return QRect(rect.x() + (rect.width() - size.width()) / 2,
                 west == leading ? rect.bottom() + 1 - inset - size.height()
                                 : rect.y() + inset,
                 size.width(), size.height());
  }
  const QRect button(leading ? rect.x() + inset
                             : rect.right() - size.width() - inset,
                     rect.y() + qCeil((rect.height() - size.height()) / 2.0),
                     size.width(), size.height());
  return QStyle::visualRect(tab.direction, rect, button);
}

/// Keeps a spin box's text the field's inset away from the box's edge on the
/// side its buttons leave free, and from the buttons on the other.  The
/// style sheet places the editor: Qt 6.12.0 starts it at the box's own edge,
/// without the rule's border and padding, later releases start it inside
/// them, and right to left the free side has only the border.  The editor's
/// text margin makes up whatever room is missing.
void insetSpinBoxText(QLineEdit &editor, const QAbstractSpinBox &box) {
  const int inset = ::neverd::limits::gui_config::kWorkbenchStyleFieldTextInset;
  const QRect field = editor.geometry();
  const bool mirrored = box.layoutDirection() == Qt::RightToLeft;
  const int room = mirrored ? box.width() - 1 - field.right() : field.left();
  const int freeSide = std::max(0, inset - room);
  const int buttonSide =
      box.buttonSymbols() == QAbstractSpinBox::NoButtons
          ? std::max(0, inset - (mirrored ? field.left()
                                          : box.width() - 1 - field.right()))
          : inset;
  const QMargins margins = mirrored ? QMargins(buttonSide, 0, freeSide, 0)
                                    : QMargins(freeSide, 0, buttonSide, 0);
  if (editor.textMargins() != margins)
    editor.setTextMargins(margins);
}

/// Fusion puts a button's icon and caption closer together than a dialog
/// heading. Keep the themed artwork square, reserving the rest of the slot
/// for the gap. Do not pad the translated text or change its mnemonic.
class ResetGlyph final : public QIconEngine {
public:
  explicit ResetGlyph(const QPushButton &button)
      : glyph_(button.icon()), direction_(button.layoutDirection()) {}
  QIconEngine *clone() const override { return new ResetGlyph(*this); }

  QPixmap pixmap(const QSize &size, QIcon::Mode mode,
                 QIcon::State state) override {
    QPixmap result(size);
    result.fill(Qt::transparent);
    QPainter painter(&result);
    paint(&painter, result.rect(), mode, state);
    return result;
  }

  void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode,
             QIcon::State state) override {
    QRect square = rect;
    square.setWidth(rect.height());
    glyph_.paint(painter, QStyle::visualRect(direction_, rect, square),
                 Qt::AlignCenter, mode, state);
  }

private:
  QIcon glyph_;
  Qt::LayoutDirection direction_;
};

/// A single button moves intact. A button box expands at the leading edge
/// only: the standard box still owns the order, focus and trailing actions.
class LeadingCommandRow final : public QWidgetItem {
public:
  LeadingCommandRow(QWidget &row, QPushButton &first) : QWidgetItem(&row) {
    first.ensurePolished();
    QStyleOptionButton option;
    option.initFrom(&first);
    const auto contents = first.style()->subElementRect(
        QStyle::SE_PushButtonContents, &option, &first);
    const int inset = contents.left();
    margins_ = QMargins(inset, 0, &row == &first ? -inset : 0, 0);
  }

  void setGeometry(const QRect &bounds) override {
    // In high contrast the permanent outline, rather than the caption,
    // is the first visible edge. Hover and focus must never move a button.
    if (Theme::instance().highContrast())
      return QWidgetItem::setGeometry(bounds);
    QWidgetItem::setGeometry(QStyle::visualRect(
        widget()->layoutDirection(), bounds, bounds.marginsAdded(margins_)));
  }

private:
  QMargins margins_;
};

class FilterEdit final : public QLineEdit {
public:
  explicit FilterEdit(QWidget *parent) : QLineEdit(parent) {
    setProperty(SearchField, true);
    setClearButtonEnabled(true);
    reserveLens();
  }

protected:
  void changeEvent(QEvent *event) override {
    QLineEdit::changeEvent(event);
    if (event->type() == QEvent::LayoutDirectionChange)
      reserveLens();
  }

  void paintEvent(QPaintEvent *event) override {
    QLineEdit::paintEvent(event);
    constexpr int inset = ::neverd::limits::gui_config::kTitleBarCenterPadding;
    constexpr int lens = ::neverd::limits::gui_config::kTitleBarLensSize;
    QPainter painter(this);
    const bool active = hasFocus() && !Theme::instance().highContrast();
    const QColor ink = active ? chrome("IconSettings")
                              : palette().color(QPalette::PlaceholderText);
    paintSearchLens(painter, isRightToLeft() ? width() - inset - lens : inset,
                    height() / 2.0, ink);
  }

private:
  void reserveLens() {
    // Keep the hint and the query next to the lens even when their
    // script runs the other way. Clear fades out on the opposite edge.
    setAlignment(QStyle::visualAlignment(layoutDirection(),
                                         Qt::AlignLeading | Qt::AlignVCenter));
    // A leading QAction would intercept clicks meant for the editor.
    constexpr int room = ::neverd::limits::gui_config::kTitleBarLensSize +
                         ::neverd::limits::gui_config::kTitleBarLensGap;
    setTextMargins(isRightToLeft() ? 0 : room, 0, isRightToLeft() ? room : 0,
                   0);
  }
};
} // namespace

QRect iconButtonFaceRect(const QRect &target, int side) {
  const QSize size = QSize(side, side).boundedTo(target.size());
  // Round a half-pixel up, just like the title-bar glyph.
  return QRect(target.left() + (target.width() - size.width() + 1) / 2,
               target.top() + (target.height() - size.height() + 1) / 2,
               size.width(), size.height());
}

QSize keyHintSize(const QFontMetrics &metrics, const QString &keys) {
  namespace config = ::neverd::limits::gui_config;
  const int height = metrics.height() + 2 * config::kKeyHintVerticalInset;
  const int width = metrics.horizontalAdvance(keys) + 2 * config::kKeyHintInset;
  return {std::max(width, height), height};
}

void paintKeyHint(QPainter &painter, const QRect &bounds, const QString &keys,
                  const QColor &ink) {
  DeviceBox face{chrome("KeyHint"), chrome("KeyHintBorder")};
  face.radius = ::neverd::limits::gui_config::kWorkbenchStyleControlRadius;
  paintDeviceBox(painter, bounds, face);
  painter.setPen(ink);
  // Mirror the keycap, not its chord (e.g. Command before F).
  painter.drawText(bounds, Qt::AlignCenter | Qt::TextForceLeftToRight, keys);
}

QSize keyHintsSize(const QFontMetrics &metrics, const QStringList &labels) {
  QSize group(0, 0);
  for (const auto &label : labels) {
    const auto cap = keyHintSize(metrics, label);
    if (group.width())
      group.rwidth() += ::neverd::limits::gui_config::kKeyHintInset;
    group.rwidth() += cap.width();
    group.setHeight(cap.height());
  }
  return group;
}

void paintKeyHints(QPainter &painter, const QRect &bounds,
                   const QStringList &labels, Qt::LayoutDirection direction,
                   const QColor &ink) {
  // Mirror the sequence of alternatives, not the chord on each cap.
  const QFontMetrics metrics(painter.font());
  auto origin = bounds.topLeft();
  for (const auto &label : labels) {
    const QRect cap(origin, keyHintSize(metrics, label));
    paintKeyHint(painter, QStyle::visualRect(direction, bounds, cap), label,
                 ink);
    origin.rx() += cap.width() + ::neverd::limits::gui_config::kKeyHintInset;
  }
}

void paintSearchLens(QPainter &painter, qreal left, qreal middle,
                     const QColor &ink) {
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing);
  painter.setBrush(Qt::NoBrush);
  painter.setPen(QPen(ink, 1.2));
  const QRectF lens(left + 0.5, middle - 5.5, 8, 8);
  painter.drawEllipse(lens);
  painter.drawLine(
      QPointF(lens.right() - 1.2, lens.bottom() - 1.2),
      QPointF(left + ::neverd::limits::gui_config::kTitleBarLensSize - 0.5,
              middle + 5.5));
  painter.restore();
}

TableTextWidths::TableTextWidths(std::initializer_list<int> columns) {
  for (int index : columns)
    columns_.append(Column{index, 0});
}

void TableTextWidths::fit(QHeaderView &header, int viewportWidth) {
  if (columns_.isEmpty())
    return;
  int space = viewportWidth - header.length();
  for (const auto &[index, fitted] : columns_) {
    const auto width = header.sectionSize(index);
    if (header.isSectionHidden(index) || (fitted && width != fitted))
      return;
    space += width;
  }
  int left = static_cast<int>(columns_.size());
  for (auto &[index, fitted] : columns_) {
    fitted = std::max({header.sectionSizeHint(index),
                       header.defaultSectionSize(), space / left});
    header.resizeSection(index, fitted);
    space -= fitted;
    --left;
  }
}

void setStatusMessage(QLabel &label, QLabel &glyph, const QString &text) {
  // A shorter correction can inherit the previous message's extra height.
  // Measure the line with its actual fallback fonts (notably Arabic).
  label.setAlignment(Qt::AlignLeading | Qt::AlignTop);
  label.setText(text);
  glyph.setMinimumHeight(label.fontMetrics()
                             .boundingRect(QRect(), Qt::TextSingleLine, text)
                             .height());
}

void setStatusTone(QLabel &label, const QString &tone) {
  if (label.property("statusTone").toString() == tone)
    return;
  label.setProperty("statusTone", tone);
  if (label.testAttribute(Qt::WA_WState_Polished)) {
    label.style()->unpolish(&label);
    label.style()->polish(&label);
  }
  label.update();
}

QLineEdit *makeFilterEdit(QWidget *parent) { return new FilterEdit(parent); }

QToolButton *makeRowTool(QWidget *parent, const QIcon &symbol) {
  namespace config = ::neverd::limits::gui_config;
  constexpr int glyph = config::kRowToolGlyph;
  constexpr int target = config::kRowToolTarget;
  auto *tool = new QToolButton(parent);
  tool->setIconSize(QSize(glyph, glyph));
  tool->setMinimumSize(target, target);
  tool->setAutoRaise(true);
  tool->setFocusPolicy(Qt::StrongFocus);
  tool->setIcon(symbol);
  return tool;
}

void styleCommandButton(QPushButton &button, const QString &iconName) {
  const bool copy = iconName == QLatin1String("copy");
  if (copy)
    button.setProperty("copyCommand", true);
  styleCommandButton(button, copy ? rowIcon(iconName) : icon(iconName));
}

void styleCommandButton(QPushButton &button, const QIcon &symbol) {
  button.setIcon(symbol);
  button.setFlat(true);
}

QLayoutItem *leadingCommandItem(QPushButton &button) {
  button.setFlat(true);
  return new LeadingCommandRow(button, button);
}

QLayoutItem *resetCommandRow(QDialogButtonBox &box, QPushButton &reset) {
  const bool defaults =
      box.standardButton(&reset) == QDialogButtonBox::RestoreDefaults;
  styleCommandButton(reset, defaults ? QStringLiteral("refresh")
                                     : QStringLiteral("undo"));
  // Keep the primary accent on OK or Apply. Return still belongs to the
  // reset command itself when focused, not to the dialog behind it.
  reset.setAutoDefault(false);
  auto *activate = new QShortcut(&reset);
  activate->setKeys({Qt::Key_Return, Qt::Key_Enter});
  activate->setContext(Qt::WidgetShortcut);
  QObject::connect(activate, &QShortcut::activated, &reset,
                   &QPushButton::click);
  // The box can measure a standard button before it becomes flat.
  if (reset.testAttribute(Qt::WA_WState_Polished)) {
    reset.style()->unpolish(&reset);
    reset.style()->polish(&reset);
  }
  if (defaults) {
    namespace config = ::neverd::limits::gui_config;
    constexpr int side = config::kWorkbenchStyleSmallIconSize;
    constexpr int extra = config::kWorkbenchStyleDialogSpacing - 2;
    reset.setIconSize(QSize(side + extra, side));
    reset.setIcon(QIcon(new ResetGlyph(reset)));
  }
  return new LeadingCommandRow(box, reset);
}

WorkbenchStyle::WorkbenchStyle()
    : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion"))) {}

int WorkbenchStyle::pixelMetric(PixelMetric metric, const QStyleOption *option,
                                const QWidget *widget) const {
  switch (metric) {
  case PM_LayoutLeftMargin:
  case PM_LayoutTopMargin:
  case PM_LayoutRightMargin:
  case PM_LayoutBottomMargin:
    if (qobject_cast<const QDialog *>(widget))
      return ::neverd::limits::gui_config::kWorkbenchStyleDialogMargin;
    break;
  case PM_LayoutHorizontalSpacing:
  case PM_LayoutVerticalSpacing:
    if (qobject_cast<const QDialog *>(widget))
      return ::neverd::limits::gui_config::kWorkbenchStyleDialogSpacing;
    break;
  // Keep captions dominant. A flat command uses the smaller row glyph.
  case PM_ButtonIconSize:
    if (const auto *button = qobject_cast<const QPushButton *>(widget);
        button && !button->text().isEmpty()) {
      constexpr int side =
          ::neverd::limits::gui_config::kWorkbenchStyleSmallIconSize;
      return button->isFlat() ? side - 2 : side;
    }
    break;
  case PM_SmallIconSize:
    // Menus share the toolbar's logical grid. Fusion can otherwise scale
    // the icon a second time for the screen's logical DPI.
    if (qobject_cast<const QMenu *>(widget))
      return ::neverd::limits::gui_config::kWorkbenchStyleSmallIconSize;
    break;
  // Keep list rows and one-line prompts on the same grid as Functions.
  // A message box uses the standard glyph beside the text, not as artwork.
  case PM_MessageBoxIconSize:
  case PM_ListViewIconSize:
  case PM_ToolBarIconSize:
    return ::neverd::limits::gui_config::kWorkbenchStyleSmallIconSize;
  // A narrow window replaces the last commands with a menu. Reserve a
  // whole tool face so the extension is not clipped to a partial arrow.
  case PM_ToolBarExtensionExtent:
    return ::neverd::limits::gui_config::kIconButtonFaceSize;
  // Give the two scroll buttons separate hit areas. A dock can inherit
  // wider native buttons than the space Fusion reserves for the pair.
  case PM_TabBarScrollButtonWidth:
    return ::neverd::limits::gui_config::kIconButtonFaceSize;
  // A tab's padding is its room (CT_TabBarTab), and its label stays put when
  // it is selected.
  case PM_TabBarTabHSpace:
  case PM_TabBarTabVSpace:
  case PM_TabBarTabShiftHorizontal:
  case PM_TabBarTabShiftVertical:
  case PM_TabBar_ScrollButtonOverlap:
    return 0;
  default:
    break;
  }
  return QProxyStyle::pixelMetric(metric, option, widget);
}

QRect WorkbenchStyle::subElementRect(SubElement element,
                                     const QStyleOption *option,
                                     const QWidget *widget) const {
  // A tab's label fits inside its padding, measured on the tab where it rests
  // in the bar, as Qt elides it.
  if (const auto *tab = qstyleoption_cast<const QStyleOptionTab *>(option);
      tab && element == SE_TabBarTabText) {
    const auto *bar = qobject_cast<const QTabBar *>(widget);
    QStyleOptionTab label(*tab);
    label.rect = tabContents(
        bar && tab->tabIndex != -1 ? bar->tabRect(tab->tabIndex) : tab->rect);
    return QProxyStyle::subElementRect(element, &label, widget);
  }
  // Qt's common style placed a tab's buttons four pixels in from the tab's
  // ends whatever PM_TabBarTabHSpace said; from Qt 6.11 it takes the room
  // from that metric, none here, which set a close button against the tab's
  // edge.
  if (const auto *tab = qstyleoption_cast<const QStyleOptionTab *>(option);
      tab &&
      (element == SE_TabBarTabLeftButton || element == SE_TabBarTabRightButton))
    return tabButton(*tab, element == SE_TabBarTabLeftButton);
  return QProxyStyle::subElementRect(element, option, widget);
}

void WorkbenchStyle::drawPrimitive(PrimitiveElement element,
                                   const QStyleOption *option,
                                   QPainter *painter,
                                   const QWidget *widget) const {
  namespace config = ::neverd::limits::gui_config;
  // The style paints these boxes on device pixels, in the theme's colors,
  // where the style sheet's rules keep only their size: its native border
  // hands them to the style.
  if (option) {
    switch (element) {
    case PE_IndicatorTabTearLeft:
    case PE_IndicatorTabTearRight:
      // The enabled arrows already show which way to scroll. Fusion's
      // jagged cut would draw through the last visible letter of a tab.
      return;
    case PE_IndicatorCheckBox:
    case PE_IndicatorRadioButton:
    case PE_IndicatorItemViewItemCheck:
      paintIndicator(element, *option, *painter);
      return;
    case PE_FrameGroupBox: {
      // A flat box is a rule beside its title: it frames nothing, as a box
      // that shows its fields only while checked would around none of them.
      const auto *frame = qstyleoption_cast<const QStyleOptionFrame *>(option);
      const bool flat = frame && (frame->features & QStyleOptionFrame::Flat);
      // Untitled groups collect related controls without another outline.
      // A titled group still needs its frame, as does high contrast.
      if (!flat && widget && widget->property("untitled").toBool() &&
          !Theme::instance().highContrast()) {
        paintDeviceBox(*painter, option->rect,
                       DeviceBox{chrome("ChoiceField"),
                                 {},
                                 0,
                                 DeviceBox().edges,
                                 config::kIconButtonFaceRadius});
        return;
      }
      paintDeviceBox(
          *painter, option->rect,
          DeviceBox{QColor(), chrome("Border"), 1,
                    flat ? Qt::Edges(Qt::TopEdge) : DeviceBox().edges,
                    flat ? 0.0 : config::kWorkbenchStyleGroupBoxRadius});
      return;
    }
    case PE_PanelMenu:
    case PE_FrameMenu:
      // A menu fills first and frames last, over its items.
      if (qobject_cast<const QMenu *>(widget)) {
        paintDeviceBox(*painter, option->rect,
                       element == PE_PanelMenu
                           ? DeviceBox{chrome("Menu"), QColor()}
                           : DeviceBox{QColor(), chrome("MenuSeparator")});
        return;
      }
      break;
    case PE_PanelTipLabel: {
      DeviceBox tip;
      tip.fill = chrome("ToolTipBase");
      tip.radius = config::kIconButtonFaceRadius;
      if (Theme::instance().highContrast())
        tip.border = chrome("Border");
      else
        tip.borderWidth = 0;
      paintDeviceBox(*painter, option->rect, tip);
      return;
    }
    case PE_PanelStatusBar:
      paintDeviceBox(*painter, option->rect,
                     DeviceBox{chrome("StatusBar"), chrome("StatusBarBorder"),
                               1, Qt::TopEdge});
      return;
    case PE_IndicatorToolBarSeparator: {
      // A hairline across the bar, in the middle of the room the style sheet
      // gives it and short of the bar's edges.
      const QRect &room = option->rect;
      const int inset = config::kWorkbenchStyleToolBarSeparatorInset;
      const bool across = option->state & State_Horizontal;
      fillDeviceLine(
          *painter,
          across
              ? QRect(room.left() + (room.width() - 1) / 2, room.top() + inset,
                      1, room.height() - 2 * inset)
              : QRect(room.left() + inset, room.top() + (room.height() - 1) / 2,
                      room.width() - 2 * inset, 1),
          across ? Qt::Vertical : Qt::Horizontal, chrome("Separator"));
      return;
    }
    default:
      break;
    }
  }
  // Keyboard focus frames the control with a thin line of the focus color, as
  // Visual Studio Code draws its focus border, in place of Fusion's tinted box
  // behind the label. Fields draw their own focus border in fieldFace.
  // As in Fusion, focus that the pointer gave draws none.
  if (element == PE_FrameFocusRect && option) {
    if (!(option->state & State_KeyboardFocusChange))
      return;
    // toolButtonFace already outlines the painted face, not the hit area.
    if (const auto *tool = qobject_cast<const QToolButton *>(widget);
        tool && compactIconTool(*tool))
      return;
    // QTreeView can paint the entire row's outline with only a style object.
    const QObject *owner = widget ? widget : option->styleObject;
    if (!Theme::instance().highContrast() &&
        ((option->state & State_Item) ||
         qobject_cast<const QAbstractItemView *>(owner)))
      return;
    DevicePixels device(*painter);
    painter->setRenderHint(QPainter::Antialiasing);
    const qreal width = device.width(config::kWorkbenchStyleFocusFrameWidth);
    const auto *push = qobject_cast<const QPushButton *>(widget);
    const bool tool =
        qobject_cast<const QToolButton *>(widget) || (push && push->isFlat());
    QPen pen(chrome(tool ? "QuietFocus" : "Focus"));
    pen.setWidthF(width);
    painter->setPen(pen);
    painter->setBrush(Qt::NoBrush);
    const qreal inset = width / 2;
    const QRectF frame = QRectF(device.rect(focusFrame(*option, widget)))
                             .adjusted(inset, inset, -inset, -inset);
    const qreal radius = device.length(config::kWorkbenchStyleFocusFrameRadius);
    painter->drawRoundedRect(frame, radius, radius);
    // A push button keeps a line of the surface it stands on between the
    // frame and its face, as Visual Studio Code sets its focus border off a
    // button, so the frame shows on a primary button's accent too.
    if (push) {
      const qreal gap = device.width(config::kWorkbenchStyleFocusFrameGap);
      pen.setColor(surfaceBehind(widget));
      painter->setPen(pen);
      painter->drawRoundedRect(frame.adjusted(gap, gap, -gap, -gap),
                               std::max<qreal>(0, radius - gap),
                               std::max<qreal>(0, radius - gap));
    }
    return;
  }
  QProxyStyle::drawPrimitive(element, option, painter, widget);
}

void WorkbenchStyle::drawControl(ControlElement element,
                                 const QStyleOption *option, QPainter *painter,
                                 const QWidget *widget) const {
  namespace config = ::neverd::limits::gui_config;
  // The selected tab joins its page. Its title shows which pane is active;
  // the keyboard focus frame around the tab itself remains independent.
  if (const auto *tab = qstyleoption_cast<const QStyleOptionTab *>(option)) {
    if (element == CE_TabBarTabShape) {
      const bool selected = tab->state & State_Selected;
      const bool hover =
          (tab->state & State_Enabled) && (tab->state & State_MouseOver);
      paintDeviceBox(*painter, tab->rect,
                     DeviceBox{chrome(selected ? "TabActive"
                                      : hover  ? "TabHover"
                                               : "TabBar"),
                               chrome("TabSeparator"), 1, Qt::RightEdge});
      if (selected && (Theme::instance().highContrast() || verticalTab(*tab)))
        paintDeviceBox(
            *painter, tab->rect,
            DeviceBox{QColor(), chrome("TabActiveBorder"), 1, Qt::TopEdge});
      else if (!selected && hover && Theme::instance().highContrast())
        // Same paper and ink in high contrast. Leave the top edge for
        // selection and the inset focus frame for keyboard navigation.
        paintDeviceBox(
            *painter, tab->rect,
            DeviceBox{QColor(), chrome("TabSeparator"), 1, Qt::BottomEdge});
      return;
    }
    if (element == CE_TabBarTabLabel) {
      QStyleOptionTab label(*tab);
      label.rect = tabContents(tab->rect);
      label.palette.setColor(widget ? widget->foregroundRole()
                                    : QPalette::WindowText,
                             tabText(*tab));
      // Qt's own label code would frame focus with the base style's frame.
      label.state &= ~State_HasFocus;
      painter->save();
      if (tab->state.testFlags(State_Enabled | State_Selected | State_Active) &&
          !verticalTab(*tab)) {
        painter->setFont(activeTabFont(painter->font()));
        label.fontMetrics = painter->fontMetrics();
        // A squeezed bar may have elided the title in the regular face.
        // Fit the emphasized glyphs in the same slot, away from the cross.
        if (const auto *bar = qobject_cast<const QTabBar *>(widget);
            bar && bar->elideMode() != Qt::ElideNone) {
          const int width = subElementRect(SE_TabBarTabText, tab, bar).width();
          label.text = label.fontMetrics.elidedText(
              label.text, bar->elideMode(), width, Qt::TextShowMnemonic);
        }
      }
      QProxyStyle::drawControl(element, &label, painter, widget);
      painter->restore();
      if (tab->state & State_HasFocus) {
        QStyleOptionFocusRect focus;
        focus.QStyleOption::operator=(label);
        focus.rect = label.rect;
        proxy()->drawPrimitive(PE_FrameFocusRect, &focus, painter, widget);
      }
      return;
    }
  }
  // Paint the current item with its selection or hover fill. High-contrast
  // themes also draw the keyboard focus outline.
  if (const auto *item =
          qstyleoption_cast<const QStyleOptionViewItem *>(option);
      item && element == CE_ItemViewItem && (item->state & State_HasFocus)) {
    const bool highContrast = Theme::instance().highContrast();
    QStyleOptionViewItem plain(*item);
    plain.state &= ~State_HasFocus;
    if (!highContrast && !(plain.state & State_Selected))
      plain.state |= State_MouseOver;
    QProxyStyle::drawControl(element, &plain, painter, widget);
    QStyleOptionFocusRect focus;
    focus.QStyleOption::operator=(*item);
    focus.rect = subElementRect(SE_ItemViewItemFocusRect, item, widget);
    focus.state |= State_KeyboardFocusChange | State_Item;
    focus.backgroundColor = item->palette.color(
        item->state & State_Enabled ? QPalette::Normal : QPalette::Disabled,
        item->state & State_Selected ? QPalette::Highlight : QPalette::Window);
    drawPrimitive(PE_FrameFocusRect, &focus, painter, widget);
    return;
  }
  // The select-all corner paints CE_HeaderSection too, but belongs to a
  // button, not a QHeaderView. Continue the header across both axes.
  if (element == CE_HeaderSection && option) {
    const auto end =
        option->direction == Qt::RightToLeft ? Qt::LeftEdge : Qt::RightEdge;
    const auto *header = qobject_cast<const QHeaderView *>(widget);
    const bool column = header && header->orientation() == Qt::Horizontal;
    const bool clickable = column && header->sectionsClickable() &&
                           (option->state & State_Enabled);
    const bool pressed = clickable && (option->state & State_Sunken);
    const bool hover = clickable && (option->state & State_MouseOver);
    const auto fill = chrome(pressed ? "HeaderPressed"
                             : hover ? "HeaderHover"
                                     : "HeaderBackground");
    if (!column || Theme::instance().highContrast()) {
      DeviceBox box{fill, chrome("Border"), 1, end | Qt::BottomEdge};
      if (hover || pressed)
        box = DeviceBox{fill, chrome("Focus")};
      paintDeviceBox(*painter, option->rect, box);
      return;
    }
    // A short divider marks the resize grip, without boxing in every label.
    const auto bounds = option->rect;
    const auto border = chrome("Border");
    paintDeviceBox(*painter, bounds,
                   DeviceBox{fill, border, 1, Qt::BottomEdge});
    const int inset = bounds.height() / 4;
    const int x = end == Qt::LeftEdge ? bounds.left() : bounds.right();
    fillDeviceLine(
        *painter,
        QRect(x, bounds.top() + inset, 1, bounds.height() - 2 * inset),
        Qt::Vertical, border);
    return;
  }
  // A sorted heading's title shares its section with the chevron of the sort.
  // The style sheet draws the chevron in the section's end and lays the title
  // out over the whole padded section, so a title that ended there ran into
  // the chevron.  The title leaves its room, as Qt's common style leaves it,
  // at the end the chevron stands at in either direction.
  if (element == CE_HeaderLabel && qobject_cast<const QHeaderView *>(widget)) {
    const auto *heading = qstyleoption_cast<const QStyleOptionHeader *>(option);
    if (heading && heading->orientation == Qt::Horizontal &&
        heading->sortIndicator != QStyleOptionHeader::None) {
      const auto drawBesideChevron = [&](auto title) {
        if (title.state & State_Enabled)
          title.palette.setColor(QPalette::ButtonText,
                                 chrome("HeaderSortedText"));
        const int room = config::kWorkbenchStyleHeaderChevronRoom;
        if (title.direction == Qt::RightToLeft)
          title.rect.adjust(room, 0, 0, 0);
        else
          title.rect.adjust(0, 0, -room, 0);
        QProxyStyle::drawControl(element, &title, painter, widget);
      };
      // The second version of the option carries how the title elides.
      if (const auto *v2 =
              qstyleoption_cast<const QStyleOptionHeaderV2 *>(heading))
        drawBesideChevron(*v2);
      else
        drawBesideChevron(*heading);
      return;
    }
  }
  // A splitter's handle is a hairline along the middle of its room, under
  // the bar a dock's separator shows while the pointer is over it or drags
  // it.  A handle wider than the hairline is a gutter between two panes whose
  // controls would otherwise touch the line.  Filled whole, such a handle was
  // a band of the fields' own gray that the fields beside it ran into.  A
  // handle paints itself on behalf of its splitter.
  if (element == CE_Splitter && option &&
      (qobject_cast<const QSplitter *>(widget) ||
       qobject_cast<const QSplitterHandle *>(widget))) {
    const QRect &room = option->rect;
    const int line = config::kDockingSeparatorLineWidth;
    // Panes side by side have an upright handle between them.
    const bool upright = option->state & State_Horizontal;
    paintDeviceSeparator(
        *painter,
        upright ? QRect(room.left() + (room.width() - line) / 2, room.top(),
                        line, room.height())
                : QRect(room.left(), room.top() + (room.height() - line) / 2,
                        room.width(), line),
        upright ? Qt::Vertical : Qt::Horizontal, chrome("DockSeparator"),
        config::kDockingSeparatorHighlightWidth,
        option->state & (State_MouseOver | State_Sunken) ? chrome("ResizeTrack")
                                                         : QColor());
    return;
  }
  // The style paints a menu's items, so a shortcut can read quieter than its
  // command, as in Visual Studio Code; a style sheet paints both with one
  // pen. The icon identifies the command; the mark at the other end
  // reports its state.
  const auto *item = qstyleoption_cast<const QStyleOptionMenuItem *>(option);
  if (element == CE_MenuItem && item && qobject_cast<const QMenu *>(widget) &&
      item->menuItemType == QStyleOptionMenuItem::Separator) {
    const int inset = config::kWorkbenchStyleMenuSeparatorInset;
    const int margin = config::kWorkbenchStyleMenuSeparatorMargin;
    fillDeviceLine(*painter,
                   item->rect.adjusted(inset, margin, -inset, -margin),
                   Qt::Horizontal, chrome("MenuSeparator"));
    return;
  }
  if (element != CE_MenuItem || !item || !qobject_cast<const QMenu *>(widget) ||
      (item->menuItemType != QStyleOptionMenuItem::Normal &&
       item->menuItemType != QStyleOptionMenuItem::DefaultItem &&
       item->menuItemType != QStyleOptionMenuItem::SubMenu)) {
    QProxyStyle::drawControl(element, option, painter, widget);
    return;
  }
  const Theme &theme = Theme::instance();
  const Qt::LayoutDirection direction = item->direction;
  const QRect rect = item->rect;
  const bool enabled = item->state & State_Enabled;
  const bool selected = item->state & State_Selected;
  painter->save();
  painter->setFont(item->font);
  if (selected) {
    DevicePixels device(*painter);
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(Qt::NoPen);
    painter->setBrush(theme.chrome(QStringLiteral("MenuSelection")));
    const qreal radius = device.length(config::kWorkbenchStyleMenuItemRadius);
    painter->drawRoundedRect(QRectF(device.rect(rect)), radius, radius);
    // A high contrast theme outlines the item it does not fill.
    if (const QColor outline =
            theme.chrome(QStringLiteral("MenuSelectionBorder"));
        outline.alpha() > 0) {
      const qreal width = device.width(1);
      painter->setPen(QPen(outline, width));
      painter->setBrush(Qt::NoBrush);
      painter->drawRoundedRect(device.outline(rect, 1), radius - width / 2,
                               radius - width / 2);
    }
  }
  const QIcon::Mode mode = enabled ? QIcon::Normal : QIcon::Disabled;
  if (!item->icon.isNull()) {
    const int size = pixelMetric(PM_SmallIconSize, item, widget);
    const QRect box = leadingSquare(direction, rect, size,
                                    config::kWorkbenchStyleMenuIconInset);
    const QPixmap pixmap = item->icon.pixmap(
        QSize(size, size), painter->device()->devicePixelRatio(), mode);
    QRect place(QPoint(), pixmap.deviceIndependentSize().toSize());
    place.moveCenter(box.center());
    painter->drawPixmap(place.topLeft(), pixmap);
  }
  const QRect contents =
      rect.adjusted(config::kWorkbenchStyleMenuItemPaddingLeft,
                    config::kWorkbenchStyleMenuItemPaddingVertical,
                    -menuTrailingPadding(*item),
                    -config::kWorkbenchStyleMenuItemPaddingVertical);
  QRect text = contents;
  text.setLeft(text.left() + item->maxIconWidth);
  text.setWidth(text.width() - item->reservedShortcutWidth);
  // Keep the gap between columns even when the label and shortcut are
  // Latin text in a right-to-left menu.
  const int flags =
      visualAlignment(direction, Qt::AlignLeft | Qt::AlignVCenter) |
      Qt::TextDontClip | Qt::TextSingleLine;
  painter->setPen(theme.chrome(!enabled   ? QStringLiteral("DisabledText")
                               : selected ? QStringLiteral("MenuSelectionText")
                                          : QStringLiteral("MenuText")));
  QStringView label(item->text);
  // Quieter until the item is highlighted; a disabled item's shortcut is
  // already the disabled color.
  const qreal secondary =
      enabled && !selected ? config::kWorkbenchStyleMenuSecondaryOpacity : 1.0;
  if (const qsizetype tab = label.indexOf(u'\t'); tab >= 0) {
    const QRect shortcut(text.topRight(),
                         QPoint(contents.right(), text.bottom()));
    painter->setOpacity(secondary);
    painter->drawText(visualRect(direction, rect, shortcut), flags,
                      label.mid(tab + 1).toString());
    painter->setOpacity(1.0);
    label = label.left(tab);
  }
  const bool keys = styleHint(SH_UnderlineShortcut, item, widget);
  painter->drawText(visualRect(direction, rect, text),
                    keys ? flags | Qt::TextShowMnemonic : flags,
                    keys ? label.toString()
                         : withoutMnemonic(label.toString()));
  if (item->checkType != QStyleOptionMenuItem::NotCheckable && item->checked) {
    const QRect slot(contents.right() + 1, rect.top(),
                     config::kWorkbenchStyleMenuItemPaddingRight,
                     rect.height());
    const int size = config::kWorkbenchStyleMenuCheckSize;
    const QRect mark =
        alignedRect(direction, Qt::AlignCenter, QSize(size, size),
                    visualRect(direction, rect, slot));
    chromeGlyph("menu_check").paint(painter, mark, Qt::AlignCenter, mode);
  }
  if (item->menuItemType == QStyleOptionMenuItem::SubMenu) {
    const int size = config::kWorkbenchStyleMenuArrowSize;
    const QRect arrow = alignedRect(
        direction, Qt::AlignRight | Qt::AlignVCenter, QSize(size, size), rect);
    painter->setOpacity(secondary);
    chromeGlyph(direction == Qt::LeftToRight ? "chevron_right" : "chevron_left")
        .paint(painter, arrow, Qt::AlignCenter, mode);
  }
  painter->restore();
}

QSize WorkbenchStyle::sizeFromContents(ContentsType type,
                                       const QStyleOption *option,
                                       const QSize &contents,
                                       const QWidget *widget) const {
  namespace config = ::neverd::limits::gui_config;
  // Reserve the edges in tabContents and leave room for the icon as
  // Qt's common style does.
  if (const auto *tab = qstyleoption_cast<const QStyleOptionTab *>(option);
      tab && type == CT_TabBarTab) {
    QSize size = contents;
    if (!tab->icon.isNull())
      (verticalTab(*tab) ? size.rheight() : size.rwidth()) +=
          config::kWorkbenchStyleTabIconRoom;
    // Reserve the wider title on every page. Selecting a tab or moving
    // between panes must not move its neighbors or the close target.
    if (widget && !verticalTab(*tab) && !tab->text.isEmpty()) {
      const QFontMetrics active(activeTabFont(widget->font()), widget);
      const auto title = [&](const QFontMetrics &font) {
        return font.size(Qt::TextShowMnemonic, tab->text).width();
      };
      size.rwidth() += std::max(0, title(active) - title(tab->fontMetrics));
    }
    const QMargins &padding = config::kWorkbenchStyleTabPadding;
    return size + QSize(padding.left() + padding.right() + 1,
                        padding.top() + padding.bottom() + 1);
  }
  const auto *item = qstyleoption_cast<const QStyleOptionMenuItem *>(option);
  if (type != CT_MenuItem || !item || !qobject_cast<const QMenu *>(widget))
    return QProxyStyle::sizeFromContents(type, option, contents, widget);
  if (item->menuItemType == QStyleOptionMenuItem::Separator)
    return QSize(contents.width(),
                 1 + 2 * config::kWorkbenchStyleMenuSeparatorMargin);
  // The leading column belongs to icons only, even on checkable menus.
  QSize size = contents;
  if (item->text.contains(u'\t'))
    size.rwidth() += config::kWorkbenchStyleMenuShortcutGap;
  if (!item->icon.isNull()) {
    const int small = pixelMetric(PM_SmallIconSize, nullptr, widget);
    size.rwidth() +=
        std::max(item->maxIconWidth,
                 item->icon.actualSize(QSize(small, small)).width()) +
        config::kWorkbenchStyleMenuColumnGap;
  } else {
    size.rwidth() += item->maxIconWidth;
  }
  return size + QSize(config::kWorkbenchStyleMenuItemPaddingLeft +
                          menuTrailingPadding(*item),
                      2 * config::kWorkbenchStyleMenuItemPaddingVertical);
}

int WorkbenchStyle::styleHint(StyleHint hint, const QStyleOption *option,
                              const QWidget *widget,
                              QStyleHintReturn *returnData) const {
  switch (hint) {
  case SH_UnderlineShortcut:
    return cues_;
  // A combo box's list highlights the item under the pointer, as a menu does.
  case SH_ComboBox_ListMouseTracking:
    return true;
  case SH_Menu_Scrollable:
    // Fusion otherwise wraps tall menus into columns. Keep one column with
    // Qt's scroll arrows, wheel handling and keyboard navigation on all hosts.
    return true;
  case SH_DialogButtonLayout:
    return QDialogButtonBox::GnomeLayout; // Cancel, then the primary action.
  case SH_DialogButtonBox_ButtonsHaveIcons:
  case SH_ComboBox_UseNativePopup:
  case SH_MessageBox_CenterButtons:
    return false;
  case SH_ToolButtonStyle:
    return Qt::ToolButtonIconOnly;
  case SH_Widget_Animation_Duration:
    // KDDockWidgets disables tab animations: Qt can otherwise paint a tab
    // after it was removed during a drag. Dock tabs inherit this style.
    if (qobject_cast<const QTabBar *>(widget))
      return 0;
    return QProxyStyle::styleHint(hint, option, widget, returnData);
  default:
    return QProxyStyle::styleHint(hint, option, widget, returnData);
  }
}

QIcon WorkbenchStyle::standardIcon(StandardPixmap pixmap, const QStyleOption *,
                                   const QWidget *widget) const {
  switch (pixmap) {
  // A file dialog's tool buttons and the places it lists.
  case SP_ArrowBack:
  case SP_ArrowLeft:
  case SP_FileDialogBack:
    return icon(QStringLiteral("back"));
  case SP_ArrowForward:
  case SP_ArrowRight:
  case SP_CommandLink:
    return icon(QStringLiteral("forward"));
  case SP_FileDialogToParent:
  case SP_ArrowUp:
    return icon(QStringLiteral("up"));
  case SP_FileDialogNewFolder:
    return icon(QStringLiteral("folder_new"));
  case SP_FileDialogListView:
  case SP_FileDialogContentsView:
    return icon(QStringLiteral("view_list"));
  case SP_FileDialogDetailedView:
  case SP_FileDialogInfoView:
    return icon(QStringLiteral("view_details"));
  case SP_DirIcon:
  case SP_DirClosedIcon:
  case SP_DirLinkIcon:
    return rowIcon(QStringLiteral("folder"));
  case SP_DirHomeIcon:
    return rowIcon(QStringLiteral("place_home"));
  case SP_DirOpenIcon:
  case SP_DirLinkOpenIcon:
    return rowIcon(QStringLiteral("open"));
  case SP_DialogOpenButton:
    return icon(QStringLiteral("open"));
  case SP_FileIcon:
  case SP_FileLinkIcon:
    return icon(QStringLiteral("file"));
  case SP_ComputerIcon:
    return icon(QStringLiteral("computer"));
  case SP_DesktopIcon:
    return rowIcon(QStringLiteral("computer"));
  case SP_DriveHDIcon:
  case SP_DriveFDIcon:
  case SP_DriveCDIcon:
  case SP_DriveDVDIcon:
  case SP_DriveNetIcon:
    return icon(QStringLiteral("drive"));
  case SP_MessageBoxInformation:
    return icon(QStringLiteral("message_information"));
  case SP_MessageBoxWarning:
    return icon(QStringLiteral("message_warning"));
  case SP_MessageBoxCritical:
    return icon(QStringLiteral("message_critical"));
  case SP_MessageBoxQuestion:
  case SP_DialogHelpButton:
  case SP_TitleBarContextHelpButton:
    return icon(QStringLiteral("help"));
  case SP_LineEditClearButton:
    // A filter clears the query, not the window or the underlying rows.
    return widget && widget->property(SearchField).toBool()
               ? rowIcon(QStringLiteral("output_clear"))
               : icon(QStringLiteral("close_small"));
  case SP_TitleBarCloseButton:
  case SP_DockWidgetCloseButton:
  case SP_DialogCloseButton:
  case SP_DialogCancelButton:
  case SP_DialogNoButton:
  case SP_DialogNoToAllButton:
  case SP_TabCloseButton:
    return icon(QStringLiteral("close_small"));
  case SP_TitleBarMinButton:
    return icon(QStringLiteral("check_partial"));
  case SP_TitleBarMaxButton:
    return icon(QStringLiteral("maximize"));
  case SP_TitleBarNormalButton:
    return icon(QStringLiteral("restore"));
  case SP_TitleBarShadeButton:
    return icon(QStringLiteral("up"));
  case SP_TitleBarUnshadeButton:
  case SP_ArrowDown:
    return icon(QStringLiteral("down"));
  case SP_TitleBarMenuButton:
    return icon(QStringLiteral("app"));
  case SP_ToolBarHorizontalExtensionButton:
  case SP_ToolBarVerticalExtensionButton:
    return icon(QStringLiteral("overflow"));
  case SP_FileDialogStart:
    return icon(QStringLiteral("back"));
  case SP_FileDialogEnd:
    return icon(QStringLiteral("forward"));
  case SP_DialogOkButton:
  case SP_DialogApplyButton:
  case SP_DialogYesButton:
  case SP_DialogYesToAllButton:
    return icon(QStringLiteral("check"));
  case SP_DialogSaveButton:
  case SP_DialogSaveAllButton:
    return icon(QStringLiteral("save"));
  case SP_TrashIcon:
  case SP_DialogDiscardButton:
    return icon(QStringLiteral("local_types_delete"));
  case SP_DialogResetButton:
  case SP_RestoreDefaultsButton:
    return icon(QStringLiteral("undo"));
  case SP_DialogRetryButton:
  case SP_BrowserReload:
    return icon(QStringLiteral("refresh"));
  case SP_DialogAbortButton:
  case SP_BrowserStop:
    return icon(QStringLiteral("cancel"));
  case SP_DialogIgnoreButton:
    return icon(QStringLiteral("forward"));
  case SP_VistaShield:
    return icon(QStringLiteral("lock"));
  default:
    // Unused media/custom identifiers have no workbench glyph. Never ask
    // the desktop icon theme to supply a different visual language.
    return {};
  }
}

QPixmap WorkbenchStyle::standardPixmap(StandardPixmap pixmap,
                                       const QStyleOption *option,
                                       const QWidget *widget) const {
  const int size = ::neverd::limits::gui_config::kWorkbenchStyleSmallIconSize;
  return standardIcon(pixmap, option, widget)
      .pixmap(QSize(size, size), widget ? widget->devicePixelRatioF() : 1.0);
}

void WorkbenchStyle::polish(QWidget *widget) {
  QProxyStyle::polish(widget);
  // A button or a check box lights under the pointer only over the part that
  // takes a click, which Qt tracks only while the mouse is tracked; the style
  // sheet's hover rules, which these boxes no longer have, turned it on.
  if (qobject_cast<QPushButton *>(widget) ||
      qobject_cast<QCheckBox *>(widget) ||
      qobject_cast<QRadioButton *>(widget) ||
      qobject_cast<QGroupBox *>(widget)) {
    widget->setAttribute(Qt::WA_Hover);
    widget->setMouseTracking(true);
  }
  // A button box's minimum counts the style sheet's floor for each
  // button, not its translated caption. Keep the row's natural width,
  // including when Qt changes Show Details to Hide Details.
  if (auto *buttons = qobject_cast<QDialogButtonBox *>(widget);
      buttons && buttons->orientation() == Qt::Horizontal &&
      buttons->sizePolicy().horizontalPolicy() == QSizePolicy::Expanding) {
    auto policy = buttons->sizePolicy();
    policy.setHorizontalPolicy(QSizePolicy::MinimumExpanding);
    buttons->setSizePolicy(policy);
  }
  if (auto *menus = qobject_cast<QMenuBar *>(widget))
    menus->setNativeMenuBar(false);
  if (widget->isWindow() && (widget->windowType() == Qt::Popup ||
                             widget->windowType() == Qt::ToolTip))
    widget->setWindowFlag(Qt::NoDropShadowWindowHint);
  if (widget->isWindow() && widget->windowType() == Qt::ToolTip)
    widget->setAttribute(Qt::WA_TranslucentBackground);
  // Let the field edge repaint on enter and leave without tracking moves.
  if (qobject_cast<QLineEdit *>(widget) ||
      qobject_cast<QAbstractSpinBox *>(widget))
    widget->setAttribute(Qt::WA_Hover);
  // The combo box's own delegates draw items themselves; a styled delegate
  // draws them as the style sheet's item rules say, like a menu's.
  if (auto *combo = qobject_cast<QComboBox *>(widget)) {
    combo->setAttribute(Qt::WA_Hover);
    // Leave the closed location field to the path. Keep icons in the
    // popup, where they help distinguish locations just as in the sidebar.
    if (combo->objectName() == QLatin1String(FileDialogLocation) &&
        qobject_cast<QFileDialog *>(combo->window())) {
      constexpr int side =
          ::neverd::limits::gui_config::kWorkbenchStyleSmallIconSize;
      combo->setIconSize(QSize(0, 0));
      combo->view()->setIconSize(QSize(side, side));
    }
    if (!qobject_cast<QStyledItemDelegate *>(combo->itemDelegate()))
      combo->setItemDelegate(new QStyledItemDelegate(combo));
  }
  // A heading too long for its column ends in an ellipsis; Qt's header
  // otherwise centers it and cuts off both of its ends.  A column across a
  // table starts as wide as its heading, in every language.
  if (auto *header = qobject_cast<QHeaderView *>(widget)) {
    header->setTextElideMode(Qt::ElideRight);
    if (header->orientation() == Qt::Horizontal) {
      // QHeaderView tracks the hovered section on the header itself, not
      // just its viewport. Clickability still decides whether to paint it.
      header->setAttribute(Qt::WA_Hover);
      // A heading starts where its column's text does and keeps its weight.
      // Qt centers a table's headings and draws them bold while a cell of
      // their column is selected, where a tree's stay left and plain, so one
      // window's lists read two ways.  A model that aligns a heading itself
      // still does.
      header->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
      header->setHighlightSections(false);
      if (!header->property(FittedHeadings).toBool()) {
        header->setProperty(FittedHeadings, true);
        new HeadingFitter(header);
      }
    }
  }
  // Qt's own file dialog lists folders and files with the icon theme's
  // icons unless it is given others.
  if (auto *files = qobject_cast<QFileDialog *>(widget);
      files && files->iconProvider() != fileIcons())
    files->setIconProvider(fileIcons());
  // Its places pane draws them at 24 pixels, where icons drawn on the 16
  // pixel grid blur; at 16 they are as sharp as in the file list.
  if (auto *places = qobject_cast<QAbstractItemView *>(widget);
      places && places->objectName() == QLatin1String(FileDialogPlaces) &&
      qobject_cast<QFileDialog *>(places->window()))
    places->setIconSize(
        QSize(::neverd::limits::gui_config::kWorkbenchStyleSmallIconSize,
              ::neverd::limits::gui_config::kWorkbenchStyleSmallIconSize));
}

void WorkbenchStyle::polish(QApplication *application) {
  QProxyStyle::polish(application);
  application->installEventFilter(this);
}

void WorkbenchStyle::unpolish(QApplication *application) {
  application->removeEventFilter(this);
  QProxyStyle::unpolish(application);
}

bool WorkbenchStyle::eventFilter(QObject *watched, QEvent *event) {
  switch (event->type()) {
  case QEvent::FocusIn: {
    const auto reason = static_cast<QFocusEvent *>(event)->reason();
    if (reason != Qt::PopupFocusReason &&
        reason != Qt::ActiveWindowFocusReason && watched->isWidgetType() &&
        isField(*static_cast<QWidget *>(watched)))
      watched->setProperty(KeyboardEntry,
                           reason == Qt::TabFocusReason ||
                               reason == Qt::BacktabFocusReason ||
                               reason == Qt::ShortcutFocusReason);
    break;
  }
  case QEvent::KeyPress:
  case QEvent::MouseButtonPress:
  case QEvent::MouseMove:
    if (event->type() == QEvent::KeyPress) {
      const int key = static_cast<QKeyEvent *>(event)->key();
      if (key == Qt::Key_Alt) {
        heldByMenu_ = false;
        setKeyboardCues(true);
        break;
      }
      // Home, End, arrows and paging resume keyboard navigation.
      if (key >= Qt::Key_Home && key <= Qt::Key_PageDown)
        fieldInput(watched, true);
    } else if (event->type() == QEvent::MouseButtonPress) {
      fieldInput(watched, false);
    }
    // The release of an Alt that the window manager took never arrives.
    if (cues_ && !heldByMenu_ &&
        !(static_cast<QInputEvent *>(event)->modifiers() & Qt::AltModifier))
      setKeyboardCues(false);
    break;
  case QEvent::KeyRelease:
    if (static_cast<QKeyEvent *>(event)->key() == Qt::Key_Alt) {
      heldByMenu_ = QApplication::activePopupWidget() != nullptr;
      if (!heldByMenu_)
        setKeyboardCues(false);
    }
    break;
  case QEvent::Hide:
    // A native window can disappear under a caption click without ever
    // sending Leave. Do not carry that hover into its next presentation.
    if (watched->isWidgetType()) {
      auto *widget = static_cast<QWidget *>(watched);
      if (widget->underMouse() && widget->property("windowControl").toBool())
        widget->setAttribute(Qt::WA_UnderMouse, false);
    }
    // The popup list changes after the menu hides.
    if (heldByMenu_ && qobject_cast<QMenu *>(watched))
      QTimer::singleShot(0, this, &WorkbenchStyle::releaseAfterMenu);
    break;
  case QEvent::Show: {
    auto *dialog = qobject_cast<QDialog *>(watched);
    if (!dialog || event->spontaneous())
      break;
    // The message icon can still be empty when its label is polished.
    // Center the glyph on the first line, even with a large interface font.
    if (auto *box = qobject_cast<QMessageBox *>(dialog);
        box && box->icon() != QMessageBox::NoIcon) {
      auto *text = box->findChild<QLabel *>(QStringLiteral("qt_msgbox_label"));
      auto *glyph =
          box->findChild<QLabel *>(QStringLiteral("qt_msgboxex_icon_label"));
      if (text && glyph) {
        glyph->setMinimumHeight(text->fontMetrics().height());
        glyph->setAlignment(Qt::AlignCenter);
      }
    }
    // Before the dialog centers itself on its parent at its new size.  A
    // file dialog's detail view has its columns only once it shows.
    if (qobject_cast<QFileDialog *>(dialog) ||
        qobject_cast<QFontDialog *>(dialog)) {
      openWithRoom(*dialog);
      if (auto *files = qobject_cast<QFileDialog *>(dialog)) {
        fitFileTools(*files);
        fitFilePlaces(*files);
        if (auto *details =
                files->findChild<QTreeView *>(QLatin1String(FileDialogDetails));
            details && !details->property(FittedColumns).toBool()) {
          if (auto *model = files->findChild<QFileSystemModel *>()) {
            details->setProperty(FittedColumns, true);
            new FileColumns(*details, *model);
          }
        }
      }
    }
    break;
  }
  case QEvent::Move:
  case QEvent::Resize:
  case QEvent::LayoutDirectionChange:
    // Once a spin box has placed its editor.
    if (auto *editor = qobject_cast<QLineEdit *>(watched))
      if (const auto *box =
              qobject_cast<const QAbstractSpinBox *>(editor->parentWidget()))
        insetSpinBoxText(*editor, *box);
    break;
  case QEvent::LanguageChange:
    // Qt words a tab's close button only as it builds it.
    if (auto *tabs = qobject_cast<QTabBar *>(watched))
      for (int tab = 0; tab < tabs->count(); ++tab)
        for (const auto side : {QTabBar::LeftSide, QTabBar::RightSide})
          if (QWidget *button = tabs->tabButton(tab, side);
              button && button->inherits("CloseButton"))
            button->setToolTip(
                QCoreApplication::translate("CloseButton", "Close Tab"));
    break;
  case QEvent::Paint:
    // Before the widget paints what lies on its box.
    if (watched->isWidgetType()) {
      auto *widget = static_cast<QWidget *>(watched);
      QRect bounds = widget->rect();
      if (const auto face = faceOf(*widget, bounds)) {
        QPainter painter(widget);
        paintDeviceBox(painter, bounds, *face);
      }
    }
    break;
  case QEvent::ApplicationStateChange:
    if (QGuiApplication::applicationState() != Qt::ApplicationActive) {
      heldByMenu_ = false;
      setKeyboardCues(false);
    }
    break;
  default:
    break;
  }
  return QProxyStyle::eventFilter(watched, event);
}

void WorkbenchStyle::releaseAfterMenu() {
  if (!heldByMenu_ || QApplication::activePopupWidget())
    return;
  heldByMenu_ = false;
  setKeyboardCues(false);
}

void WorkbenchStyle::setKeyboardCues(bool on) {
  if (cues_ == on)
    return;
  cues_ = on;
  for (QWidget *widget : QApplication::allWidgets())
    if (widget->isVisible() && drawsMnemonics(widget))
      widget->update();
}

} // namespace neverd::gui
