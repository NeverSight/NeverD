//===- GuiPluginUi.h - Native workbench view extensions --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PLUGINSDK_GUI_GUIPLUGINUI_H
#define NEVERD_PLUGINSDK_GUI_GUIPLUGINUI_H

#include <QColor>
#include <QFont>
#include <QFuture>
#include <QJsonObject>
#include <QString>
#include <QtPlugin>
#include <functional>

class QAction;
class QWidget;

namespace neverd::gui::pluginui {

struct Placement {
  Qt::Corner Corner = Qt::BottomRightCorner;
  QString Anchor;
};

/// Set this dynamic property on a mounted widget to request a QPoint top-left
/// in its parent's coordinates, as when a person drags the view. The host
/// constrains the position to the parent's free area. An anchored view leaves
/// its anchor while the property is set, and views anchored to a moved view
/// follow it. Clear the property to return to the original placement.
inline constexpr char ViewPositionProperty[] = "neverdViewPosition";

/// True only while the view moves itself directly under the pointer. The
/// host resumes placement when the view publishes its final position and
/// clears this property.
inline constexpr char ViewMovingProperty[] = "neverdViewMoving";

/// Workbench-thread API, valid for one component activation. Qt and C++ ABI
/// must match the GUI distribution. This is separate from the engine C ABI.
class Context {
public:
  using Factory = std::function<QWidget *(QWidget *parent)>;
  using Observer = std::function<void(const QJsonObject &)>;

  /// The factory creates a child of the supplied parent. The host owns its
  /// destruction: when the activation ends it hides the view, destroys what
  /// the module made below the activation's lifetime, and destroys the view
  /// after that, so those objects never see a view of theirs gone unless the
  /// module closed it. Show/hide use Qt; close releases the mount. The host may
  /// move every view to another window the person works in, such as focus
  /// mode's workspace, and back, keeping each shown or hidden; a view then
  /// receives QEvent::ParentChange, and one that keeps a place relative to
  /// its parent places itself again. A mounted child that subsequently
  /// becomes a top-level window keeps its owner and screen geometry across that
  /// move; the host only places it while it is embedded.
  virtual QWidget *mountView(const QString &id, const Placement &placement,
                             Factory factory, QString &error) = 0;
  virtual QJsonObject captureContext() const = 0;
  virtual void watchContext(QObject *receiver, Observer observer) = 0;
  virtual QString attachSession(const QJsonObject &binding, QString &error) = 0;
  virtual bool navigate(const QString &address, const QJsonObject &binding) = 0;

protected:
  ~Context() = default;
};

/// Optional, read-only document navigation. A position can identify a
/// member/function and a source or instruction row, never a native address.
/// Kept separate so existing Context implementations remain ABI compatible.
class DocumentContext {
public:
  /// False also covers an unavailable member, a changed file or cancellation.
  virtual QFuture<bool> navigateDocument(const QJsonObject &position,
                                         const QJsonObject &binding) = 0;

protected:
  ~DocumentContext() = default;
};

/// Request a host-owned preview, not access to investigation data or edits.
/// Like MenuContext this is optional; Context's vtable does not change.
class InvestigationContext {
public:
  virtual void previewObservation(const QString &question) = 0;

protected:
  ~InvestigationContext() = default;
};

/// Optional workbench menu capability. Query it with dynamic_cast from Context.
class MenuContext {
public:
  using ActionFactory = std::function<QAction *(QObject *parent)>;

  /// Mount a host-owned action under Plugins and the package's display name.
  /// The action belongs to this component activation.
  virtual bool mountMenuAction(const QString &id, ActionFactory factory,
                               QString &error) = 0;

protected:
  ~MenuContext() = default;
};

/// Optional workbench appearance capability. Query it with dynamic_cast from
/// Context. A view that styles or paints itself takes its colors from the
/// workbench's roles, named as in the workbench's chrome color table
/// ("Menu", "Border", "SecondaryText", "ButtonPrimary", ...) instead of
/// choosing its own, so it follows the light, dark and high contrast themes.
/// Standard Qt controls need nothing: the workbench's style already draws
/// them. The application palette changes with the theme, so a view reads the
/// roles again on QEvent::ApplicationPaletteChange.
///
/// A component that ships its own translations loads the catalog for
/// language() and loads it again on QEvent::LanguageChange, which the
/// workbench sends to every widget when its interface language changes.
class AppearanceContext {
public:
  /// ChromeColors.def and ThemeColors.def roles in the active theme;
  /// invalid for an unknown name.
  virtual QColor themeColor(const QString &role) const = 0;
  /// The workbench's interface language: "en", "zh-CN", "ar", ...
  virtual QString language() const = 0;
  /// The workbench's code font, in which a view shows code, addresses and
  /// identifiers; it covers the digits and punctuation the workbench gives
  /// its own fallback fonts.
  virtual QFont codeFont() const = 0;

protected:
  ~AppearanceContext() = default;
};

class Module {
public:
  /// Create instance state below lifetime; the loader's root object is a
  /// factory shared by all workbenches, not the owner of a project view.
  virtual bool activate(Context &context, QObject &lifetime,
                        QString &error) = 0;

protected:
  ~Module() = default;
};
} // namespace neverd::gui::pluginui

#define NEVERD_GUI_PLUGIN_UI_IID "org.neversight.NeverD.GuiPluginUi/1"
Q_DECLARE_INTERFACE(neverd::gui::pluginui::Module, NEVERD_GUI_PLUGIN_UI_IID)

#endif // NEVERD_PLUGINSDK_GUI_GUIPLUGINUI_H
