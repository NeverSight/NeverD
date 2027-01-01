#include "TitleBar.h"

#include "../Config.h"
#include "DevicePixels.h"
#include "Icons.h"
#include "Theme.h"
#include "WorkbenchStyle.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QKeyEvent>
#include <QMenuBar>
#include <QMouseEvent>
#include <QPainter>
#include <QScopedValueRollback>
#include <QStyle>
#include <QWindow>
#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace neverd::gui {
namespace {
/// An inactive window's icon fades as its text dims.
// Keep thin action strokes legible on inactive light and dark captions.
constexpr double InactiveOpacity = 0.8;
/// The style sheet dims the menus of an inactive window by this property.
constexpr char ActiveProperty[] = "active";

/// The window controls a window of \p flags offers.  Without
/// CustomizeWindowHint dialogs and sheets offer Close, ordinary windows
/// all three. Qt can turn a window-modal message box into a sheet on macOS.
struct Controls {
  bool minimize;
  bool maximize;
  bool close;
};

Controls controlsFor(Qt::WindowFlags flags) {
  if (!(flags & Qt::CustomizeWindowHint)) {
    const Qt::WindowFlags type = flags & Qt::WindowType_Mask;
    const bool window =
        type != Qt::Dialog && type != Qt::Sheet && type != Qt::Tool;
    return {window || bool(flags & Qt::WindowMinimizeButtonHint),
            window || bool(flags & Qt::WindowMaximizeButtonHint), true};
  }
  return {bool(flags & Qt::WindowMinimizeButtonHint),
          bool(flags & Qt::WindowMaximizeButtonHint),
          bool(flags & Qt::WindowCloseButtonHint)};
}

/// The application icon's space, hidden in full screen.
int leftReserve(const QWidget &window, bool withIcon) {
  if (window.isFullScreen())
    return 0;
  return withIcon ? ::neverd::limits::gui_config::kTitleBarIconSlot : 0;
}

/// The width the menus need, in either direction.  QMenuBar mirrors its items
/// within its current width before measuring them, so a right-to-left bar
/// narrower than its items reports almost no width and never grows.
int menusWidth(const QMenuBar &menus) {
  const QStyle *style = menus.style();
  int width =
      2 * (style->pixelMetric(QStyle::PM_MenuBarPanelWidth, nullptr, &menus) +
           style->pixelMetric(QStyle::PM_MenuBarHMargin, nullptr, &menus));
  const int spacing =
      style->pixelMetric(QStyle::PM_MenuBarItemSpacing, nullptr, &menus);
  for (QAction *action : menus.actions())
    if (action->isVisible())
      width += spacing + menus.actionGeometry(action).width();
  return width;
}

QColor chrome(const char *name) {
  return Theme::instance().chrome(QLatin1String(name));
}

QColor titleText(const QWidget &window) {
  return chrome(window.isActiveWindow() ? "TitleBarText"
                                        : "TitleBarInactiveText");
}

/// A button that repaints as the pointer enters and leaves it.
class HoverButton : public QAbstractButton {
public:
  HoverButton(QWidget &window, QWidget *parent)
      : QAbstractButton(parent), window_(window) {
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_Hover);
  }

protected:
  bool event(QEvent *event) override {
    if (event->type() == QEvent::Enter || event->type() == QEvent::Leave ||
        event->type() == QEvent::HoverEnter ||
        event->type() == QEvent::HoverLeave)
      update();
    return QAbstractButton::event(event);
  }
  QWidget &window_;
};

/// A window control: a neutral wash under the pointer, rose behind Close.
class WindowButton final : public HoverButton {
public:
  using Kind = TitleBar::WindowControl;
  WindowButton(Kind kind, QWidget &window, QWidget *parent)
      : HoverButton(window, parent), kind_(kind) {
    setProperty("windowControl", true);
  }
  QSize sizeHint() const override {
    return {::neverd::limits::gui_config::kTitleBarButtonWidth,
            ::neverd::limits::gui_config::kTitleBarHeight};
  }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    TitleBar::paintWindowControl(painter, *this, window_, kind_);
  }

private:
  const Kind kind_;
};

} // namespace

/// The command center: a quiet field with a magnifier and the open file's
/// name, which runs a command when clicked.
class TitleBar::CommandCenter final : public HoverButton {
public:
  CommandCenter(QWidget &window, QWidget *parent)
      : HoverButton(window, parent) {
    // A mouse click must leave the command's target in the current pane.
    setFocusPolicy(Qt::TabFocus);
    setCursor(Qt::PointingHandCursor);
  }

  int fieldHeight() const {
    namespace config = ::neverd::limits::gui_config;
    // Leave the key's vertical inset both inside and outside its face, even
    // when the key is currently hidden. A rebind never moves the title.
    return std::max(config::kTitleBarCenterHeight,
                    fontMetrics().height() + 4 * config::kKeyHintVerticalInset);
  }

  QPointer<QAction> action;
  QPointer<QWidget> palettePopup;

protected:
  void keyPressEvent(QKeyEvent *event) override {
    // Let registered shortcuts resolve first. Only an unclaimed Return on
    // this button activates it, just like the button's native Space key.
    if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) &&
        (event->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier) {
      if (!event->isAutoRepeat())
        click();
      return;
    }
    QAbstractButton::keyPressEvent(event);
  }

  void paintEvent(QPaintEvent *) override {
    namespace config = ::neverd::limits::gui_config;
    const bool pressed =
        isDown() || (palettePopup && palettePopup->isVisible());
    const bool focused =
        hasFocus() && window_.testAttribute(Qt::WA_KeyboardFocusChange);
    const bool active = pressed || (isEnabled() && (underMouse() || focused));
    QPainter painter(this);
    DeviceBox field;
    field.radius = config::kTitleBarCenterRadius;
    field.fill = chrome(pressed  ? "TitleBarPressed"
                        : active ? "CommandCenterHover"
                                 : "CommandCenter");
    field.border = chrome(focused  ? "QuietFocus"
                          : active ? "CommandCenterHoverBorder"
                                   : "CommandCenterBorder");
    paintDeviceBox(painter, rect(), field);

    // Center the lens and the name as one unit. Give the name weight, not
    // size, and keep the same metrics through hover and popup activation.
    constexpr int inset = config::kTitleBarCenterPadding;
    constexpr int lens = config::kTitleBarLensSize;
    constexpr int slot = lens + config::kTitleBarLensGap;
    const auto visual = [this](const QRect &box) {
      return QStyle::visualRect(layoutDirection(), rect(), box);
    };
    auto title = font();
    if (title.weight() < QFont::Medium) {
      title.setStyleName({});
      title.setWeight(QFont::Medium);
    }
    const QFontMetrics metrics(title);
    const QString name =
        metrics.elidedText(text(), Qt::ElideMiddle, width() - 2 * inset - slot);
    const int nameWidth = metrics.horizontalAdvance(name);
    const int start = (width() - slot - nameWidth) / 2;
    const QColor ink = active        ? chrome("MenuSelectionText")
                       : isEnabled() ? titleText(window_)
                                     : chrome("DisabledText");
    const QColor lensInk = active ? chrome("IconNavigation")
                           : isEnabled() && window_.isActiveWindow()
                               ? chrome("CommandCenterHint")
                               : ink;
    paintSearchLens(painter, visual(QRect(start, 0, lens, height())).left(),
                    height() / 2.0, lensInk);
    painter.setFont(title);
    painter.setPen(ink);
    painter.drawText(visual(QRect(start + slot, 0, nameWidth, height())),
                     Qt::AlignAbsolute | Qt::AlignLeft | Qt::AlignVCenter |
                         Qt::TextSingleLine,
                     name);

    // The same native key as in the palette, only in spare trailing room.
    // Its tinted face needs the stronger title ink, not the lens's hint ink.
    if (!action || action->shortcut().isEmpty() || name != text())
      return;
    const auto key = action->shortcut().toString(QKeySequence::NativeText);
    const QSize size = keyHintSize(fontMetrics(), key);
    const QRect hint(
        QPoint(width() - inset - size.width(), (height() - size.height()) / 2),
        size);
    if (start + slot + nameWidth + inset <= hint.left()) {
      painter.setFont(font());
      paintKeyHint(painter, visual(hint), key, ink);
    }
  }
};

namespace {
// Fit the 16-unit caption Codicon to the other controls' stroke weight.
// Tint the cached SVG's alpha mask to follow the window's state.
void paintClose(QPainter &painter, QPoint origin, const QColor &glyph) {
  constexpr int side = ::neverd::limits::gui_config::kTitleBarCloseIconSize;
  constexpr int inset =
      (side - ::neverd::limits::gui_config::kTitleBarGlyphSize) / 2;
  QPixmap mask =
      icon(QStringLiteral("chrome_close"))
          .pixmap(QSize(side, side), painter.device()->devicePixelRatioF());
  QPainter tint(&mask);
  tint.setCompositionMode(QPainter::CompositionMode_SourceIn);
  tint.fillRect(QRect(0, 0, side, side), glyph);
  tint.end();
  painter.drawPixmap(origin - QPoint(inset, inset), mask);
}

/// A window control's glyph at a fractional scale, its one-pixel strokes on
/// whole device pixels: the same lines in a box \p origin's glyph size wide.
void paintSnappedGlyph(QPainter &painter, QPoint origin, const QColor &glyph,
                       TitleBar::WindowControl control, bool maximized) {
  constexpr int size = ::neverd::limits::gui_config::kTitleBarGlyphSize;
  const auto stroke = [&](int x, int y, int width, int height,
                          Qt::Edges edges) {
    paintDeviceBox(painter, QRect(origin + QPoint(x, y), QSize(width, height)),
                   DeviceBox{QColor(), glyph, 1, edges});
  };
  const Qt::Edges all =
      Qt::TopEdge | Qt::LeftEdge | Qt::RightEdge | Qt::BottomEdge;
  switch (control) {
  case TitleBar::WindowControl::Minimize:
    stroke(0, 5, size, 1, Qt::TopEdge);
    break;
  case TitleBar::WindowControl::Maximize:
    if (maximized) {
      // Restore: the window, and the edges of the one behind it.
      stroke(0, 2, size - 2, size - 2, all);
      stroke(2, 0, size - 2, size - 2, Qt::TopEdge | Qt::RightEdge);
      stroke(2, 0, size - 2, 2, Qt::LeftEdge);
      stroke(size - 2, 0, 2, size - 2, Qt::BottomEdge);
    } else {
      stroke(0, 0, size, size, all);
    }
    break;
  case TitleBar::WindowControl::Close:
    paintClose(painter, origin, glyph);
    break;
  }
}
} // namespace

void TitleBar::paintWindowControlFace(QPainter &painter,
                                      const QAbstractButton &button,
                                      bool close) {
  if (!button.isDown() && !button.underMouse())
    return;
  DeviceBox face;
  face.radius = ::neverd::limits::gui_config::kIconButtonFaceRadius;
  if (button.isDown())
    face.fill = chrome(close ? "WindowClosePressed" : "WindowControlPressed");
  else
    face.fill = chrome(close ? "WindowCloseHover" : "WindowControlHover");
  if (!close && Theme::instance().highContrast())
    face.border = chrome("ToolBarHoverBorder");
  else
    face.borderWidth = 0;
  constexpr int side = ::neverd::limits::gui_config::kIconButtonFaceSize;
  paintDeviceBox(painter, iconButtonFaceRect(button.rect(), side), face);
}

void TitleBar::paintWindowControl(QPainter &painter,
                                  const QAbstractButton &button,
                                  const QWidget &window,
                                  WindowControl control) {
  const bool close = control == WindowControl::Close;
  paintWindowControlFace(painter, button, close);
  const QColor glyph = close && (button.underMouse() || button.isDown())
                           ? chrome("WindowCloseText")
                           : titleText(window);
  painter.setPen(QPen(glyph, 1));
  // Whole pixels, so the glyph's one-pixel strokes stay sharp.
  const double left = std::round(
      (button.width() - ::neverd::limits::gui_config::kTitleBarGlyphSize) /
      2.0);
  const double top = std::round(
      (button.height() - ::neverd::limits::gui_config::kTitleBarGlyphSize) /
      2.0);
  if (DevicePixels::snaps(painter)) {
    paintSnappedGlyph(painter, QPoint(int(left), int(top)), glyph, control,
                      window.isMaximized());
    return;
  }
  switch (control) {
  case WindowControl::Minimize:
    painter.drawLine(
        QPointF(left, top + 5.5),
        QPointF(left + ::neverd::limits::gui_config::kTitleBarGlyphSize,
                top + 5.5));
    break;
  case WindowControl::Maximize:
    if (window.isMaximized()) {
      // Restore: the window, and the one behind it.
      painter.drawRect(QRectF(left + 0.5, top + 2.5, 7, 7));
      const QPointF back[] = {{left + 2.5, top + 2.5},
                              {left + 2.5, top + 0.5},
                              {left + 9.5, top + 0.5},
                              {left + 9.5, top + 7.5},
                              {left + 7.5, top + 7.5}};
      painter.drawPolyline(back, std::size(back));
    } else {
      painter.drawRect(QRectF(left + 0.5, top + 0.5, 9, 9));
    }
    break;
  case WindowControl::Close:
    paintClose(painter, QPoint(int(left), int(top)), glyph);
    break;
  }
}

TitleBar::TitleBar(QWidget &window, QMenuBar *menuBar)
    : QWidget(&window), window_(window), menuBar_(menuBar),
      minimize_(new WindowButton(WindowButton::Kind::Minimize, window, this)),
      maximize_(new WindowButton(WindowButton::Kind::Maximize, window, this)),
      close_(new WindowButton(WindowButton::Kind::Close, window, this)) {
  setObjectName(QStringLiteral("titleBar"));
  if (menuBar) {
    menuBar->setParent(this);
    commandCenter_ = new CommandCenter(window, this);
    commandCenter_->setObjectName(QStringLiteral("commandCenter"));
    connect(commandCenter_, &QAbstractButton::clicked, this, [this] {
      if (!commandCenter_->action)
        return;
      const QScopedValueRollback<QPointer<QWidget>> clicked(clicked_,
                                                            commandCenter_);
      commandCenter_->action->trigger();
    });
  }
  minimize_->setObjectName(QStringLiteral("minimizeButton"));
  maximize_->setObjectName(QStringLiteral("maximizeButton"));
  close_->setObjectName(QStringLiteral("closeButton"));
  connect(minimize_, &QAbstractButton::clicked, &window,
          &QWidget::showMinimized);
  connect(maximize_, &QAbstractButton::clicked, this,
          &TitleBar::toggleMaximized);
  connect(close_, &QAbstractButton::clicked, &window, &QWidget::close);
  connect(&Theme::instance(), &Theme::changed, this, &TitleBar::repaintAll);
  window.installEventFilter(this);
  retranslateUi();
  updateActive();
  updateWindowState();
}

QWidget *TitleBar::commandPaletteAnchor(QWidget &palette) {
  if (!clicked_)
    return nullptr;
  // A modeless palette is deleted on close, including when its pane goes
  // away. Don't synthesize a held mouse button or take focus from search.
  commandCenter_->palettePopup = &palette;
  commandCenter_->update();
  connect(&palette, &QObject::destroyed, commandCenter_,
          qOverload<>(&QWidget::update));
  return clicked_;
}

void TitleBar::setCommandCenterText(const QString &text,
                                    const QString &toolTip) {
  if (!commandCenter_)
    return;
  commandCenter_->setText(text);
  // A literal '&' in a filename must not bind a new window mnemonic.
  commandCenter_->setShortcut({});
  commandCenter_->setToolTip(toolTip);
  commandCenter_->setAccessibleName(text);
  commandCenter_->update();
}

void TitleBar::setCommandCenterAction(QAction *action) {
  if (!commandCenter_)
    return;
  if (commandCenter_->action)
    disconnect(commandCenter_->action, nullptr, commandCenter_, nullptr);
  commandCenter_->action = action;
  const auto refresh = [center = commandCenter_] {
    center->setEnabled(center->action && center->action->isEnabled());
    center->setAccessibleDescription(center->action ? center->action->toolTip()
                                                    : QString());
    center->update();
  };
  if (action) {
    connect(action, &QAction::changed, commandCenter_, refresh);
    connect(action, &QObject::destroyed, commandCenter_, refresh);
  }
  refresh();
}

QSize TitleBar::sizeHint() const {
  const int height = minimumSizeHint().height();
  const int buttons = 3 * ::neverd::limits::gui_config::kTitleBarButtonWidth;
  if (!menuBar_)
    return {leftReserve(window_, false) +
                2 * ::neverd::limits::gui_config::kTitleBarTitlePadding +
                fontMetrics().horizontalAdvance(window_.windowTitle()) +
                buttons,
            height};
  return {leftReserve(window_, true) + menusWidth(*menuBar_) +
              2 * ::neverd::limits::gui_config::kTitleBarGap +
              ::neverd::limits::gui_config::kTitleBarCenterMaxWidth + buttons,
          height};
}

QSize TitleBar::minimumSizeHint() const {
  namespace config = ::neverd::limits::gui_config;
  const int buttons = 3 * ::neverd::limits::gui_config::kTitleBarButtonWidth;
  const int height =
      commandCenter_
          ? std::max(config::kTitleBarHeight,
                     commandCenter_->fieldHeight() + config::kTitleBarGap)
          : config::kTitleBarHeight;
  return {leftReserve(window_, menuBar_ != nullptr) +
              ::neverd::limits::gui_config::kTitleBarTitlePadding + buttons,
          height};
}

bool TitleBar::event(QEvent *event) {
  // The menus' width changes with their language and the window's menus, and
  // the bar mirrors with the language's direction.
  if (event->type() == QEvent::LayoutRequest ||
      event->type() == QEvent::LayoutDirectionChange)
    arrange();
  return QWidget::event(event);
}

bool TitleBar::eventFilter(QObject *object, QEvent *event) {
  if (object == &window_) {
    if (event->type() == QEvent::ActivationChange)
      updateActive();
    else if (event->type() == QEvent::WindowStateChange)
      updateWindowState();
    else if (event->type() == QEvent::WindowTitleChange ||
             event->type() == QEvent::WindowIconChange)
      update();
  }
  return QWidget::eventFilter(object, event);
}

void TitleBar::changeEvent(QEvent *event) {
  if (event->type() == QEvent::LanguageChange)
    retranslateUi();
  QWidget::changeEvent(event);
}

void TitleBar::mousePressEvent(QMouseEvent *event) {
  if (event->button() == Qt::LeftButton)
    pressAt_ = event->position().toPoint();
  QWidget::mousePressEvent(event);
}

void TitleBar::mouseMoveEvent(QMouseEvent *event) {
  // The window moves once the pointer leaves the press's click distance, so
  // a double click still reaches the bar.
  if (pressAt_ && event->buttons() & Qt::LeftButton &&
      (event->position().toPoint() - *pressAt_).manhattanLength() >=
          QApplication::startDragDistance()) {
    pressAt_.reset();
    if (QWindow *handle = window_.windowHandle())
      handle->startSystemMove();
    return;
  }
  QWidget::mouseMoveEvent(event);
}

void TitleBar::mouseReleaseEvent(QMouseEvent *event) {
  pressAt_.reset();
  QWidget::mouseReleaseEvent(event);
}

void TitleBar::mouseDoubleClickEvent(QMouseEvent *event) {
  if (event->button() != Qt::LeftButton || window_.isFullScreen()) {
    QWidget::mouseDoubleClickEvent(event);
    return;
  }
  pressAt_.reset();
  if (maximizable())
    toggleMaximized();
}

void TitleBar::paintEvent(QPaintEvent *) {
  QPainter painter(this);
  painter.fillRect(rect(), chrome("TitleBar"));
  if (!menuBar_) {
    // A dialog's title, centered in the bar while it fits beside the
    // buttons.
    const int start = leftReserve(window_, false) +
                      ::neverd::limits::gui_config::kTitleBarTitlePadding;
    const int room = buttonsLeft_ -
                     ::neverd::limits::gui_config::kTitleBarTitlePadding -
                     start;
    const QString title =
        fontMetrics().elidedText(window_.windowTitle(), Qt::ElideRight, room);
    const int titleWidth = fontMetrics().horizontalAdvance(title);
    // Only show the dialog's own action, never the inherited app icon.
    // Fit the text first: a glyph mustn't cost a character or widen a form.
    const QIcon mark = window_.testAttribute(Qt::WA_SetWindowIcon)
                           ? window_.windowIcon()
                           : QIcon{};
    constexpr int side = ::neverd::limits::gui_config::kTitleBarIconSize;
    constexpr int slot = side + ::neverd::limits::gui_config::kTitleBarGap;
    const bool showMark =
        !mark.isNull() && !title.isEmpty() && title == window_.windowTitle() &&
        mark.cacheKey() != icon(QStringLiteral("app")).cacheKey() &&
        titleWidth + slot <= room;
    const int content = titleWidth + (showMark ? slot : 0);
    const int x = std::clamp((width() - content) / 2, start,
                             start + std::max(0, room - content));
    if (showMark) {
      painter.save();
      if (!window_.isActiveWindow())
        painter.setOpacity(InactiveOpacity);
      mark.paint(&painter, QStyle::visualRect(
                               layoutDirection(), rect(),
                               QRect(x, (height() - side) / 2, side, side)));
      painter.restore();
    }
    const QRect label(x + (showMark ? slot : 0), 0, titleWidth, height());
    painter.setPen(titleText(window_));
    painter.drawText(QStyle::visualRect(layoutDirection(), rect(), label),
                     Qt::AlignAbsolute | Qt::AlignLeft | Qt::AlignVCenter,
                     title);
    return;
  }
  if (window_.isFullScreen())
    return;
  if (!window_.isActiveWindow())
    painter.setOpacity(InactiveOpacity);
  window_.windowIcon().paint(
      &painter,
      QStyle::visualRect(
          layoutDirection(), rect(),
          QRect((::neverd::limits::gui_config::kTitleBarIconSlot -
                 ::neverd::limits::gui_config::kTitleBarIconSize) /
                    2,
                (height() - ::neverd::limits::gui_config::kTitleBarIconSize) /
                    2,
                ::neverd::limits::gui_config::kTitleBarIconSize,
                ::neverd::limits::gui_config::kTitleBarIconSize)));
}

void TitleBar::resizeEvent(QResizeEvent *event) {
  QWidget::resizeEvent(event);
  arrange();
}

void TitleBar::arrange() {
  // Lay the bar out left to right, then mirror it for a right-to-left
  // language: the window controls lead on the left, the icon and the menus on
  // the right.
  const auto place = [this](QWidget *child, const QRect &leftToRight) {
    child->setGeometry(
        QStyle::visualRect(layoutDirection(), rect(), leftToRight));
  };
  int right = width();
  for (QAbstractButton *button : {close_, maximize_, minimize_}) {
    if (button->isHidden())
      continue;
    right -= ::neverd::limits::gui_config::kTitleBarButtonWidth;
    place(button,
          QRect(right, 0, ::neverd::limits::gui_config::kTitleBarButtonWidth,
                height()));
  }
  buttonsLeft_ = right;
  if (!menuBar_)
    return;
  const int left = leftReserve(window_, true);
  const int menusHeight = menuBar_->sizeHint().height();
  const int menuWidth = std::clamp(
      menusWidth(*menuBar_), 0,
      std::max(0, right - left - ::neverd::limits::gui_config::kTitleBarGap));
  place(menuBar_,
        QRect(left, (height() - menusHeight) / 2, menuWidth, menusHeight));
  const int start =
      left + menuWidth + ::neverd::limits::gui_config::kTitleBarGap;
  const int end = right - ::neverd::limits::gui_config::kTitleBarGap;
  const int centerWidth = std::min(
      {::neverd::limits::gui_config::kTitleBarCenterMaxWidth,
       width() * ::neverd::limits::gui_config::kTitleBarCenterWidthPercent /
           100,
       end - start});
  if (centerWidth < ::neverd::limits::gui_config::kTitleBarCenterMinWidth) {
    commandCenter_->hide();
    return;
  }
  const int x =
      std::clamp((width() - centerWidth) / 2, start, end - centerWidth);
  const int fieldHeight = commandCenter_->fieldHeight();
  place(commandCenter_,
        QRect(x, (height() - fieldHeight) / 2, centerWidth, fieldHeight));
  commandCenter_->show();
}

bool TitleBar::maximizable() const {
  return controlsFor(window_.windowFlags()).maximize &&
         window_.minimumSize() != window_.maximumSize();
}

void TitleBar::toggleMaximized() {
  if (window_.isMaximized())
    window_.showNormal();
  else
    window_.showMaximized();
}

void TitleBar::updateWindowState() {
  // Full screen hides the controls on every desktop.
  const bool shown = !window_.isFullScreen();
  const Controls controls = controlsFor(window_.windowFlags());
  minimize_->setVisible(controls.minimize && shown);
  maximize_->setVisible(maximizable() && shown);
  close_->setVisible(controls.close && shown);
  retranslateUi();
  arrange();
  repaintAll();
}

void TitleBar::updateActive() {
  setProperty(ActiveProperty, window_.isActiveWindow());
  // The menus' color hangs on this property in the style sheet.
  if (menuBar_) {
    menuBar_->style()->unpolish(menuBar_);
    menuBar_->style()->polish(menuBar_);
  }
  repaintAll();
}

void TitleBar::retranslateUi() {
  const auto describe = [](QAbstractButton *button, const QString &text) {
    button->setToolTip(text);
    button->setAccessibleName(text);
  };
  describe(minimize_, tr("Minimize"));
  describe(maximize_, window_.isMaximized() ? tr("Restore") : tr("Maximize"));
  describe(close_, tr("Close"));
}

void TitleBar::repaintAll() {
  update();
  for (QWidget *child : findChildren<QWidget *>(Qt::FindDirectChildrenOnly))
    child->update();
}

} // namespace neverd::gui
